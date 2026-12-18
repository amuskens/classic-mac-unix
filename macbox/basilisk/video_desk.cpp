/*
 *  video_desk.cpp - macbox in a window of the native desktop (desktop/,
 *  docs/desktop.md). Selected by MACBOX_DESKTOP=<socket path> in the
 *  environment; video_fbdev.cpp hands VideoInit/VideoExit over to this file.
 *
 *  The Mac's frame buffer is a shared-memory buffer that the desktop server
 *  creates (a sealed memfd, passed over the socket). QuickDraw draws into it
 *  directly, exactly as it draws into /dev/fb0 in full-screen mode; the server
 *  polls it for changes (DESK_WF_POLL), so macbox does no extra work per
 *  frame. Palette changes go to the server, which translates the Mac's
 *  colours to the desktop palette. Input comes back over the socket: evdev
 *  key codes (mapped to ADB here, as in video_fbdev.cpp) and an absolute
 *  pointer position inside the window (Basilisk's absolute mouse mode).
 *
 *  Part of macbox. Uses Basilisk II's video/ADB core (GPL v2).
 */

#include "sysdeps.h"

#include <signal.h>
#include <poll.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <linux/input.h>
#include <vector>
using std::vector;

#include "cpu_emulation.h"
#include "main.h"
#include "adb.h"
#include "prefs.h"
#include "video.h"
#include "video_defs.h"
#include "macos_util.h"
#include <time.h>

#include "keymap_adb.h"
#include "snapshot.h"
#include "../../desktop/src/deskproto.h"

// main_macbox.cpp's tick-thread watchdog, where it exists (weak: this file
// also builds against trees without it)
extern void macbox_tick_watchdog(void) __attribute__((weak));

// The session clipboard (rtb_macbox.cpp, docs/desktop.md "Clipboard")
extern void RtbDeskClipStart(void);
extern bool RtbDeskClipTake(vector<uint8> &msg);
extern void RtbDeskClipGive(const uint8 *msg, size_t n);
extern void RtbDeskClipLeave(void);
static bool desk_clip;

static int desk_fd = -1;
bool desk_window_mode;			// a desktop window is up (main_macbox.cpp)
static uint8 *desk_buf;
static size_t desk_size;
static uint32 desk_w, desk_h, desk_stride;
static uint32 desk_win;
static pthread_t desk_thread;
static volatile bool desk_cancel;
static bool desk_thread_active;
static uint8 desk_adb[KEY_MAX + 1];

// MACBOX_DESKTOP_CLOSE=shutdown: the window has a close box, and a click
// asks Mac OS to shut down (its own Shut Down, so applications can save)
static bool desk_close_shutdown;
static volatile bool desk_close_pending;	// set by the input thread
static double desk_close_last;			// last click (input thread)
static int desk_close_stage;			// 0 idle, 1 Finder event sent, 2 quit sent

// asm_support.S: macbox_close_stub sends the Apple event described here
extern "C" void macbox_close_stub(void);
extern "C" {
struct macbox_close_req {
	uint32 ret;		// +0 the PC the EMUL_OP returned to
	uint32 cls, id;		// +4, +8 event class and id
	uint32 ttype, tlen;	// +12, +16 target descriptor type and length
	uint8 tdata[8];		// +20 target data
	int16 err;		// +28 result of the last run
	uint16 front;		// +30 target the front process
	uint32 runs;		// +32
} __attribute__((packed)) macbox_close_ae;
}
static uint32 desk_close_runs_seen;

static int desk_recv(void *buf, int len, int *fd)
{
	struct iovec iov = { buf, (size_t)len };
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr mh;
	memset(&mh, 0, sizeof mh);
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof cbuf;
	ssize_t n = recvmsg(desk_fd, &mh, MSG_CMSG_CLOEXEC);
	if (fd) {
		*fd = -1;
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm))
			if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
				memcpy(fd, CMSG_DATA(cm), sizeof(int));
	}
	return (int)n;
}

// Wait for a reply of one type (events before it are dropped: there are
// none before the window exists)
static int desk_wait(uint16 type, void *buf, int len, int *fd)
{
	char m[DESK_MAX_MSG];
	for (;;) {
		int pfd = -1;
		int n = desk_recv(m, sizeof m, &pfd);
		if (n <= 0)
			return -1;
		struct desk_hdr *h = (struct desk_hdr *)m;
		if (h->type == type || h->type == DESK_ERROR) {
			memcpy(buf, m, n < len ? n : len);
			if (fd) *fd = pfd; else if (pfd >= 0) close(pfd);
			return h->type == type ? n : -1;
		}
		if (pfd >= 0)
			close(pfd);
	}
}


/*
 *  Monitor: the palette goes to the desktop
 */

class desk_monitor_desc : public monitor_desc {
public:
	desk_monitor_desc(const vector<video_mode> &modes, video_depth depth, uint32 id)
		: monitor_desc(modes, depth, id) {}
	virtual void switch_to_current_mode(void) {}
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num) {}
};

void desk_monitor_desc::set_palette(uint8 *pal, int num)
{
	if (desk_fd < 0 || num <= 0)
		return;
	if (num > 256) num = 256;
	struct desk_palette m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_PALETTE;
	m.h.len = sizeof m - sizeof m.rgb + 3 * num;
	m.h.win = desk_win;
	m.first = 0;
	m.count = num;
	memcpy(m.rgb, pal, 3 * num);
	send(desk_fd, &m, m.h.len, MSG_DONTWAIT | MSG_NOSIGNAL);
}


/*
 *  Input from the desktop
 */

static void *desk_input_func(void *arg)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
	extern void CrashPoll(void);			// crash_macbox.cpp
	extern bool CrashKey(int code, int value);
	// events, and the clipboard (up to 64 KB)
	static uint8 msg[DESK_CLIP_MSG_MAX + 4] __attribute__((aligned(4)));
	vector<uint8> clip;
	while (!desk_cancel) {
		if (macbox_tick_watchdog)
			macbox_tick_watchdog();
		CrashPoll();	// restart keys, hang watchdog (docs/crash-handling.md)
		// what Mac applications copied goes to the desktop (which takes it
		// only while this window is in front)
		if (desk_clip && RtbDeskClipTake(clip) &&
		    send(desk_fd, &clip[0], clip.size(), MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
			printf("macbox: clipboard: could not send it to the desktop: %s\n", strerror(errno));
		struct pollfd pf = { desk_fd, POLLIN, 0 };
		if (poll(&pf, 1, 100) <= 0)
			continue;
		int n = desk_recv(msg, sizeof msg, NULL);
		if (n <= 0) {
			printf("macbox: the desktop went away; the Mac keeps running without a screen\n");
			// keep the tick thread's watchdog fed (the Ticks stall
			// protection) until macbox is stopped
			while (!desk_cancel) {
				if (macbox_tick_watchdog)
					macbox_tick_watchdog();
				usleep(100000);
			}
			break;
		}
		if (n >= (int)sizeof(struct desk_clip) && ((struct desk_hdr *)msg)->type == DESK_CLIP) {
			if (desk_clip)
				RtbDeskClipGive(msg, n);
			continue;
		}
		struct desk_event ev;
		if (n < (int)sizeof ev || ((struct desk_hdr *)msg)->type != DESK_EVENT)
			continue;
		memcpy(&ev, msg, sizeof ev);
		switch (ev.kind) {
		case DESK_EV_MOUSE_MOVE:
			ADBMouseMoved(ev.x, ev.y);
			break;
		case DESK_EV_MOUSE_DOWN:
			ADBMouseMoved(ev.x, ev.y);
			CrashKey(ev.code == 1 ? BTN_RIGHT : ev.code == 2 ? BTN_MIDDLE : BTN_LEFT, 1);
			ADBMouseDown(ev.code < 3 ? ev.code : 0);
			break;
		case DESK_EV_MOUSE_UP:
			ADBMouseMoved(ev.x, ev.y);
			ADBMouseUp(ev.code < 3 ? ev.code : 0);
			break;
		case DESK_EV_CLOSE: {
			if (!desk_close_shutdown)
				break;		// (no close box: nothing sends this but a confused desk)
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			double now = ts.tv_sec + ts.tv_nsec / 1e9;
			if (desk_close_pending || now - desk_close_last < 2)
				break;		// one request per click, at most every 2 s
			desk_close_last = now;
			printf("macbox: close box: asking Mac OS to shut down\n");
			desk_close_pending = true;
			break;
		}
		case DESK_EV_KEY:
			if (CrashKey(ev.code, ev.value))
				break;		// macbox's own keys
			if (ev.code <= KEY_MAX && desk_adb[ev.code] != 0xff) {
				if (ev.value == 1) ADBKeyDown(desk_adb[ev.code]);
				else if (ev.value == 0) ADBKeyUp(desk_adb[ev.code]);
			}
			break;
		case DESK_EV_DEACTIVATE:
			// the user left this Mac: what its front application copied
			// goes to the desktop (rtb_macbox.cpp)
			if (desk_clip)
				RtbDeskClipLeave();
			break;
		}
	}
	return NULL;
}


/*
 *  Init/exit
 */

static bool parse_size(const char *s, int *w, int *h)
{
	if (!s) return false;
	if (!strncmp(s, "win/", 4)) return sscanf(s + 4, "%d/%d", w, h) == 2;
	return sscanf(s, "%dx%d", w, h) == 2;
}

bool DeskVideoInit(bool classic)
{
	memset(desk_adb, 0xff, sizeof desk_adb);
	for (size_t i = 0; i < sizeof evdev_to_adb / sizeof evdev_to_adb[0]; i++)
		desk_adb[evdev_to_adb[i].linux_code] = evdev_to_adb[i].adb;

	const char *path = getenv("MACBOX_DESKTOP");
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
	// the desktop may still be starting: try for 20 s
	for (int i = 0; ; i++) {
		desk_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		if (desk_fd >= 0 && connect(desk_fd, (struct sockaddr *)&sa, sizeof sa) == 0)
			break;
		if (desk_fd >= 0) close(desk_fd);
		desk_fd = -1;
		if (i == 100) {
			fprintf(stderr, "macbox: cannot connect to the desktop at %s: %s\n", path, strerror(errno));
			return false;
		}
		usleep(200000);
	}

	struct desk_hello hello;
	memset(&hello, 0, sizeof hello);
	hello.h.type = DESK_HELLO;
	hello.h.len = sizeof hello;
	hello.version = DESK_PROTO_VERSION;
	// The window title: MACBOX_DESKTOP_TITLE (macbox-run: the instance
	// name), else "Mac OS". The client name (About This Computer) is the same.
	char title[DESK_TITLE_LEN] = "Mac OS";
	const char *t = getenv("MACBOX_DESKTOP_TITLE");
	if (t && *t) {
		int k = 0;
		for (; *t && k < DESK_TITLE_LEN - 1; t++)
			if ((unsigned char)*t >= 0x20 && *t != 0x7f)
				title[k++] = *t;
		title[k] = 0;
		if (!k) strcpy(title, "Mac OS");
	}
	const char *cm = getenv("MACBOX_DESKTOP_CLOSE");
	desk_close_shutdown = cm && !strcmp(cm, "shutdown");
	if (cm && *cm && !desk_close_shutdown)
		fprintf(stderr, "macbox: MACBOX_DESKTOP_CLOSE=%s: unknown (only \"shutdown\"); no close box\n", cm);
	snprintf(hello.name, sizeof hello.name, "%s", title);
	struct desk_welcome wel;
	if (send(desk_fd, &hello, sizeof hello, MSG_NOSIGNAL) < 0 ||
	    desk_wait(DESK_WELCOME, &wel, sizeof wel, NULL) < 0) {
		fprintf(stderr, "macbox: no answer from the desktop\n");
		return false;
	}

	// Mac screen size: MACBOX_DESKTOP_SIZE=WxH, else the "screen win/W/H"
	// pref, else 512x384 (the LC II's own screen); at most what fits
	int w = 512, h = 384;
	if (!parse_size(getenv("MACBOX_DESKTOP_SIZE"), &w, &h))
		parse_size(PrefsFindString("screen"), &w, &h);
	int maxw = wel.screen_w - 4, maxh = wel.screen_h - wel.menubar_h - 24;
	if (w > maxw) w = maxw;
	if (h > maxh) h = maxh;
	w &= ~7;		// QuickDraw likes rowBytes a multiple of 4; keep it simple
	if (w < 320) w = 320;
	if (h < 200) h = 200;

	// A clone of a snapshot taken in a desktop window (docs/snapshots.md):
	// the window must be the snapshot's size, and its buffer goes where the
	// origin's was (Mac OS holds pointers to it). snapshot_early_init has
	// reserved that address range.
	uint32 fix_addr = 0, fix_len = 0, fix_x = 0, fix_y = 0, fix_bpp = 0, fix_bpr = 0;
	bool fixed = snapshot_fb_fixed(fix_addr, fix_len, fix_x, fix_y, fix_bpp, fix_bpr);
	if (fixed) {
		if (fix_bpp != 8 || (fix_addr & 4095)) {
			fprintf(stderr, "macbox: restore: the snapshot's screen (%u bpp at 0x%08x) is not a desktop window's\n", fix_bpp, fix_addr);
			return false;
		}
		if ((int)fix_x > maxw || (int)fix_y > maxh) {
			fprintf(stderr, "macbox: restore: the snapshot's %ux%u screen does not fit this desktop (at most %dx%d)\n",
			        fix_x, fix_y, maxw, maxh);
			return false;
		}
		w = fix_x;
		h = fix_y;
	}

	struct desk_new_window nw;
	memset(&nw, 0, sizeof nw);
	nw.h.type = DESK_NEW_WINDOW;
	nw.h.len = sizeof nw;
	nw.x = -1;
	nw.y = -1;
	nw.w = w;
	nw.h_ = h;
	nw.flags = DESK_WF_POLL | DESK_WF_RAW | (desk_close_shutdown ? 0 : DESK_WF_NOCLOSE);
	strcpy(nw.title, title);
	struct desk_window win;
	int fd = -1;
	if (send(desk_fd, &nw, sizeof nw, MSG_NOSIGNAL) < 0 ||
	    desk_wait(DESK_WINDOW, &win, sizeof win, &fd) < 0 || fd < 0) {
		fprintf(stderr, "macbox: the desktop refused a %dx%d window\n", w, h);
		return false;
	}
	desk_win = win.h.win;
	desk_size = win.size;
	if (fixed && (win.w != fix_x || win.h_ != fix_y || win.stride != fix_bpr ||
	              ((desk_size + 4095) & ~(size_t)4095) != fix_len)) {
		fprintf(stderr, "macbox: restore: the desktop window (%dx%d, %d bytes/row, %u KB) differs from the snapshot's "
		        "screen (%ux%u, %u bytes/row, %u KB)\n", (int)win.w, (int)win.h_, (int)win.stride,
		        (unsigned)(desk_size >> 10), fix_x, fix_y, fix_bpr, fix_len >> 10);
		close(fd);
		return false;
	}
	desk_buf = (uint8 *)mmap(fixed ? (void *)fix_addr : NULL, desk_size, PROT_READ | PROT_WRITE,
	                         MAP_SHARED | (fixed ? MAP_FIXED : 0), fd, 0);
	close(fd);
	if (desk_buf == MAP_FAILED) {
		perror("macbox: mmap desktop window");
		return false;
	}
	desk_w = win.w;
	desk_h = win.h_;
	desk_stride = win.stride;

	video_mode mode;
	mode.x = win.w;
	mode.y = win.h_;
	mode.resolution_id = 0x80;
	mode.depth = VDEPTH_8BIT;
	mode.bytes_per_row = win.stride;
	mode.user_data = 0;
	vector<video_mode> modes;
	modes.push_back(mode);
	printf("macbox: desktop window %d \"%s\", %dx%d, 8 bpp, %d bytes/row, at 0x%08x%s\n",
	       (int)desk_win, title, (int)mode.x, (int)mode.y, (int)mode.bytes_per_row, (unsigned)Host2MacAddr(desk_buf),
	       desk_close_shutdown ? ", close box shuts the Mac down" : "");
	desk_monitor_desc *monitor = new desk_monitor_desc(modes, mode.depth, mode.resolution_id);
	monitor->set_mac_frame_base(Host2MacAddr(desk_buf));
	VideoMonitors.push_back(monitor);

	ADBSetRelMouseMode(false);	// the desktop sends window coordinates
	desk_window_mode = true;

	// Share the desktop's clipboard (MACBOX_DESKTOP_CLIPBOARD=off: not)
	const char *cl = getenv("MACBOX_DESKTOP_CLIPBOARD");
	if (!cl || strcmp(cl, "off")) {
		struct desk_hdr want = { DESK_CLIP_WANT, sizeof want, desk_win };
		desk_clip = send(desk_fd, &want, sizeof want, MSG_NOSIGNAL) == sizeof want;
		if (desk_clip)
			RtbDeskClipStart();
	}
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	desk_thread_active = pthread_create(&desk_thread, &attr, desk_input_func, NULL) == 0;
	pthread_attr_destroy(&attr);
	return true;
}

/*
 *  The close box: at the idle safe point (after the SynchIdleTime EMUL_OP,
 *  main_macbox.cpp) send Mac OS an Apple event, from Mac code
 *  (macbox_close_stub), as an application would:
 *    1. 'FNDR'/'shut' to the Finder (signature 'MACS'): the Finder's own
 *       Shut Down. Each application gets its Quit Application event (and
 *       can ask to save, or cancel); then the Mac powers off and macbox
 *       exits with 80 (MACBOX_EXIT_SHUTDOWN). The window goes away when
 *       macbox closes the socket.
 *    2. the Finder event fails (procNotFound, -600: a Mac that boots
 *       into an application): 'aevt'/'quit' to the front process.
 *  A click while one is pending is ignored; a later click asks again (an
 *  application may have cancelled the Shut Down).
 */

static void close_setup(bool finder)
{
	macbox_close_req &q = macbox_close_ae;
	memset(q.tdata, 0, sizeof q.tdata);
	if (finder) {
		q.cls = FOURCC('F','N','D','R'); q.id = FOURCC('s','h','u','t');
		q.ttype = FOURCC('s','i','g','n'); q.tlen = 4;
		memcpy(q.tdata, "MACS", 4);
		q.front = 0;
	} else {
		q.cls = FOURCC('a','e','v','t'); q.id = FOURCC('q','u','i','t');
		q.ttype = FOURCC('p','s','n',' '); q.tlen = 8;
		q.front = 1;
	}
}

void DeskIdlePoint(M68kRegisters *r)
{
	if (macbox_close_ae.runs != desk_close_runs_seen) {
		desk_close_runs_seen = macbox_close_ae.runs;
		int err = macbox_close_ae.err;
		if (desk_close_stage == 1 && err) {	// procNotFound (-600) &c.: no Finder
			printf("macbox: close box: no Finder (result %d); sending Quit Application to the front process\n", err);
			desk_close_stage = 2;
			desk_close_pending = true;
		} else {
			printf("macbox: close box: %s event sent (result %d)%s\n",
			       desk_close_stage == 1 ? "Finder Shut Down" : "Quit Application", err,
			       err ? "" : "; waiting for Mac OS to shut down");
			desk_close_stage = 0;
		}
	}
	if (!desk_close_pending || !HasMacStarted())
		return;
	if ((uint32)r >= RAMSize)
		return;			// not on a stack in Mac RAM: the next idle point
	uint16 saved_sr = ReadMacInt16((uint32)r - 2);	// EmulOpTrampoline's saved virtual SR
	if (saved_sr & 0x0700)
		return;			// not at task level: the next idle point
	if (desk_close_stage == 0)
		desk_close_stage = 1;
	close_setup(desk_close_stage == 1);
	uint32 pc_addr = (uint32)r + 66;	// EmulOpTrampoline: d0-d7, a0-a7, sr, pc
	macbox_close_ae.ret = ReadMacInt32(pc_addr);
	WriteMacInt32(pc_addr, (uint32)macbox_close_stub);
	desk_close_pending = false;
}

/*
 *  Opening documents across Macs (opendoc_macbox.cpp, rtb_macbox.cpp): ask
 *  the desktop to open PATH in the app Mac APP. The desktop decides
 *  (desktop/src/route.c: only while this Mac's window is in front and the
 *  user works in it) and answers only with an error, which the input
 *  thread ignores; its log says why.
 */
bool DeskOpenDoc(const char *app, const char *path)
{
	if (desk_fd < 0 || strlen(app) >= DESK_APP_LEN || strlen(path) >= DESK_OPEN_PATH)
		return false;
	struct desk_open m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_OPEN;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	strcpy(m.app, app);
	strcpy(m.path, path);
	return send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof m;
}

void DeskVideoExit(void)
{
	if (desk_thread_active) {
		desk_cancel = true;
		pthread_join(desk_thread, NULL);
		desk_thread_active = false;
	}
	if (desk_fd >= 0)
		close(desk_fd);	// the server removes the window
	desk_fd = -1;
	if (desk_buf && desk_buf != MAP_FAILED)
		munmap(desk_buf, desk_size);
	desk_buf = NULL;
}

/*
 *  macbox snapshot (docs/snapshots.md): the window's buffer is the Mac's
 *  screen, outside Mac RAM, so its geometry, address and pixels go into the
 *  snapshot as for the full screen (SCRN chunk; video_fbdev.cpp). A clone
 *  asks the desktop for a window of the same size and maps it at the same
 *  address (DeskVideoInit). The window's palette comes back through the
 *  VIDE chunk (set_palette).
 */

bool DeskScreen(uint8 **buf, uint32 *w, uint32 *h, uint32 *bpr, uint32 *map_len)
{
	if (!desk_buf || desk_buf == MAP_FAILED)
		return false;
	*buf = desk_buf; *w = desk_w; *h = desk_h; *bpr = desk_stride;
	*map_len = (desk_size + 4095) & ~(size_t)4095;
	return true;
}
