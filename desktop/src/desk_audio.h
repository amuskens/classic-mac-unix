/* Included by server.c. Mix bounded client queues on the desktop clock.
 * The optional QEMU forward is local to the emulated NIC. One byte
 * identifies each fixed-size unsigned mono block on the host stream. */
#include <fcntl.h>
#include "controls.h"
#include "panels.h"
#include "mac_priority.h"

static int quadra_pcm = -1;
enum { SOUND_W = 392, SOUND_H = 262, PACKET = 1 + DESK_FRAMES, SOUND_CONTROLS = 6 };
/* A guest stream counts as starting after SOUND_IDLE_MS without a block
 * (longer than the Quadra driver's lead, so its FIFO has drained). */
enum { SOUND_PREFILL_MS = 20, SOUND_IDLE_MS = 50 };
enum { INPUT_OFF, INPUT_MIC, INPUT_TONE };
static struct {
	Win *panel;
	int enabled, fd, ready, input, gain, volume, mute, test, drag, dormant;
	int output_peak, input_peak, sent, received, permission;
	uint32_t next, retry, refresh, request;
	uint8_t tx[PACKET], rx[PACKET], mic[4][DESK_FRAMES];
	unsigned read, count;
	unsigned phase, test_phase;
	int alert;		/* 1 + the alert sound playing, or 0 */
	unsigned alert_pos;
	pid_t owner;
	int exclusive_id;
	int streaming;		/* the last tick mixed a guest block */
	/* Prefill (sound_packet): after a pause the first guest block waits
	 * up to SOUND_PREFILL_MS for a second, then both are written back to
	 * back, so the Quadra driver starts with two blocks queued. prefill:
	 * waiting; last_mixed: when a guest block was last played (ms). */
	int prefill;
	uint32_t last_mixed;
	/* Counters for choppy playback, logged by SIGUSR1 (dump_stats).
	 * full: guest blocks dropped because that client already had 3
	 * queued. gaps: ticks with no guest block right after a tick
	 * with one (each stream end counts once). late: ticks run more
	 * than one block (17 ms) after the sample clock wanted them,
	 * max_late the worst in ms, resync: clock reset after 50 ms
	 * (Quadra) behind. written/refused: blocks the Quadra driver
	 * took or refused with EAGAIN (refused blocks are lost). */
	struct {
		unsigned mixed, full, gaps, late, max_late, resync, written, refused;
	} st;
} sound = {.fd = -1, .volume = 65, .gain = 100};

/* /etc/desk/no-sound-prefill restores the order and start of blocks from
 * before the prefill: one block written as soon as it arrives, and the
 * mixer run only after the window manager's work. Looked at once a
 * second, like the launch boost's switch. */
static int sound_prefill_enabled(uint32_t now)
{
	static int enabled, known;
	static uint32_t checked;
	if (!known || now - checked >= 1000) {
		enabled = access("/etc/desk/no-sound-prefill", F_OK) != 0;
		checked = now;
		known = 1;
	}
	return enabled;
}

/* The alert sound chosen in the Sound panel (prefs.h P_ALERT), mixed
 * like the test tone into the next blocks. */
static void sound_alert(int k)
{
	if (k < 0 || k >= PREFS_ALERTS) return;
	sound.alert = k + 1;
	sound.alert_pos = 0;
	sound.dormant = 0;
	sound.next = now_ms() - (quadra_pcm >= 0 ? 34 : 0);
}

static void sound_init(void)
{
	FILE *f = fopen("/proc/cmdline", "r");
	char word[128];
	if (!f) return;
	while (fscanf(f, "%127s", word) == 1)
		if (!strcmp(word, "copland-audio")) sound.enabled = 1;
	fclose(f);
	if (!sound.enabled)
		quadra_pcm = open("/dev/quadra-pcm", O_WRONLY | O_CLOEXEC | O_NONBLOCK | O_NOFOLLOW);
}

/* Nothing plays the clients' sound: no /dev/quadra-pcm (patch 0082 drives
 * only the Quadra 610 and 800, so every 68030 is silent) and no audio
 * bridge (copland-audio). DESK_WELCOME tells clients, so that MacBox does
 * not run the Mac Sound Manager's mixer for blocks that are thrown away. */
static int sound_no_output(void)
{
	return quadra_pcm < 0 && !sound.enabled;
}

static void sound_disconnect(uint32_t now)
{
	if (sound.fd >= 0) close(sound.fd);
	sound.fd = -1;
	sound.permission = 0;
	if (sound.input == INPUT_MIC) sound.input = INPUT_OFF;
	sound.sent = sound.received = sound.ready = 0;
	sound.retry = now + 3000;
	sound.owner = 0;
	sound.count = 0;
}

static void sound_link(uint32_t now)
{
	if (!sound.enabled || (int)(now - sound.retry) < 0 || sound.fd >= 0) return;
	struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(19071)};
	inet_pton(AF_INET, "10.0.2.100", &a.sin_addr);
	sound.fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	int on = 1;
	if (sound.fd < 0 || setsockopt(sound.fd, IPPROTO_TCP, TCP_NODELAY, &on, sizeof on) ||
	    (connect(sound.fd, (struct sockaddr *)&a, sizeof a) && errno != EINPROGRESS)) {
		sound_disconnect(now);
		return;
	}
	sound.retry = now + 3000;
}

static int scaled(int sample, int gain)
{
	int n = (sample - 128) * gain / 100;
	return n > 127 ? 255 : n < -128 ? 0 : n + 128;
}

static int sound_wave(unsigned *phase)
{
	*phase = (*phase + 440) % 22050;
	return 128 + (abs((int)*phase - 11025) - 5512) / 100;
}

/* Check both when accepting a block and when playing it. The display
 * can change hands between those two points. Retain only an ID across
 * calls, since either the client or its window may disappear. */
static Client *sound_exclusive(Win *active)
{
	int id = active && active->exclusive && wm_fullscreen(active) &&
	         active->cl && active->cl->verified_mac ? active->id : 0;
	if (id != sound.exclusive_id) {
		sound.exclusive_id = id;
		for (int j = 0; j < MAX_CLIENTS; j++)
			if (clients[j]) clients[j]->queued = 0;
		sound.owner = 0;
		sound.count = 0;
		/* Preserve framing if the bridge already received the header. */
		if (sound.sent == PACKET) sound.sent = 0;
		else if (sound.sent) memset(sound.tx + PACKET - sound.sent, 128, sound.sent);
	}
	return id ? active->cl : NULL;
}

static int sound_audible(Client *c)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->cl == c && wm_audio_visible(wm_wins[i])) return 1;
	return 0;
}

/* Whether a block carries sound: the guest mixer may keep sending
 * blocks of exact silence (128) while a game holds a channel open, and
 * those must not hold the Mac's sound rung (mac_priority.h). */
static int pcm_audible(const struct desk_pcm *p)
{
	unsigned n = p->frames < DESK_FRAMES ? p->frames : DESK_FRAMES;
	for (unsigned i = 0; i < n; i++)
		if (p->samples[i] != 128) return 1;
	return 0;
}

static void sound_packet(Client *c, struct desk_pcm *p)
{
	Win *front = wm_active_mac();
	Client *exclusive = sound_exclusive(front);
	if (p->frames && (exclusive ? c != exclusive : !sound_audible(c))) {
		c->queued = 0;
	} else if (p->frames && c->queued >= 3) {
		sound.st.full++;
		if (pcm_audible(p)) c->sound_until = mac_sound_until(now_ms());
	} else if (p->frames) {
		c->pcm[(c->next + c->queued) % 3] = *p;
		c->queued++;
		uint32_t now = now_ms();
		/* The Mac's sound rung (mac_priority.h) holds while it plays
		 * something other than silence. */
		if (pcm_audible(p)) c->sound_until = mac_sound_until(now);
		int idle = !sound.streaming && (uint32_t)(now - sound.last_mixed) >= SOUND_IDLE_MS;
		if (quadra_pcm >= 0 && !sound.test && !sound.alert && sound_prefill_enabled(now) &&
		    (sound.prefill || idle)) {
			if (c->queued >= 2) {
				/* Two blocks back to back: the sample clock is one
				 * block behind, so the second is due at once. */
				sound.prefill = 0;
				sound.next = now - 17;
			} else if (!sound.prefill) {
				sound.prefill = 1;
				sound.next = now + SOUND_PREFILL_MS;
			}
		} else if (sound.dormant || (int)(sound.next - now) > 17) sound.next = now;
		sound.dormant = 0;
	}
	if (!p->capture) return;
	int allowed = front && front->cl == c;
	uint32_t now = now_ms();
	int mic = allowed && sound.input == INPUT_MIC && sound.ready && sound.permission == 1;
	if (mic) {
		if (sound.owner != c->pid || (uint32_t)(now - sound.request) > 100)
			sound.count = 0;
		sound.owner = c->pid;
		sound.request = now;
		if ((int)(sound.next - now) > 17) sound.next = now;
	}
	/* Keep the guest clock running, with silence when input is off or
	 * another application has focus. Never echo another Mac's output. */
	p->frames = DESK_FRAMES;
	p->capture = 0;
	if (mic && sound.count) {
		const uint8_t *src = sound.mic[sound.read];
		if (sound.gain == 100) memcpy(p->samples, src, DESK_FRAMES);
		else for (int i = 0; i < DESK_FRAMES; i++)
			p->samples[i] = scaled(src[i], sound.gain);
		sound.read = (sound.read + 1) % 4;
		sound.count--;
	} else if (allowed && sound.input == INPUT_TONE) {
		for (int i = 0; i < DESK_FRAMES; i++)
			p->samples[i] = scaled(sound_wave(&sound.phase), sound.gain);
	} else memset(p->samples, 128, DESK_FRAMES);
	send_msg(c, p, sizeof *p, -1);
}

/* Cache what was actually drawn, including quantized meter levels.
 * A peak that decays within the same bar needs no framebuffer writes. */
static struct {
	int device, ready, input, permission;
	int slider[2], bars[2];
} sound_view;

static void sound_levels(Surface *s, int j, int full)
{
	int y = j ? 152 : 45;
	int v = j ? sound.gain / 2 : sound.volume;
	if (full || v != sound_view.slider[j]) {
		Rect track = rect_make(96, y - 8, 154, 17);
		if (!full) gfx_fill(s, track, C_WHITE);
		gfx_frame(s, rect_make(100, y - 2, 146, 5), C_BLACK);
		int x = 100 + v * 145 / 100;
		gfx_fill(s, rect_make(x - 4, y - 8, 9, 17), C_WHITE);
		gfx_frame(s, rect_make(x - 4, y - 8, 9, 17), C_BLACK);
		gfx_vline(s, x, y - 4, y + 5, C_BLACK);
		sound_view.slider[j] = v;
		if (!full) wm_damage(sound.panel, track);
	}
	int peak = j ? sound.input_peak : sound.output_peak;
	int bars = peak > 110 ? 12 : (peak + 9) / 10;
	int old = sound_view.bars[j];
	if (!full && bars == old) return;
	int first = full ? 0 : bars < old ? bars : old;
	int end = full ? 12 : bars > old ? bars : old;
	for (int i = first; i < end; i++) {
		Rect b = rect_make(268 + i * 9, y - 5, 7, 11);
		if (i < bars)
			gfx_fill(s, b, gfx_screen_bits == 1 ? C_BLACK : i > 9 ? C_RED : C_BLUE);
		else {
			if (!full) gfx_fill(s, b, C_WHITE);
			gfx_frame(s, b, C_BLACK);
		}
	}
	sound_view.bars[j] = bars;
	if (!full) wm_damage(sound.panel, rect_make(268 + first * 9, y - 5, (end - first) * 9 - 2, 11));
}

static UiState sound_ui;
static void sound_controls(UiControl *controls)
{
	controls[0] = (UiControl){.id=1, .kind=UI_CHECK, .r=rect_make(15,60,70,22),
		.label="Mute", .value=sound.mute};
	controls[1] = (UiControl){.id=2, .kind=UI_BUTTON, .r=rect_make(267,60,109,23), .label="Test Sound"};
	const char *labels[] = {"Off", "Microphone", "Test tone"};
	for (int i = 0; i < 3; i++)
		controls[i+2] = (UiControl){.id=i+3, .kind=UI_RADIO, .group=1,
			.r=rect_make(14+118*i,117,114,20), .label=labels[i], .value=i == sound.input,
			.flags=i == INPUT_MIC && !sound.ready ? UI_DISABLED : 0};
	int alert = desk_prefs.h.type ? desk_prefs.v[P_ALERT] : 0;
	controls[5] = (UiControl){.id=6, .kind=UI_POPUP, .r=rect_make(139,182,160,24),
		.items=prefs_alert_names, .count=PREFS_ALERTS, .value=alert < PREFS_ALERTS ? alert : 0};
}
static void sound_draw(int full)
{
	Win *w = sound.panel;
	if (!w) return;
	Surface surface, *s = &surface;
	surface_init(s, w->buf, SOUND_W, SOUND_H, SOUND_W);
	if (!full && sound_view.device == quadra_pcm && sound_view.ready == sound.ready &&
	    sound_view.input == sound.input && sound_view.permission == sound.permission) {
		sound_levels(s, 0, 0);
		sound_levels(s, 1, 0);
		return;
	}
	sound_view.device = quadra_pcm;
	sound_view.ready = sound.ready;
	sound_view.input = sound.input;
	sound_view.permission = sound.permission;
	gfx_fill(s, s->clip, C_WHITE);
	gfx_text(s, 15, 21, "Sound output", C_BLACK, 1);
	gfx_text(s, 139, 21, quadra_pcm >= 0 ? "Quadra speaker" :
		 sound.ready ? "Mac speakers via QEMU" :
		 sound.enabled ? "Waiting for audio bridge" : "No audio output", C_BLACK, 0);
	for (int j = 0; j < 2; j++) {
		int y = j ? 152 : 45;
		gfx_text(s, 15, y + 4, j ? "Input gain" : "Volume", C_BLACK, 0);
		sound_levels(s, j, 1);
	}
	gfx_hline(s, 14, SOUND_W - 14, 92, C_BLACK);
	gfx_text(s, 15, 111, "Sound input", C_BLACK, 1);
	gfx_hline(s, 14, SOUND_W - 14, 173, C_BLACK);
	gfx_text(s, 15, 199, "Alert sound", C_BLACK, 1);
	gfx_hline(s, 14, SOUND_W - 14, 214, C_BLACK);
	const char *status = sound.input == INPUT_OFF ? "Microphone off. Recordings will be silent." :
		sound.input == INPUT_TONE ? "Test tone selected. No microphone is used." :
		sound.permission < 0 ? "Microphone denied. Check host permissions." :
		!sound.permission ? "Approve microphone access on the host Mac." :
		"Microphone on for the front MacBox only.";
	gfx_text(s, 15, 232, status, C_BLACK, 0);
	gfx_text(s, 15, 250, "Mono, 22 kHz. Changes take effect immediately.", C_BLACK, 0);
	/* Last, so that the alert popup's menu covers the text below it. */
	UiControl controls[SOUND_CONTROLS];
	sound_controls(controls);
	ui_draw(s, &sound_ui, controls, SOUND_CONTROLS);
	wm_damage(w, s->clip);
}

static void sound_open(void)
{
	if (sound.panel) { wm_select(sound.panel); return; }
	uint8_t *buf = calloc(SOUND_W, SOUND_H);
	if (!buf) return;
	sound.panel = wm_create(SOUND_W, SOUND_H, (screen.w - SOUND_W)/2, 52,
				"Sound", 0, buf, SOUND_W, NULL, WK_AUDIO);
	if (!sound.panel) free(buf);
	else sound_draw(1);
}

static void sound_event(struct desk_event *e)
{
	if (e->kind == DESK_EV_CLOSE) {
		sound.panel = NULL;
		sound_ui = (UiState){0};
		sound.drag = 0;
		return;
	}
	if (e->kind == DESK_EV_ACTIVATE) { sound_draw(0); return; }
	int x = e->x, y = e->y, full = !sound.drag;
	if (e->kind == DESK_EV_DEACTIVATE ||
	    (e->kind == DESK_EV_MOUSE_UP && e->value == DESK_CANCEL)) sound.drag = 0;
	if (!sound.drag) {
		UiControl controls[SOUND_CONTROLS];
		sound_controls(controls);
		int hit = ui_event(&sound_ui, controls, SOUND_CONTROLS, rect_make(0,0,SOUND_W,SOUND_H), e);
		if (hit == 1) sound.mute = sound_ui.value;
		else if (hit == 6) {
			/* Saved at once, as the other Sound settings apply at once. */
			panels_set_pref(P_ALERT, sound_ui.value);
			sound_alert(sound_ui.value);
		}
		else if (hit == 2) {
			sound.test = 24;
			/* Prime the local queue with two extra blocks before sleeping. */
			sound.next = now_ms() - (quadra_pcm >= 0 ? 34 : 0);
		} else if (hit >= 3 && sound.input != hit-3) {
			sound.input = hit-3;
			sound.owner = 0;
			sound.permission = 0;
		} else if (!hit) {
			if (e->kind != DESK_EV_MOUSE_DOWN || e->code || x < 94 || x > 251) return;
			if (abs(y - 45) <= 10) sound.drag = 1;
			else if (abs(y - 152) <= 10) sound.drag = 2;
			else return;
			full = sound_ui.focus != 0;
			sound_ui.focus = 0;
		}
	} else if (e->kind != DESK_EV_MOUSE_UP && e->kind != DESK_EV_MOUSE_MOVE) return;
	if (sound.drag) {
		int v = x < 100 ? 0 : x > 245 ? 100 : (x - 100) * 100 / 145;
		if (sound.drag == 1) sound.volume = v;
		else sound.gain = 2 * v;
	}
	if (e->kind == DESK_EV_MOUSE_UP) sound.drag = 0;
	sound_draw(full);
}

static int sound_timeout(uint32_t now, int timeout)
{
	if (sound.dormant && !sound.panel && !sound.test && !sound.alert) return timeout;
	int t = (int)(sound.next - now);
	if (!sound.next || t < 0) t = 0;
	return timeout < 0 || timeout > t ? t : timeout;
}

/* A dedicated Mac already produces the device format. No signed mixer
 * buffer or meter scan is needed while the Sound panel is offscreen. */
static void sound_direct(const struct desk_pcm *b)
{
	uint8_t *out = sound.tx + 1;
	if (sound.volume == 100) memcpy(out, b->samples, b->frames);
	else {
		static uint8_t level[256];
		static int volume = -1;
		if (volume != sound.volume) {
			volume = sound.volume;
			for (int i = 0; i < 256; i++) level[i] = scaled(i, volume);
		}
		for (int i = 0; i < b->frames; i++) out[i] = level[b->samples[i]];
	}
	if (b->frames < DESK_FRAMES) memset(out + b->frames, 128, DESK_FRAMES - b->frames);
}

/* Whether a block is due now: run the mixer before compositing too, so a
 * long repaint does not delay a block already due. */
static int sound_due(uint32_t now)
{
	if (sound.dormant && !sound.panel && !sound.test && !sound.alert) return 0;
	return sound.next && (int)(now - sound.next) >= 0 && sound_prefill_enabled(now);
}

static void sound_tick(uint32_t now)
{
	if (sound.dormant && !sound.panel && !sound.test && !sound.alert) return;
	sound.dormant = 0;
	Win *mac = wm_active_mac();
	Client *exclusive = sound_exclusive(mac);
	if (sound.next && (int)(now - sound.next) < 0) return;
	if (sound.next && sound.streaming) {
		unsigned late = now - sound.next;
		if (late > 17) sound.st.late++;
		if (late > sound.st.max_late) sound.st.max_late = late;
	}
	sound_link(now);
	int mix[DESK_FRAMES];
	int active = sound.test || sound.alert;
	if (active) {
		for (int i = 0; i < DESK_FRAMES; i++) mix[i] = sound.test ? sound_wave(&sound.test_phase) - 128 : 0;
		if (sound.test) sound.test--;
		for (int i = 0; sound.alert && i < DESK_FRAMES; i++) {
			int v = prefs_alert_sample(sound.alert - 1, sound.alert_pos++);
			if (v < 0) sound.alert = 0;
			else mix[i] += v - 128;
		}
	}
	const struct desk_pcm *direct = NULL;
	int mixed = 0;
	sound.prefill = 0;
	for (int j = 0; j < (exclusive ? 1 : MAX_CLIENTS); j++) {
		Client *c = exclusive ? exclusive : clients[j];
		if (!c || !c->queued) continue;
		if (!exclusive && !sound_audible(c)) { c->queued = 0; continue; }
		struct desk_pcm *b = &c->pcm[c->next];
		if (exclusive && !active) direct = b;
		else {
			if (!active) memset(mix, 0, sizeof mix);
			for (int i = 0; i < b->frames; i++) mix[i] += b->samples[i] - 128;
		}
		c->queued--;
		c->next = (c->next + 1) % 3;
		active = 1;
		sound.st.mixed++;
		mixed = 1;
	}
	if (sound.streaming && !mixed) sound.st.gaps++;
	sound.streaming = mixed;
	if (mixed) sound.last_mixed = now;
	Win *front = wm_front();
	int authorize = sound.input == INPUT_MIC && sound.ready && !sound.permission;
	int capture = sound.input == INPUT_MIC && sound.permission == 1 && mac && mac->cl &&
		      mac->cl->pid == sound.owner && (uint32_t)(now - sound.request) < 100;
	if (!capture) {
		sound.owner = 0;
		sound.count = 0;
	}
	if (!sound.sent && (active || capture || authorize || (sound.enabled && !sound.ready))) {
		sound.tx[0] = capture ? 'M' : active ? 'P' : authorize ? 'A' : '?';
		if (!active || sound.mute || !sound.volume) memset(sound.tx + 1, 128, DESK_FRAMES);
		else if (direct) sound_direct(direct);
		else for (int i = 0; i < DESK_FRAMES; i++) {
			int sample = scaled(128 + mix[i], sound.volume);
			sound.tx[i+1] = sample;
			if (abs(sample - 128) > sound.output_peak) sound.output_peak = abs(sample - 128);
		}
		if (sound.fd >= 0) sound.sent = PACKET;
		if (active && quadra_pcm >= 0) {
			/* The local device accepts one complete block or EAGAIN.
			 * Drop on congestion rather than stall input or queue stale audio. */
			ssize_t n = write(quadra_pcm, sound.tx + 1, DESK_FRAMES);
			if (n == DESK_FRAMES) sound.st.written++;
			else if (n < 0 && errno == EAGAIN) sound.st.refused++;
			if (n != DESK_FRAMES && !(n < 0 && (errno == EAGAIN || errno == EINTR))) {
				close(quadra_pcm);
				quadra_pcm = -1;
			}
		}
	}
	if (sound.fd >= 0 && sound.sent) {
		int n = send(sound.fd, sound.tx + PACKET - sound.sent, sound.sent, MSG_NOSIGNAL);
		if (n > 0) sound.sent -= n;
		else if (n < 0 && errno != EAGAIN && errno != EINTR && errno != ENOTCONN)
			sound_disconnect(now);
	}
	for (int k = 0; sound.fd >= 0 && k < 4; k++) {
		int n = recv(sound.fd, sound.rx + sound.received, PACKET - sound.received, MSG_DONTWAIT);
		if (n <= 0) {
			if (!n || (errno != EAGAIN && errno != EINTR && errno != ENOTCONN))
				sound_disconnect(now);
			break;
		}
		sound.received += n;
		if (sound.received != PACKET) continue;
		sound.received = 0;
		sound.ready = 1;
		if (sound.input == INPUT_MIC && sound.rx[0] == 'X') sound.permission = -1;
		if (authorize && sound.rx[0] == 'A') sound.permission = 1;
		if (capture && sound.rx[0] == 'M' && sound.count < 4) {
			uint8_t *b = sound.mic[(sound.read + sound.count++) % 4];
			memcpy(b, sound.rx + 1, DESK_FRAMES);
			for (int i = 0; i < DESK_FRAMES; i++) {
				int peak = abs(b[i] - 128);
				if (peak > sound.input_peak) sound.input_peak = peak;
			}
		}
	}
	if (sound.fd >= 0 && !sound.ready && (int)(now - sound.retry) >= 0)
		sound_disconnect(now);
	if ((int)(now - sound.refresh) >= 0) {
		if (sound.panel && front == sound.panel) sound_draw(0);
		sound.input_peak /= 2;
		sound.output_peak /= 2;
		sound.refresh = now + 150;
	}
	if (active || capture || sound.sent || (sound.fd >= 0 && !sound.ready)) {
		static unsigned fraction;
		fraction += 1000 * DESK_FRAMES;
		sound.next += fraction / 22050;
		fraction %= 22050;
		/* The kernel wakes up to a jiffy late (10 ms at 100 Hz, 16.7 ms
		 * at 60). Keep the sample clock through short delays instead of
		 * losing a whole block on each late poll. */
		if ((int)(now - sound.next) >= (quadra_pcm >= 0 ? 50 : 0)) {
			if (quadra_pcm >= 0) sound.st.resync++;
			sound.next = now + 16;
		}
	} else if (!sound.enabled && sound.fd < 0 && !sound.panel &&
	           !sound.input_peak && !sound.output_peak) {
		/* Local playback has no bridge to check. The client socket will
		 * wake poll for the next block and restart the sample clock. */
		sound.dormant = 1;
		sound.next = 0;
	} else sound.next = now + (sound.panel || authorize ? 100 : 1000);
}
