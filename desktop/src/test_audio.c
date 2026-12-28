/* Exercise the desktop mixer with two clients and a local stand-in for QEMU. */
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include "wm.h"
#include "prefs.h"

#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#define SOCK_NONBLOCK 0
#endif
#define MAX_CLIENTS 2
typedef struct Client {
	pid_t pid;
	int verified_mac;
	uint32_t sound_until;
	struct desk_pcm pcm[3];
	unsigned queued, next;
} Client;
static Client *clients[MAX_CLIENTS];
static Win front = {.id = 1, .flags = DESK_WF_RAW}, other = {.id = 2, .flags = DESK_WF_RAW};
Win *wm_wins[MAX_WINDOWS] = {&front, &other};
int wm_nwins = 2;
static int fullscreen, overview;
static Surface screen;
static int damages;
static Rect last_damage;
Win *wm_front(void) { return &front; }
int wm_fullscreen(const Win *w) { return w == &front && fullscreen; }
int wm_audio_visible(Win *w)
{
	return !overview && !w->phase && !w->minimized && !w->shaded &&
	       w->space == front.space && (!w->exclusive || wm_fullscreen(w));
}
Win *wm_active_mac(void) { return wm_audio_visible(&front) ? &front : NULL; }
void wm_damage(Win *w, Rect r)
{
	assert(w == &front);
	last_damage = r;
	damages++;
}
void wm_select(Win *w) {}
Win *wm_create(int w, int h, int x, int y, const char *title, int flags,
	       uint8_t *buf, int stride, Client *cl, int kind) { return NULL; }
static uint32_t test_now = 1000;
static uint32_t now_ms(void) { return test_now; }
static int send_msg(Client *c, void *msg, int len, int fd) { return len; }
static int alert_saved = -1;
int panels_set_pref(int slot, int value) { if (slot == P_ALERT) alert_saved = value; return 0; }
#include "desk_audio.h"

static void check_input(Client *c, int expected)
{
	struct desk_pcm p = {.capture = 1};
	sound_packet(c, &p);
	assert(p.frames == DESK_FRAMES);
	for (int i = 0; i < p.frames; i++) assert(p.samples[i] == expected);
}

static void check_damage(Rect expected)
{
	static uint8_t before[SOUND_W * SOUND_H];
	assert(damages == 1 && !memcmp(&last_damage, &expected, sizeof expected));
	memcpy(before, front.buf, sizeof before);
	sound_draw(1);
	assert(!memcmp(before, front.buf, sizeof before));
	damages = 0;
}

static void check_panel(void)
{
	static uint8_t panel[SOUND_W * SOUND_H];
	palette_init();
	sound_ui = (UiState){0};
	sound.panel = &front;
	front.buf = panel;
	sound.input_peak = sound.output_peak = 0;
	sound_draw(1);
	Rect all = rect_make(0, 0, SOUND_W, SOUND_H);
	check_damage(all);
	for (int i = 0; i < 50; i++) sound_tick(2000 + i * 100);
	assert(!damages);
	sound.output_peak = 128;
	sound_draw(0);
	check_damage(rect_make(268, 40, 106, 11));
	sound.output_peak = 111;
	sound_draw(0);
	assert(!damages); /* Still twelve bars. */
	sound.output_peak = 110;
	sound_draw(0);
	check_damage(rect_make(367, 40, 7, 11));
	sound.input_peak = 1;
	sound_draw(0);
	check_damage(rect_make(268, 147, 7, 11));
	sound.input_peak = 0;
	sound_draw(0);
	check_damage(rect_make(268, 147, 7, 11));

	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_DOWN, .x=100, .y=45});
	check_damage(rect_make(96, 37, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_MOVE, .x=245, .y=45});
	check_damage(rect_make(96, 37, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_UP, .x=245, .y=45});
	assert(!damages && !sound.drag && sound.volume == 100);
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_DOWN, .x=100, .y=152});
	check_damage(rect_make(96, 144, 154, 17));
	sound_event(&(struct desk_event){.kind=DESK_EV_MOUSE_UP, .x=245, .y=152, .value=DESK_CANCEL});
	assert(!damages && !sound.drag && sound.gain == 0);

	sound.ready = 1;
	sound.input = INPUT_MIC;
	sound_draw(0);
	check_damage(all);
	sound.permission = -1;
	sound_draw(0);
	check_damage(all);
	sound_disconnect(7000);
	sound_draw(0);
	check_damage(all);
	sound_event(&(struct desk_event){.kind=DESK_EV_CLOSE});
	assert(!sound.panel);
	puts("PASS: idle Sound panel, meter and slider damage, device and permission redraw");
}

static void check_silence(int fd, uint8_t *block, int kind)
{
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET);
	assert(block[0] == kind);
	for (int i = 1; i < PACKET; i++) assert(block[i] == 128);
}

static void check_exclusive(int fd, Client *a, Client *b)
{
	struct desk_pcm song = {.frames = DESK_FRAMES}, beep = {.frames = 1, .samples = {225}};
	uint8_t block[PACKET];
	for (int i = 0; i < DESK_FRAMES; i++) song.samples[i] = i;
	/* A standalone console without a dedicated Space retains the mixer. */
	fullscreen = 1;
	sound_packet(a, &beep);
	sound_packet(b, &beep);
	sound.next = 0;
	sound_tick(now_ms());
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET && block[1] == 255);
	sound_packet(a, &beep);
	sound_packet(b, &beep);
	front.exclusive = 1;
	sound_packet(a, &song);
	sound_packet(b, &beep);
	assert(a->queued == 1 && !b->queued);
	sound.next = 0;
	sound_tick(now_ms());
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET);
	assert(block[0] == 'P' && !memcmp(block + 1, song.samples, DESK_FRAMES));
	for (int i = 0; i < 2; i++) {
		sound.volume = i ? 33 : 65;
		sound_packet(a, &song);
		sound.next = 0;
		sound_tick(now_ms());
		assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET);
		for (int k = 0; k < DESK_FRAMES; k++)
			assert(block[k+1] == scaled(song.samples[k], sound.volume));
	}
	sound.volume = 100;
	sound.mute = 1;
	sound_packet(a, &beep);
	sound.next = 0;
	sound_tick(now_ms());
	check_silence(fd, block, 'P');
	sound.mute = 0;
	sound_packet(a, &beep);
	sound.next = 0;
	sound_tick(now_ms());
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET && block[1] == 225);
	for (int i = 2; i < PACKET; i++) assert(block[i] == 128);

	/* Capture still requires consent and focus. A Space loses both its
	 * queued playback and pending microphone data on entering Overview. */
	sound.input = INPUT_MIC;
	sound.permission = -1;
	check_input(a, 128);
	assert(!sound.owner);
	sound.permission = 1;
	check_input(b, 128);
	check_input(a, 128);
	assert(sound.owner == a->pid);
	sound.count = 1;
	sound_packet(a, &song);
	overview = 1;
	fullscreen = 0;
	sound.next = now_ms() + 10;
	sound_tick(now_ms());
	assert(!a->queued && !sound.count && !sound.owner && sound.permission == 1);
	check_input(a, 128);
	sound_packet(a, &song);
	sound_packet(b, &beep);
	assert(!a->queued && !b->queued && !sound.owner);
	overview = 0;
	fullscreen = 1;
	sound_packet(a, &song);
	sound_packet(a, &song);
	assert(a->queued == 2);
	fullscreen = front.exclusive = 0;
	sound.input = INPUT_OFF;
	sound.permission = 0;
	sound_packet(b, &beep);
	assert(!a->queued && b->queued == 1);
	other.space = 1;
	sound.next = 0;
	sound_tick(now_ms());
	assert(!b->queued && recv(fd, block, PACKET, MSG_DONTWAIT) < 0 && errno == EAGAIN);
	other.space = 0;
	other.minimized = 1;
	sound_packet(b, &beep);
	assert(!b->queued);
	other.minimized = 0;
	sound_packet(b, &beep);
	sound.next = 0;
	sound_tick(now_ms());
	assert(recv(fd, block, PACKET, MSG_DONTWAIT) == PACKET && block[1] == 225);
	puts("PASS: dedicated Mac playback, volume, capture, hidden guests and queue handoff");
}

static int pending(int fd)
{
	uint8_t block[DESK_FRAMES];
	int n = 0;
	while (read(fd, block, sizeof block) == DESK_FRAMES) n++;
	return n;
}

/* Prefill for the Quadra driver, the early mixer run and the sound rung. */
static void check_prefill(Client *a, Client *b)
{
	int fd[2];
	struct desk_pcm left = {.frames = 3, .samples = {198, 0, 255}};
	assert(pipe(fd) == 0 && fcntl(fd[0], F_SETFL, O_NONBLOCK) == 0);
	quadra_pcm = fd[1];
	sound.test = sound.alert = sound.mute = 0;
	a->queued = b->queued = 0;
	sound.next = 0;
	sound_tick(now_ms());	/* nothing queued: the stream is idle */
	assert(!sound.streaming);

	/* After a pause the first block waits for a second... */
	test_now += 1000;
	a->sound_until = 0;
	sound_packet(a, &left);
	assert(sound.prefill && a->queued == 1);
	assert(mac_sound_playing(a->sound_until, test_now) &&
	       !mac_sound_playing(a->sound_until, test_now + MAC_SOUND_HOLD_MS));
	assert(sound_timeout(now_ms(), -1) == SOUND_PREFILL_MS && !sound_due(now_ms()));
	sound_tick(now_ms());
	assert(!pending(fd[0]) && a->queued == 1);
	/* ...then both go out back to back. */
	test_now += 5;
	sound_packet(a, &left);
	assert(!sound.prefill && sound_due(now_ms()));
	sound_tick(now_ms());
	assert(sound_due(now_ms()));
	sound_tick(now_ms());
	assert(pending(fd[0]) == 2 && !a->queued && !sound_due(now_ms()));
	/* In a running stream a block goes out on the clock as before. */
	test_now += 17;
	sound_packet(a, &left);
	assert(!sound.prefill && sound_due(now_ms()));
	sound_tick(now_ms());
	assert(pending(fd[0]) == 1);

	/* No second block within SOUND_PREFILL_MS: the first plays alone. */
	test_now += 17;
	sound_tick(now_ms());	/* a gap ends the stream */
	assert(!sound.streaming);
	test_now += 1000;
	sound_packet(a, &left);
	assert(sound.prefill);
	test_now += SOUND_PREFILL_MS - 1;
	assert(!sound_due(now_ms()));
	test_now += 1;
	assert(sound_due(now_ms()));
	sound_tick(now_ms());
	assert(pending(fd[0]) == 1 && !sound.prefill);

	/* Blocks of exact silence still play but do not hold the rung. */
	struct desk_pcm quiet = {.frames = 3, .samples = {128, 128, 128}};
	a->sound_until = 0;
	test_now += 17;
	sound_packet(a, &quiet);
	assert(a->queued == 1 && !a->sound_until);
	a->queued = 0;

	/* A hidden Mac's blocks are not played and raise nothing. */
	other.minimized = 1;
	b->sound_until = 0;
	sound_packet(b, &left);
	assert(!b->queued && !b->sound_until);
	other.minimized = 0;
	close(fd[0]);
	close(fd[1]);
	quadra_pcm = -1;
	puts("PASS: prefill, early mixer run and sound hold");
}

/* What DESK_WELCOME tells clients about sound output (sound_no_output). */
static void check_no_output(void)
{
	int saved_pcm = quadra_pcm, saved_enabled = sound.enabled;
	quadra_pcm = -1;
	sound.enabled = 0;
	assert(sound_no_output());	/* a 68030: no Quadra speaker, no bridge */
	quadra_pcm = 7;
	assert(!sound_no_output());	/* Quadra 610/800 speaker */
	quadra_pcm = -1;
	sound.enabled = 1;
	assert(!sound_no_output());	/* copland-audio bridge (QEMU) */
	quadra_pcm = saved_pcm;
	sound.enabled = saved_enabled;
	puts("PASS: no sound output reported only without a speaker and a bridge");
}

int main(void)
{
	int fd[2];
	Client a = {.pid = 1, .verified_mac = 1}, b = {.pid = 2, .verified_mac = 1};
	check_no_output();
	clients[0] = &a;
	clients[1] = &b;
	front.cl = &a;
	other.cl = &b;
	(void)sound_init;
	(void)sound_open;
	assert(!sound_timeout(now_ms(), 50));
	assert(socketpair(AF_UNIX, SOCK_STREAM, 0, fd) == 0);
	sound.fd = fd[0];
	sound.ready = 1;
	sound.volume = 100;
	struct desk_pcm left = {.frames = 3, .samples = {198, 0, 255}};
	struct desk_pcm right = {.frames = 3, .samples = {100, 0, 255}};
	sound_packet(&a, &left);
	sound_packet(&b, &right);
	sound_tick(now_ms());
	uint8_t block[PACKET];
	assert(recv(fd[1], block, PACKET, MSG_DONTWAIT) == PACKET);
	assert(block[0] == 'P' && block[1] == 170 && !block[2] && block[3] == 255);
	for (int i = 4; i < PACKET; i++) assert(block[i] == 128);

	check_exclusive(fd[1], &a, &b);
	sound_event(&(struct desk_event){.kind = DESK_EV_MOUSE_DOWN, .x = 140, .y = 127});
	assert(sound.input == INPUT_OFF);
	sound_event(&(struct desk_event){.kind = DESK_EV_MOUSE_UP, .x = 140, .y = 127});
	assert(sound.input == INPUT_MIC);
	check_input(&a, 128);
	assert(!sound.owner);
	sound.next = 0;
	sound_tick(now_ms());
	check_silence(fd[1], block, 'A');
	sound.permission = 1;
	check_input(&a, 128);
	assert(sound.owner == a.pid);
	sound.next = 0;
	sound_tick(now_ms());
	check_silence(fd[1], block, 'M');
	memset(sound.mic, 177, sizeof sound.mic);
	sound.count = 2;
	check_input(&b, 128);
	front.shaded = 1;
	check_input(&a, 128);
	front.shaded = 0;
	check_input(&a, 177);
	assert(sound.count == 1);
	sound.gain = 200;
	check_input(&a, 226);
	assert(!sound.count);
	sound.count = 1;
	sound.gain = 100;
	front.cl = &b;
	check_input(&b, 128);
	assert(!sound.count && sound.owner == b.pid);
	sound_disconnect(now_ms());
	assert(!sound.owner && !sound.permission && sound.input == INPUT_OFF);
	close(fd[1]);

	front.cl = &a;
	other.cl = &b;
	assert(pipe(fd) == 0);
	quadra_pcm = fd[1];
	front.exclusive = fullscreen = 1;
	/* Local silence has no timer. A packet from a hidden client leaves
	 * it asleep, the first audible block must restart it immediately. */
	sound.input_peak = sound.output_peak = 0;
	sound.next = 0;
	sound_tick(now_ms());
	assert(sound_timeout(now_ms(), -1) == -1 && sound_timeout(now_ms(), 300) == 300);
	sound_packet(&b, &right);
	assert(sound_timeout(now_ms(), -1) == -1);
	sound_packet(&a, &left);
	assert(!sound_timeout(now_ms(), 300));
	sound_packet(&b, &right);
	sound_tick(now_ms());
	assert(sound_timeout(now_ms(), 300) > 0 && sound_timeout(now_ms(), 300) <= 17);
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	assert(block[0] == 198 && block[1] == 0 && block[2] == 255);
	sound.next = 0;
	sound_tick(now_ms());
	assert(sound_timeout(now_ms(), -1) == -1);
	sound.test = 1;
	assert(!sound_timeout(now_ms(), 300));
	sound_tick(now_ms());
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	assert(block[0] != 128);
	sound.next = 0;
	sound.test = sound.mute = 1;
	sound_tick(now_ms());
	assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	for (int i = 0; i < DESK_FRAMES; i++) assert(block[i] == 128);
	/* SIGUSR1 counters: a fourth queued block is dropped, the device
	 * takes one block a tick, and the first empty tick is one gap. */
	unsigned full = sound.st.full, written = sound.st.written, gaps = sound.st.gaps;
	sound.test = sound.mute = 0;
	for (int i = 0; i < 4; i++) sound_packet(&a, &left);
	assert(sound.st.full == full + 1 && a.queued == 3);
	for (int i = 0; i < 3; i++) {
		sound.next = 0;
		sound_tick(now_ms());
		assert(read(fd[0], block, PACKET) == DESK_FRAMES);
	}
	assert(sound.st.written == written + 3 && sound.st.gaps == gaps && sound.streaming);
	sound.next = 0;
	sound_tick(now_ms());
	assert(sound.st.gaps == gaps + 1 && !sound.streaming);
	close(fd[0]);
	close(fd[1]);
	quadra_pcm = -1;
	front.exclusive = fullscreen = 0;
	check_prefill(&a, &b);
	check_panel();
	puts("PASS: audio mixing, clipping, consent and foreground capture");
	return 0;
}
