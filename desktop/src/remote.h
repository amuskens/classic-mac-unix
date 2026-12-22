/* Included by server.c. One RFB viewer on a session-only Unix socket.
 * SSH handles authentication and encryption. Never listen for VNC on IP.
 * All I/O is nonblocking. Encode a strip at a time from the compositor. */
#define RFB_PATH "/run/desk/screen"
#define REMOTE_MODE "/etc/remote/mode"
enum { SSH_ON = 1, SHARE_ON = 2, INPUT_ON = 4, RW = 380, RH = 188 };
static int remote_mode, remote_available, remote_listener = -1, viewer = -1;
static pid_t ssh_pid;
static Win *remote_win;
static const char *remote_error;
static struct {
	int phase, have, sent, size, bytes, be, pending, buttons, mods;
	unsigned shift[3], max[3];
	uint8_t in[4096], out[8192], keys[128];
	uint32_t lut[256];
	Rect dirty, request, frame;
	int x, y;
} rf;

static void remote_draw(void);
static unsigned r16(const uint8_t *p) { return p[0]*256u + p[1]; }
static void w16(uint8_t *p, int n) { p[0] = n >> 8; p[1] = n; }
static uint32_t remote_pixel(const uint8_t *c)
{
	uint32_t v = 0;
	for (int k = 0; k < 3; k++)
		v |= ((c[k] * rf.max[k] + 127u) / 255u) << rf.shift[k];
	return v;
}
static int remote_format(const uint8_t *p)
{
	if ((p[0] != 8 && p[0] != 16 && p[0] != 32) || !p[3]) return 0;
	rf.bytes = p[0]/8;
	rf.be = p[2];
	for (int k = 0; k < 3; k++) {
		rf.max[k] = r16(p+4+2*k);
		rf.shift[k] = p[10+k];
		if (!rf.max[k] || rf.shift[k] >= p[0] || rf.max[k] > (0xffffffffu >> (32-p[0]+rf.shift[k])))
			return 0;
	}
	for (int i = 0; i < 256; i++) rf.lut[i] = remote_pixel(desk_palette[i]);
	return 1;
}
static void remote_strip(void)
{
	if (rect_empty(rf.frame)) {
		if (!rf.pending) return;
		Rect r = rect_isect(rf.dirty, rf.request);
		if (rect_empty(r)) return;
		if (r.x0 == rf.dirty.x0 && r.y0 == rf.dirty.y0 &&
		    r.x1 == rf.dirty.x1 && r.y1 == rf.dirty.y1) rf.dirty = (Rect){0};
		rf.pending = 0;
		rf.frame = r;
		rf.x = r.x0;
		rf.y = r.y0;
		memset(rf.out, 0, 16);
		rf.out[3] = 1; /* one Raw rectangle */
		w16(rf.out+4,r.x0); w16(rf.out+6,r.y0);
		w16(rf.out+8,r.x1-r.x0); w16(rf.out+10,r.y1-r.y0);
		rf.size = 16;
	}
	while (rf.size + rf.bytes <= sizeof rf.out) {
		int pos = rf.y*screen.w + rf.x;
		uint8_t pixel = screen.pix[rf.y*screen.stride+rf.x];
		uint32_t v = rf.lut[pixel];
		if (wm_rgb && pixel == WM_DIRECT && wm_rgb[pos]) {
			uint32_t c = wm_rgb[pos];
			v = remote_pixel((uint8_t[]){c>>16,c>>8,c});
		}
		for (int k = 0; k < rf.bytes; k++)
			rf.out[rf.size++] = v >> (8*(rf.be ? rf.bytes-1-k : k));
		if (++rf.x == rf.frame.x1) {
			rf.x = rf.frame.x0;
			if (++rf.y == rf.frame.y1) { rf.frame = (Rect){0}; break; }
		}
	}
}
static int remote_code(unsigned sym)
{
	/* Keep keypad keysyms distinct even when the viewer reports the
	 * navigation legends of a PC keypad with Num Lock off. */
	static const uint8_t keypad[] = {
		KEY_KP0, KEY_KP1, KEY_KP2, KEY_KP3, KEY_KP4,
		KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9
	};
	if (sym >= 0xffb0 && sym <= 0xffb9) return keypad[sym - 0xffb0];
	if (sym >= 32 && sym < 127)
		for (int c = 1; c <= KEY_SPACE; c++)
			if (key_char(c,0) == sym || key_char(c,1) == sym) return c;
	if (sym >= 0xffbe && sym <= 0xffc7) return KEY_F1 + sym-0xffbe;
	switch (sym) {
	case 0xff0b: case 0xff7f: return KEY_NUMLOCK; /* Clear */
	case 0xff8d: return KEY_KPENTER;
	case 0xff95: return KEY_KP7;
	case 0xff96: return KEY_KP4;
	case 0xff97: return KEY_KP8;
	case 0xff98: return KEY_KP6;
	case 0xff99: return KEY_KP2;
	case 0xff9a: return KEY_KP9;
	case 0xff9b: return KEY_KP3;
	case 0xff9c: return KEY_KP1;
	case 0xff9d: return KEY_KP5;
	case 0xff9e: return KEY_KP0;
	case 0xff9f: case 0xffae: return KEY_KPDOT;
	case 0xffaa: return KEY_KPASTERISK;
	case 0xffab: return KEY_KPPLUS;
	case 0xffac: return KEY_KPCOMMA;
	case 0xffad: return KEY_KPMINUS;
	case 0xffaf: return KEY_KPSLASH;
	case 0xffbd: return KEY_KPEQUAL;
	case 0xffc8: return KEY_F11;
	case 0xffc9: return KEY_F12;
	case 0xff08: return KEY_BACKSPACE;
	case 0xff09: return KEY_TAB;
	case 0xff0d: return KEY_ENTER;
	case 0xff1b: return KEY_ESC;
	case 0xffff: return KEY_DELETE;
	case 0xff50: return KEY_HOME;
	case 0xff51: return KEY_LEFT;
	case 0xff52: return KEY_UP;
	case 0xff53: return KEY_RIGHT;
	case 0xff54: return KEY_DOWN;
	case 0xff55: return KEY_PAGEUP;
	case 0xff56: return KEY_PAGEDOWN;
	case 0xff57: return KEY_END;
	case 0xffe1: case 0xffe2: return KEY_LEFTSHIFT;
	case 0xffe3: case 0xffe4: return KEY_LEFTCTRL;
	case 0xffe7: case 0xffe8: case 0xffeb: case 0xffec: return KEY_LEFTMETA;
	case 0xffe9: case 0xffea: return KEY_LEFTALT;
	default: return 0;
	}
}
static void remote_key(int code, int down, uint32_t now)
{
	if (!code || code >= sizeof rf.keys || (!down && !rf.keys[code])) return;
	int bit = code == KEY_LEFTMETA ? DESK_MOD_META : code == KEY_LEFTSHIFT ? DESK_MOD_SHIFT :
	          code == KEY_LEFTCTRL ? DESK_MOD_CTRL : code == KEY_LEFTALT ? DESK_MOD_ALT : 0;
	if (down) rf.mods |= bit; else rf.mods &= ~bit;
	int value = down && rf.keys[code] ? 2 : down;
	rf.keys[code] = down;
	wm_key(code, value, down ? key_char(code, (mods | rf.mods) & DESK_MOD_SHIFT) : 0, mods | rf.mods, now);
}
static void remote_buttons(int mask, uint32_t now)
{
	int changed = rf.buttons ^ mask;
	rf.buttons = mask;
	for (int i = 0; i < 3; i++)
		if (changed & (1<<i)) wm_button(i == 0 ? 0 : 3-i, !!(mask & (1<<i)), now);
}
static void remote_drop(void)
{
	if (viewer < 0) return;
	close(viewer);
	viewer = -1;
	uint32_t now = now_ms();
	for (int i = 1; i < sizeof rf.keys; i++)
		if (rf.keys[i]) remote_key(i, 0, now);
	remote_buttons(0, now);
	memset(&rf, 0, sizeof rf);
	remote_draw();
}
/* Return consumed bytes, zero for fragmented input or -1 on invalid data.
 * Consume at most one handshake step per write. */
static int remote_message(uint32_t now)
{
	uint8_t *p = rf.in;
	int n = rf.have;
	if (rf.phase == 0) {
		if (n < 12) return 0;
		if (!memcmp(p,"RFB 003.003\n",12)) {
			memcpy(rf.out,"\0\0\0\1",4); rf.size = 4; rf.phase = 2;
		} else if (!memcmp(p,"RFB 003.008\n",12)) {
			rf.out[0] = rf.out[1] = 1; rf.size = 2; rf.phase = 1;
		} else return -1;
		return 12;
	}
	if (rf.phase == 1) {
		if (*p != 1) return -1;
		memset(rf.out,0,4); rf.size = 4; rf.phase++;
		return 1;
	}
	if (rf.phase == 2) {
		uint8_t init[31] = {0,0,0,0,8,8,0,1,0,7,0,7,0,3,5,2,0,0,0,0,0,0,0,7};
		w16(init,screen.w); w16(init+2,screen.h);
		memcpy(init+24,"Copland",7);
		memcpy(rf.out,init,sizeof init); rf.size = sizeof init;
		remote_format(init+4);
		rf.phase++;
		return 1;
	}
	switch (*p) {
	case 0:
		if (n < 20) return 0;
		return remote_format(p+4) ? 20 : -1;
	case 2: /* Raw is mandatory even if omitted from SetEncodings. */
		if (n < 4) return 0;
		if (r16(p+2) > 1023) return -1;
		return n >= 4+4*r16(p+2) ? 4+4*r16(p+2) : 0;
	case 3: {
		if (n < 10) return 0;
		Rect r = rect_isect(rect_make(r16(p+2),r16(p+4),r16(p+6),r16(p+8)),
		                   rect_make(0,0,screen.w,screen.h));
		if (rect_empty(r)) return -1;
		rf.request = rf.pending ? rect_union(r,rf.request) : r;
		rf.pending = 1;
		if (!p[1]) rf.dirty = rect_union(rf.dirty,r);
		return 10;
	}
	case 4:
		if (n < 8) return 0;
		if ((remote_mode & INPUT_ON) && !r16(p+4))
			remote_key(remote_code(r16(p+6)), !!p[1], now);
		return 8;
	case 5:
		if (n < 6) return 0;
		if (remote_mode & INPUT_ON) {
			wm_mouse_abs(r16(p+2),r16(p+4),now);
			remote_buttons(p[1] & 7,now);
			if (p[1] & 24) wm_scroll(p[1] & 8 ? -1 : 1, now);
		}
		return 6;
	case 6: /* Ignore clipboard. */
		if (n < 8) return 0;
		if (r16(p+4) || r16(p+6) > sizeof rf.in-8) return -1;
		return n >= 8+r16(p+6) ? 8+r16(p+6) : 0;
	default: return -1;
	}
}
static int remote_injecting, remote_starting;
static struct pollfd remote_poll(void)
{
	if (users_active()) {
		remote_drop();
		return (struct pollfd){-1,0,0};
	}
	if (viewer < 0) return (struct pollfd){remote_listener,POLLIN,0};
	int write_ready = rf.size || !rect_empty(rf.frame) ||
	                  (rf.pending && !rect_empty(rect_isect(rf.dirty,rf.request)));
	return (struct pollfd){viewer, POLLIN | (write_ready ? POLLOUT : 0), 0};
}
static void remote_started(void)
{
	if (remote_starting && !access("/run/desk/ssh.pid",F_OK)) {
		remote_starting = 0;
		remote_draw();
	}
}
static void remote_service(struct pollfd p, uint32_t now)
{
	if (p.fd < 0 || users_active()) return;
	if (viewer < 0) {
		if (p.fd != remote_listener || !(p.revents & POLLIN)) return;
		viewer = accept4(remote_listener,NULL,NULL,SOCK_NONBLOCK|SOCK_CLOEXEC);
		if (viewer < 0) return;
		/* The viewer sees the desktop's copy of the screen: no Mac may
		 * draw past it (direct drawing, docs/desktop.md) */
		wm_direct_stop();
		memcpy(rf.out,"RFB 003.008\n",12);
		rf.size = 12;
		rf.dirty = rect_make(0,0,screen.w,screen.h);
		remote_draw();
		return;
	}
	if (p.fd != viewer) return;
	if (p.revents & (POLLERR|POLLHUP|POLLNVAL)) { remote_drop(); return; }
	if (p.revents & POLLOUT) {
		if (!rf.size) remote_strip();
		if (rf.size) {
			int n = write(viewer, rf.out+rf.sent, rf.size-rf.sent);
			if (n > 0) rf.sent += n;
			else if (errno != EAGAIN && errno != EINTR) { remote_drop(); return; }
			if (rf.sent == rf.size) rf.size = rf.sent = 0;
		}
	}
	if ((p.revents & POLLIN) && rf.have < sizeof rf.in) {
		int n = read(viewer,rf.in+rf.have,sizeof rf.in-rf.have);
		if (!n || (n < 0 && errno != EAGAIN && errno != EINTR)) { remote_drop(); return; }
		if (n > 0) rf.have += n;
	}
	while (rf.have && !users_active()) {
		if (rf.phase < 3 && rf.size) break;
		if (rf.phase == 3 && !rf.in[0] && (rf.size || !rect_empty(rf.frame))) break;
		remote_injecting = 1;
		int n = remote_message(now);
		remote_injecting = 0;
		if (n < 0) { remote_drop(); return; }
		if (!n) break;
		rf.have -= n;
		memmove(rf.in,rf.in+n,rf.have);
	}
}

static UiState remote_ui;
static UiControl remote_checks[3];
static void remote_draw(void)
{
	if (!remote_win) return;
	Surface s;
	surface_init(&s,remote_win->buf,RW,RH,RW);
	gfx_fill(&s,s.clip,C_WHITE);
	gfx_text(&s,16,21,"Remote Access",C_BLACK,1);
	gfx_text(&s,211,21,viewer >= 0 ? "Viewer connected" : "No viewer",C_BLUE,0);
	gfx_hline(&s,14,RW-14,30,C_GRAY3);
	const char *labels[] = {"Allow SSH login with test key", "Share desktop over SSH", "Allow keyboard and mouse"};
	int admin = remote_available && session_admin();
	for (int i = 0; i < 3; i++) {
		int enabled = admin && (!i || (remote_mode & (1<<(i-1))));
		remote_checks[i] = (UiControl){.id=i+1, .kind=UI_CHECK, .r=rect_make(17,38+i*28,293,22),
			.label=labels[i], .value=!!(remote_mode & (1<<i)),
			.flags=UI_BOLD | (enabled ? 0 : UI_DISABLED)};
	}
	ui_draw(&s, &remote_ui, remote_checks, 3);
	gfx_hline(&s,14,RW-14,127,C_GRAY3);
	const char *msg = !remote_available ? "Requires a test image with a public key." :
	                  !session_admin() ? "Administrator access required." :
	                  remote_error ? remote_error :
	                  !ssh_pid ? "New SSH connections are off." :
	                  remote_starting ? "Starting SSH..." :
	                  "SSH login: mac     Port: 22     Key only";
	gfx_text(&s,16,148,msg,C_BLACK,0);
	gfx_text(&s,16,170,"Turning off SSH leaves existing shells open.",C_BLACK,0);
	wm_damage(remote_win,s.clip);
}
static void remote_apply(int mode)
{
	remote_error = NULL;
	if (mode != remote_mode || !(mode & SHARE_ON)) remote_drop();
	if (!(mode & SHARE_ON) && remote_listener >= 0) {
		close(remote_listener);
		remote_listener = -1;
		unlink(RFB_PATH);
	}
	if (!(mode & SSH_ON) && ssh_pid > 0) {
		kill(ssh_pid,SIGTERM);
		ssh_pid = 0;
	}
	if ((mode & SSH_ON) && !ssh_pid) {
		unlink("/run/desk/ssh.pid");
		remote_starting = 1;
		ssh_pid = fork();
		if (!ssh_pid) {
			execl("/usr/sbin/desk-ssh","desk-ssh",(char *)NULL);
			_exit(127);
		}
		if (ssh_pid < 0) {
			ssh_pid = 0;
			remote_error = "Could not start SSH.";
			mode = 0;
		}
	}
	if ((mode & SHARE_ON) && remote_listener < 0) {
		struct sockaddr_un addr = {.sun_family=AF_UNIX,.sun_path=RFB_PATH};
		unlink(RFB_PATH);
		int fd = socket(AF_UNIX,SOCK_STREAM|SOCK_NONBLOCK|SOCK_CLOEXEC,0);
		if (fd < 0 || bind(fd,(void *)&addr,sizeof addr) || chmod(RFB_PATH,0600) ||
		    chown(RFB_PATH,sess_uid,sess_gid) || listen(fd,1)) {
			if (fd >= 0) close(fd);
			unlink(RFB_PATH);
			remote_error = "Screen sharing could not start.";
			mode = SSH_ON;
		} else remote_listener = fd;
	}
	if (!ssh_pid) remote_starting = 0;
	remote_mode = mode;
	remote_draw();
}
/* The Remote Access mode this desktop wants, for remote-ssh-watch
 * (docs/remote-access.md, "When desk is not running"): while desk runs,
 * the watch follows this file, not /etc/remote/mode, so it never serves
 * SSH that desk keeps off (another session user, an untrusted boot, a
 * switch turned off whose /etc/remote/mode could not be written). In
 * root's /run/desk, which S49desktop makes; no file outside a real boot. */
#define REMOTE_POLICY "/run/desk/remote-mode"
/* remote-ssh-watch does no periodic work while desk's server listens
 * (it parks in one long sleep): wake it when that may have changed, so it
 * follows the new mode or takes over at once. As `remote-ssh-watch wake`
 * does: leave the wake file, then stop the watch's own sleep, only a
 * "sleep" whose parent is the watch's pid. */
static long remote_read_pid(const char *path)
{
	char buf[24];
	int fd = open(path, O_RDONLY|O_CLOEXEC|O_NOFOLLOW);
	if (fd < 0) return 0;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0) return 0;
	buf[n] = 0;
	char *end;
	long pid = strtol(buf, &end, 10);
	return pid > 1 && (!*end || *end == '\n') ? pid : 0;
}
static void remote_wake_watch(void)
{
	long watch = remote_read_pid("/run/remote-ssh-watch.pid");
	if (!watch) return;
	int fd = open("/run/remote-ssh-watch.wake", O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW, 0644);
	if (fd >= 0) close(fd);
	long nap = remote_read_pid("/run/remote-ssh-watch.nap");
	if (!nap) return;
	char path[48], buf[128];
	snprintf(path, sizeof path, "/proc/%ld/stat", nap);
	fd = open(path, O_RDONLY|O_CLOEXEC);
	if (fd < 0) return;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0) return;
	buf[n] = 0;
	long parent;
	char state;
	if (strncmp(buf + strcspn(buf, " "), " (sleep) ", 9) ||
	    sscanf(buf + strcspn(buf, " ") + 9, "%c %ld", &state, &parent) != 2 || parent != watch) return;
	kill((pid_t)nap, SIGTERM);
}
static void remote_policy(int mode)
{
	int fd = open(REMOTE_POLICY ".new", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0644);
	if (fd < 0) return;
	char data[] = {'0'+(mode & 7),'\n'};
	int ok = write(fd,data,2) == 2;
	if (close(fd)) ok = 0;
	if (!ok || rename(REMOTE_POLICY ".new",REMOTE_POLICY)) unlink(REMOTE_POLICY ".new");
	remote_wake_watch();
}
static void remote_init(void)
{
	if (sess_uid != 501 || strcmp(sess_name,"mac") || access("/etc/remote/authorized_keys",R_OK) ||
	    !access("/run/cmdline-untrusted",F_OK)) {
		remote_policy(0);
		return;
	}
	remote_available = 1;
	FILE *f = fopen(REMOTE_MODE,"re");
	int mode = f ? fgetc(f)-'0' : 0;
	if (f) fclose(f);
	if (mode != 1 && mode != 3 && mode != 7) mode = 0;
	remote_policy(mode);
	if (mode) remote_apply(mode);
}
static void remote_open(void)
{
	if (remote_win) wm_select(remote_win);
	else {
		uint8_t *buf = calloc(RW,RH);
		if (!buf) return;
		remote_ui = (UiState){0};
		remote_win = wm_create(RW,RH,(screen.w-RW)/2,70,"Remote Access",0,buf,RW,NULL,WK_REMOTE);
		if (!remote_win) { free(buf); return; }
	}
	remote_draw();
}
static void remote_event(const struct desk_event *e)
{
	if (e->kind == DESK_EV_CLOSE) { remote_win = NULL; return; }
	/* Synthetic input must never authorize its own remote session. */
	if (remote_injecting && e->kind != DESK_EV_DEACTIVATE) return;
	int hit = ui_event(&remote_ui, remote_checks, 3, rect_make(0,0,RW,RH), e);
	if (hit <= 0) {
		if (hit) remote_draw();
		return;
	}
	if (!remote_available || !session_admin()) return;
	int bit = 1 << (hit-1);
	if (bit != 1 && !(remote_mode & (bit>>1))) return;
	int mode = remote_mode & bit ? bit-1 : remote_mode|bit;
	remote_policy(mode);
	remote_apply(mode);
	int fd = open(REMOTE_MODE ".new", O_WRONLY|O_CREAT|O_TRUNC|O_CLOEXEC|O_NOFOLLOW,0600);
	char data[] = {'0'+remote_mode,'\n'};
	int ok = fd >= 0 && write(fd,data,2) == 2;
	if (fd >= 0 && close(fd)) ok = 0;
	if (!ok || rename(REMOTE_MODE ".new",REMOTE_MODE)) {
		remote_error = "Change applies until restart only.";
		remote_draw();
	}
}
