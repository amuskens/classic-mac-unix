/*
 *  video_desk.cpp - macbox in a window of the native desktop (desktop/,
 *  docs/desktop.md). Selected by MACBOX_DESKTOP=<socket path> in the
 *  environment; video_fbdev.cpp hands VideoInit/VideoExit over to this file.
 *
 *  The Mac's frame buffer is a shared-memory buffer that the desktop server
 *  creates (a sealed memfd, passed over the socket). QuickDraw draws into it
 *  directly, exactly as it draws into /dev/fb0 in full-screen mode; the server
 *  polls it for changes (DESK_WF_POLL), optionally using the writer's
 *  MMU used and modified bits. Keep one writable MAP_SHARED mapping of the whole fd
 *  so the server can identify it without a per-frame MacBox request.
 *  Palette changes go to the server, which translates the Mac's
 *  colours to the desktop palette. Input comes back over the socket: evdev
 *  key codes (mapped to ADB here, as in video_fbdev.cpp) and an absolute
 *  pointer position inside the window (Basilisk's absolute mouse mode).
 *
 *  Part of macbox. Uses Basilisk II's video/ADB core (GPL v2).
 */

#include "sysdeps.h"

#include <signal.h>
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <linux/input.h>
#include <vector>
using std::vector;

#include "cpu_emulation.h"
#include "main.h"
#include "../rtb_charset.h"
#include "adb.h"
#include "prefs.h"
#include "video.h"
#include "video_defs.h"
#include "macos_util.h"
#include <time.h>

#include "keymap_adb.h"
#include "snapshot.h"
#include "video_shadow.h"
#include "background.h"
#include "wait_pace.h"
#include "direct_swap.h"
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

// False when the block was not queued (no desktop, or its socket full).
bool DeskPlayback(const desk_pcm &block)
{
	return desk_fd >= 0 &&
		send(desk_fd, &block, sizeof block, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)sizeof block;
}
extern void DeskCapture(const desk_pcm &block);
// sf_macbox.cpp: native Standard File answers from the desktop
extern void SfDeskAnswer(const struct desk_file_answer *a);
extern void SfDeskHit(const struct desk_file_hit *h);
extern void SfDeskGone(void);
bool desk_window_mode;			// a desktop window is up (main_macbox.cpp)
static uint8 *desk_buf;
static size_t desk_size;
static uint32 desk_depth;
bool desk_color_pending;			// DeskStartColor has not looked yet (main_macbox.cpp)
static bool desk_wants_color;		// a colour desktop: start in Colors, not Grays
bool fbdev_wants_gray;			// full screen on a grey panel: Grays (video_fbdev.cpp)
static bool desk_wants_native;		// start at the window's own depth
static int desk_native_again;		// times a snapshot asked for it after the first look
static uint32 desk_w, desk_h, desk_stride;
static uint32 desk_win;
static pthread_t desk_thread;
static volatile bool desk_cancel;
// Wakes the input thread's poll before its interval ends: at exit
// (DeskVideoExit), and when the Mac stops computing (DeskIdleAgain), so
// that a long scan interval while it computes delays neither.
static int desk_wake_pipe[2] = { -1, -1 };
static void desk_input_wake(void)
{
	if (desk_wake_pipe[1] >= 0) {
		char c = 1;
		ssize_t r = write(desk_wake_pipe[1], &c, 1);	// full: a wake is already pending
		(void)r;
	}
}
static bool desk_thread_active;
static int desk_background;  // written by the input thread, read at SynchIdleTime
static int desk_input_held;

// The background wait pace (wait_pace.h, BackgroundPace): a Mac behind
// the desktop that is computing or timing does not sleep at its idle
// point, and the background pause does not start at the end of that
// visit (DeskCanNap). Off: MACBOX_BG_PACE=0 or /etc/macbox/no-bg-pace,
// and with the foreground's MACBOX_WAIT_PACE=0 or /etc/macbox/no-wait-pace.
// Read at the first idle visit (access() only: Landlock hides the folder
// from open()). Only the Mac thread uses these.
static int bg_pace_state = -1;		// -1 not read yet, 0 off, 1 on
static BackgroundPace bg_pace;
static int64 bg_pace_logged_ns;
static uint32 bg_pace_logged[3];

static int64 bg_mono_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static bool bg_pace_on(void)
{
	if (bg_pace_state < 0) {
		const char *bg = getenv("MACBOX_BG_PACE"), *wp = getenv("MACBOX_WAIT_PACE");
		bg_pace_state = (!bg || strcmp(bg, "0")) && (!wp || strcmp(wp, "0")) &&
			access("/etc/macbox/no-bg-pace", F_OK) != 0 &&
			access("/etc/macbox/no-wait-pace", F_OK) != 0;
		printf("macbox: background wait pace %s\n", bg_pace_state ? "on" : "off");
	}
	return bg_pace_state > 0;
}

// At most every 10 s, and only when a count changed (the SIGUSR2 sample
// lives in main_macbox.cpp).
static void bg_pace_report(int64 now)
{
	const uint32 c[3] = {bg_pace.skip_busy, bg_pace.skip_timing, bg_pace.naps_held};
	if (now - bg_pace_logged_ns < 10000000000LL || !memcmp(c, bg_pace_logged, sizeof c))
		return;
	memcpy(bg_pace_logged, c, sizeof c);
	bg_pace_logged_ns = now;
	printf("macbox: background pace: skipped busy %u timing %u, naps held %u\n",
	       (unsigned)c[0], (unsigned)c[1], (unsigned)c[2]);
}

// A background process can repeatedly request a subset of Mac events,
// leaving the same event at the head of the queue. Let it sleep after
// several unchanged idle visits. Never dequeue an event on its behalf.
// Return true only if Basilisk should still do its own fixed delay.
bool DeskIdleWait(uint32 head, M68kRegisters *r)
{
	extern bool MacboxForegroundWait(M68kRegisters *);
	extern bool MacboxSoundWait(M68kRegisters *);
	extern bool SoundActive(void);
	static uint32 last_head;
	static unsigned repeats;
	const bool background = __atomic_load_n(&desk_background, __ATOMIC_RELAXED);
	const bool pace = background && snapshot_emulop_depth == 1 && bg_pace_on();
	if (bg_pace_state > 0) bg_pace.begin();	// a nap is held only for the visit that skipped
	if (!head || !background || head != last_head) {
		last_head = head;
		repeats = 0;
		if (head) return false;
		// A playing sound needs every 60 Hz interrupt, in front or behind:
		// wait for the next tick instead of Basilisk's fixed 10 ms sleep.
		if (SoundActive() && MacboxSoundWait(r)) return false;
		if (!background) return !MacboxForegroundWait(r);
		if (!pace) return true;
		// Behind the desktop: as in front, no sleep while the Mac
		// computes or times a loop. A sleep is Basilisk's own
		// (idle_wait), taken here so that the pace sees when it ends.
		extern uint32 microseconds_calls;	// emul_op.cpp
		extern void idle_wait(void);		// timer_unix.cpp
		int64 now = bg_mono_ns();
		bool skip = bg_pace.visit(now, microseconds_calls, MAC_TICK_PERIOD_NS);
		if (!skip) {
			idle_wait();
			bg_pace.woke(bg_mono_ns());
		}
		bg_pace_report(now);
		return false;
	}
	if (++repeats < 4) return false;
	repeats = 0;
	return true;
}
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


static bool DeskDirectDrop(void);
static void DeskDirectChanged(bool was_direct);

/*
 *  Monitor: the palette goes to the desktop
 */

class desk_monitor_desc : public monitor_desc {
public:
	desk_monitor_desc(const vector<video_mode> &modes, video_depth depth, uint32 id)
		: monitor_desc(modes, depth, id) {}
	// A depth below the window's own draws into a shadow screen
	// (video_shadow.cpp); the window's depth draws into the window
	virtual void switch_to_current_mode(void)
	{
		// The server's frame buffer is for the old format: put the
		// window (or shadow screen) back first, then say so
		bool was_direct = DeskDirectDrop();
		uint32 base = ShadowSwitch(get_current_mode());
		if (base) set_mac_frame_base(base);
		DeskDirectChanged(was_direct);
	}
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num) {}
};

void desk_monitor_desc::set_palette(uint8 *pal, int num)
{
	// A shadow depth in a 16- or 32-bit window converts its colours itself.
	// In an 8-bit window its 2, 4 or 16 colours are the first entries of
	// the window's palette, which the desktop translates as always.
	if (ShadowPalette(pal, num))
		return;
	if (desk_depth != 8 || desk_fd < 0 || num <= 0)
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
 *  Direct drawing (docs/desktop.md "Direct drawing"): while the server
 *  shows this Mac full screen and the Mac's current screen has the frame
 *  buffer's exact format, the server lends us the frame buffer and
 *  QuickDraw draws straight to the display. The input thread records the
 *  server's requests; the Mac thread applies them in VideoInterrupt,
 *  between two instructions of Mac code, so that nothing it draws is lost.
 */

static int desk_memfd = -1;			// the window buffer's memfd (kept open)
static int input_fds[2] = { -1, -1 };		// descriptors of the last message received
static pthread_mutex_t direct_lock = PTHREAD_MUTEX_INITIALIZER;
static direct_request direct_req = { DIRECT_NONE, -1, -1 };	// under direct_lock
static volatile int direct_pending;		// direct_req.want != DIRECT_NONE
// The Mac thread's state
static bool direct_on;
static uint8 *direct_base;			// the page of the Mac's screen, now the frame buffer's
static size_t direct_len, direct_skip, direct_copy;	// (the screen starts direct_skip into it)
static bool direct_shadow;			// direct_base is the shadow screen (else desk_buf)
static int direct_fb = -1, direct_ack = -1;
static uint8 *direct_tmp;
static size_t direct_tmp_len;
static uint32 direct_count;

static void desk_drop_fds(void);

// recv() for the input thread, keeping up to two descriptors (DESK_DIRECT)
static int desk_recv_input(void *buf, int len)
{
	desk_drop_fds();
	struct iovec iov = { buf, (size_t)len };
	char cbuf[CMSG_SPACE(2 * sizeof(int))];
	struct msghdr mh;
	memset(&mh, 0, sizeof mh);
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof cbuf;
	ssize_t n = recvmsg(desk_fd, &mh, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
	if (n < 0) return (int)n;
	int k = 0;
	for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm)) {
		if (cm->cmsg_level != SOL_SOCKET || cm->cmsg_type != SCM_RIGHTS)
			continue;
		int nf = (cm->cmsg_len - CMSG_LEN(0)) / sizeof(int);
		for (int i = 0; i < nf; i++) {
			int fd;
			memcpy(&fd, CMSG_DATA(cm) + i * sizeof(int), sizeof fd);
			if (k < 2) input_fds[k++] = fd; else close(fd);
		}
	}
	return (int)n;
}

static void desk_drop_fds(void)
{
	for (int i = 0; i < 2; i++) {
		if (input_fds[i] >= 0) close(input_fds[i]);
		input_fds[i] = -1;
	}
}

static void direct_state(uint16 on, uint16 reason, uint32 serial)
{
	struct desk_direct m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_DIRECT_STATE;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	m.on = on;
	m.reason = reason;
	m.serial = serial;
	send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL);
}

// Input thread: a DESK_DIRECT message (descriptors in input_fds)
static void DeskDirectPost(const desk_direct *m)
{
	extern void MacboxWakeOnInput(void);
	direct_request in;
	memset(&in, 0, sizeof in);
	in.want = m->on ? DIRECT_WANT_ON : DIRECT_WANT_OFF;
	in.fb_fd = input_fds[0];
	in.ack_fd = input_fds[1];
	in.bpp = m->bpp; in.stride = m->stride; in.w = m->w; in.h = m->h_;
	in.offset = m->offset; in.serial = m->serial;
	if (in.want == DIRECT_WANT_ON && (in.fb_fd < 0 || in.ack_fd < 0)) {
		// Say so: the server counts an offer as taken until it hears
		// otherwise, and would stop copying the window meanwhile
		desk_drop_fds();
		direct_state(0, DESK_DIRECT_FAILED, in.serial);
		return;
	}
	input_fds[0] = input_fds[1] = -1;	// (now the request's)
	int drop_fb, drop_ack;
	pthread_mutex_lock(&direct_lock);
	direct_post(&direct_req, &in, &drop_fb, &drop_ack);
	__atomic_store_n(&direct_pending, 1, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&direct_lock);
	if (drop_fb >= 0) close(drop_fb);
	if (drop_ack >= 0) close(drop_ack);	// the server sees the pipe close
	// An idle Mac thread applies it at its next tick
	MacboxWakeOnInput();
}

// The Mac's current screen: address, format
static bool direct_screen(uint8 **base, uint32 *bits, uint32 *bpr, uint32 *w, uint32 *h, bool *shadow)
{
	if (VideoMonitors.empty() || !desk_buf)
		return false;
	const video_mode &m = VideoMonitors[0]->get_current_mode();
	if (m.depth > VDEPTH_8BIT)
		return false;
	*base = Mac2HostAddr(VideoMonitors[0]->get_mac_frame_base());
	*bits = 1 << m.depth;
	*bpr = m.bytes_per_row;
	*w = m.x;
	*h = m.y;
	*shadow = ShadowDepth() != 0;
	return true;
}

// Mac thread: give the window (or shadow screen) its own pages back
static void direct_off(void)
{
	if (!direct_on)
		return;
	// The window: map the whole buffer again, so that it is one mapping
	// of the memfd as before (the desktop's page tracking needs that)
	const size_t whole = (desk_size + 4095) & ~(size_t)4095;
	int r = direct_shadow ? direct_remap(direct_base, direct_len, direct_skip, direct_copy, -1, 0, direct_tmp)
	                      : direct_remap(direct_base, whole, 0, direct_copy, desk_memfd, 0, direct_tmp);
	if (r < 0) {
		// The frame buffer may be gone from under the Mac: put memory
		// there whatever it takes, with the picture saved in direct_tmp
		void *p = direct_shadow
			? mmap(direct_base, direct_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
			: mmap(direct_base, whole, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, desk_memfd, 0);
		if (p == (void *)direct_base) memcpy(direct_base + direct_skip, direct_tmp, direct_copy);
		printf("macbox: direct drawing: could not put the screen back (%s)\n", strerror(errno));
	}
	if (direct_shadow) ShadowHold(false);	// repaint the window from the shadow screen
	direct_on = false;
	close(direct_fb);
	close(direct_ack);	// the server may draw again
	direct_fb = direct_ack = -1;
}

// Mac thread: take the frame buffer if this screen has its format
static void direct_on_apply(direct_request &q)
{
	uint8 *base;
	uint32 bits, bpr, w, h;
	bool shadow;
	if (!direct_screen(&base, &bits, &bpr, &w, &h, &shadow) ||
	    !direct_format_ok(&q, bits, bpr, w, h, base) ||
	    (!shadow && (base != desk_buf || desk_memfd < 0))) {
		close(q.fb_fd);
		close(q.ack_fd);
		direct_state(0, DESK_DIRECT_FORMAT, q.serial);
		return;
	}
	// (a 1-bit screen may start inside its page, as the frame buffer does)
	size_t skip = q.offset, copy = (size_t)bpr * h, len = (skip + copy + 4095) & ~(size_t)4095;
	uint8 *page = base - skip;
	if (direct_tmp_len < copy) {
		free(direct_tmp);
		direct_tmp = (uint8 *)malloc(copy);
		direct_tmp_len = direct_tmp ? copy : 0;
	}
	if (!direct_tmp) {
		close(q.fb_fd);
		close(q.ack_fd);
		direct_state(0, DESK_DIRECT_FAILED, q.serial);
		return;
	}
	if (shadow) ShadowHold(true);	// the shadow screen is now the display
	if (direct_remap(page, len, skip, copy, q.fb_fd, 0, direct_tmp) < 0) {
		int e = errno;
		void *p = shadow
			? mmap(page, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0)
			: mmap(page, (desk_size + 4095) & ~(size_t)4095, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, desk_memfd, 0);
		if (p == (void *)page) memcpy(base, direct_tmp, copy);
		if (shadow) ShadowHold(false);
		close(q.fb_fd);
		close(q.ack_fd);
		printf("macbox: direct drawing: cannot map the frame buffer (%s)\n", strerror(e));
		direct_state(0, DESK_DIRECT_FAILED, q.serial);
		return;
	}
	direct_on = true;
	direct_base = page;
	direct_len = len;
	direct_skip = skip;
	direct_copy = copy;
	direct_shadow = shadow;
	direct_fb = q.fb_fd;
	direct_ack = q.ack_fd;
	if (direct_count++ < 3 || !(direct_count & 255))
		printf("macbox: direct drawing on (%u bpp, %u bytes/row, %ux%u%s, %u times)\n",
		       bits, bpr, w, h, shadow ? ", shadow screen" : "", direct_count);
	direct_state(1, DESK_DIRECT_OK, q.serial);
}

// Mac thread, at every 60 Hz interrupt (VideoInterrupt)
void DeskDirectPoll(void)
{
	// The first interrupt after a background pause comes as it ends
	// (the pause's epilogue delivers the pending VBL): the wait pace
	// takes that as the moment the Mac resumed.
	if (bg_pace.napped) bg_pace.nap_over(bg_mono_ns());
	if (!__atomic_load_n(&direct_pending, __ATOMIC_ACQUIRE))
		return;
	direct_request q;
	pthread_mutex_lock(&direct_lock);
	direct_take(&direct_req, &q);
	__atomic_store_n(&direct_pending, 0, __ATOMIC_RELEASE);
	pthread_mutex_unlock(&direct_lock);
	if (q.want == DIRECT_WANT_OFF) {
		direct_off();
	} else if (q.want == DIRECT_WANT_ON) {
		if (direct_on) {		// (a new offer: the old pipe ends)
			close(q.fb_fd);
			close(q.ack_fd);
			return;
		}
		direct_on_apply(q);
	}
}

// Mac thread: stop drawing directly before the screen changes (a depth
// switch, a snapshot). Returns whether it was on.
static bool DeskDirectDrop(void)
{
	DeskDirectPoll();		// (an OFF waiting: same thing)
	bool was = direct_on;
	direct_off();
	return was;
}

// After a depth switch: the server may offer the frame buffer again
static void DeskDirectChanged(bool was_direct)
{
	(void)was_direct;
	if (desk_fd >= 0)
		direct_state(0, DESK_DIRECT_CHANGED, 0);
}

/*
 *  Input from the desktop
 */

extern const char *appmac_name(void);
extern bool appmac_in_front(void);
static bool integrated;
static uint8 target[256];
static bool installer, installed;
// On a minimal System 7.5.3 install, Easy Install can hand control to
// Finder for nearly a second while registering the application.
static const uint32 installer_gap_ticks = 60;
static bool target_front()
{
	if (!target[0]) return appmac_in_front();
	return ReadMacInt8(0x910) == target[0] && !memcmp(Mac2HostAddr(0x911), target + 1, target[0]);
}

// Documents must wait for the exact target. Neither a startup helper nor
// the Finder that launched it is an acceptable recipient.
bool DeskDocumentTargetFront(void)
{
	return target_front();
}

// Only private app and installed launches have an executable path. The
// event stub checks the current process's FSSpec against this Mac path.
const char *DeskDocumentTarget(uint8 *path)
{
	const char *app = getenv("MACBOX_DESKTOP_TARGET_PATH");
	if (!target[0] || !app || !*app || strlen(app) > 3 * 255)
		return NULL;
	uint8 buf[3 * 255];
	size_t n = rtb_utf8_to_mac((const uint8 *)app, strlen(app), buf);
	if (n > 255 || n <= target[0] || buf[n - target[0] - 1] != ':' ||
	    memcmp(buf + n - target[0], target + 1, target[0]))
		return NULL;
	path[0] = n;
	memcpy(path + 1, buf, n);
	return getenv("MACBOX_DESKTOP_TARGET");
}
// An installed application can register a Startup Items helper that owns
// the first dialog before the Finder launch event runs (Netscape Setup).
// Accept only a matching product prefix and a centered startup window.
// Keep the exact target check for idle, shutdown and subsequent events.
static bool setup_front()
{
	if (!target[0] || installer) return false;
	const unsigned len = ReadMacInt8(0x910);
	if (len <= 6 || len > 31 || target[0] <= len - 6) return false;
	const uint8 *name = Mac2HostAddr(0x911);
	return !memcmp(name + len - 6, " Setup", 6) && target[1 + len - 6] == ' ' &&
	       !memcmp(name, target + 1, len - 6);
}
static int app_ready;  // an application idle, a startup dialog or crash recovery
// The desktop shows an app Mac's window at its first active layout. Until
// then the Mac is still launching and never pauses in the background
// (DeskCanNap): the launch must not be slower than with no pause at all.
static int window_shown, shapes_on;

// Read only bounded, individual values. QuickDraw may dispose a handle or
// move a window while the input thread is sampling the Mac's RAM.
static bool ram_span(uint32 a, uint32 n)
{
	return a >= 0x100 && !(a & 1) && n <= RAMSize && a <= RAMSize - n;
}

static uint32 handle_data(uint32 h, uint32 bytes)
{
	if (!ram_span(h, 4)) return 0;
	uint32 p = ReadMacInt32(h);
	return ram_span(p, bytes) ? p : 0;
}

static void add_rect(desk_shape &m, uint32 a, int margin)
{
	if (m.count >= DESK_RECTS || !ram_span(a, 8)) return;
	int x = (int16)ReadMacInt16(a + 2) - margin, y = (int16)ReadMacInt16(a) - margin;
	int r = (int16)ReadMacInt16(a + 6) + margin, b = (int16)ReadMacInt16(a + 4) + margin;
	if (r <= x || b <= y || x < -4096 || y < -4096 || r > 4096 || b > 4096) return;
	desk_rect &d = m.rects[m.count++];
	d.left = x; d.top = y; d.right = r; d.bottom = b;
}

/*
 *  Window moves and closes (docs/desktop.md; wm_sync_macbox.cpp): the
 *  input thread samples the shape about every tick; inside a Window
 *  Manager call that moves, sizes, shows, hides, reorders or closes
 *  windows it does not, and the Mac thread sends the shape as the call
 *  returns. The sync page tells the desktop both: busy while inside, and
 *  the serial of the last shape sent, written before it goes out.
 */
static pthread_mutex_t shape_lock = PTHREAD_MUTEX_INITIALIZER;
static desk_wm_sync *volatile wm_page;	// the desktop's page (DESK_SYNC), or NULL
static volatile int wm_busy;		// the Mac is inside such a call
static uint32 shape_serial;		// shape_lock: the last shape sent
// shape_lock: a call emptied the target's window list and the empty shape
// waits out the usual debounce (12 ticks, an installer's gap), since the
// next window (GetNewDialog, NewWindow: not patched) may follow at once.
// The page says DESK_WM_GAP meanwhile, so the desktop keeps the old
// window's pixels instead of copying the Mac's desktop into its shape.
static bool empty_gap;
// shape_lock: the target has called ExitToShell (DeskWmQuit). Its windows
// are going and the Mac paints its desktop where they were, so while it
// is in front none of them is sent again, and the empty shape goes out
// at once instead of after the empty-list wait. quit_unsent: that shape
// has not gone out yet (a full socket); the page says DESK_WM_GAP until
// it has, so the desktop keeps the windows' last pixels.
static bool quit_hold, quit_unsent;
static uint32 quit_tick;

// shape_lock: the page's busy word from wm_busy, empty_gap and quit_unsent
static void wm_page_busy(void)
{
	desk_wm_sync *page = wm_page;
	if (page)
		__atomic_store_n(&page->busy, __atomic_load_n(&wm_busy, __ATOMIC_ACQUIRE) ? 1u :
		                 empty_gap || quit_unsent ? (uint32)DESK_WM_GAP : 0u, __ATOMIC_RELEASE);
}

// shape_lock: the shape the desktop has is the quitting one
static void quit_sent(void)
{
	if (!quit_unsent) return;
	quit_unsent = false;
	wm_page_busy();
}

static void set_gap(bool on)
{
	if (empty_gap == on) return;
	empty_gap = on;
	wm_page_busy();
}

// WindowList and WindowRecord are System 7 structures. Send rectangles,
// never guest pointers, only when the visible set changes. Menus track
// inside MenuSelect, so an idle-only hook would miss the entire gesture.
// FROM_WM: the Mac thread, as a Window Manager call returns (the window
// list is the call's result, not one the Process Manager is swapping).
static void publish_shape_locked(bool from_wm)
{
	extern bool CrashBoxBounds(int &, int &, int &, int &);
	int left, top, right, bottom;
	extern bool MacErrorBounds(int &, int &, int &, int &);
	bool stalled = CrashBoxBounds(left, top, right, bottom);
	bool system_error = !stalled && target[0] && HasMacStarted() &&
		MacErrorBounds(left, top, right, bottom) &&
		right <= (int)desk_w && bottom <= (int)desk_h;
	stalled |= system_error;
	// Once the WM activates this app it no longer accepts preview
	// messages. Keep publishing normal regions after Escape.
	if (system_error || (stalled && target[0] && HasMacStarted() && target_front()))
		__atomic_store_n(&app_ready, 1, __ATOMIC_RELEASE);
	bool preview = !__atomic_load_n(&app_ready, __ATOMIC_ACQUIRE);
	if (preview && stalled) return;
	// The cold producer exits before normal activation. Only sample an
	// application window after the startup app owns the process name.
	if (preview && (!HasMacStarted() || (!target_front() && !setup_front()))) return;
	static desk_shape last;
	if (last.closing) {
		quit_sent();	// the window is going anyway
		return;
	}
	desk_shape m = {};
	m.h.type = preview ? DESK_PREVIEW : DESK_SHAPE;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	uint32 w = ReadMacInt32(0x9d6);
	// Finder regains focus briefly during some launches (Photoshop).
	static uint32 finder_since;
	// Background Toolbox catalog polling changes CurApName on each turn.
	// It owns no UI and must not interrupt the Finder shutdown debounce.
	if (!stalled && target[0] && !preview && ReadMacInt8(0x910) == 13 &&
	    !memcmp(Mac2HostAddr(0x911), "Linux Toolbox", 13)) return;
	bool hiding_finder = false;
	const bool quitting = quit_hold && !preview && target_front();
	if (stalled) {
		// A hang can precede the first idle event. Give the recovery
		// dialog focus even if the app was only a launch preview.
		desk_rect &box = m.rects[m.count++];
		box.left = left;
		box.top = top;
		box.right = right;
		box.bottom = bottom;
	} else if (target[0] && !preview && ReadMacInt8(0x910) == 6 &&
	    !memcmp(Mac2HostAddr(0x911), "Finder", 6)) {
		uint32 ticks = ReadMacInt32(0x16a);
		if (!finder_since) finder_since = ticks;
		// During installation the Process Manager briefly schedules Finder
		// between dialog events. Do not withdraw a still-visible window
		// on each switch. Hide the desktop on sustained return to Finder.
		// Installed launchers own a private disk. Withdraw the old shape
		// promptly, then let System 7 finish a clean shutdown offscreen.
		const uint32 elapsed = ticks - finder_since;
		const uint32 hide_after = installed ? 8 : installer ? installer_gap_ticks : 600;
		const uint32 close_after = installed ? 90 : installer ? 120 : 600;
		if (elapsed < hide_after) return;
		if (elapsed < close_after) {
			hiding_finder = true;
		} else {
			m.closing = 1;
			desk_close_pending = true;
		}
	} else if (!target[0] && !w && !ReadMacInt32(0xa1c)) {
		m.closing = 1;
	} else if (quitting) {
		// ExitToShell: none of the target's windows, whatever the list
		// holds while the Process Manager takes them down
		finder_since = 0;
	} else {
		if ((!installer && !installed) || target_front()) finder_since = 0;
		// MBSaveLoc: stack offset in bytes, then 28-byte menu saves.
		uint32 p = handle_data(ReadMacInt32(0xb5c), 2);
		int used = p ? ReadMacInt16(p) : 0;
		if (used <= 8 * 28 && used % 28 == 0 && ram_span(p, used + 8))
			for (int off = used; off; off -= 28)
				add_rect(m, p + off, 2);
		for (int n = 0; n < 64 && ram_span(w, 148) && m.count < DESK_RECTS; n++) {
			if (ReadMacInt8(w + 110)) { // visible, strucRgn (includes the frame)
				uint32 r = handle_data(ReadMacInt32(w + 114), 10);
				if (r) add_rect(m, r + 2, 0);
			}
			w = ReadMacInt32(w + 144);
		}
	}
	// Installers sometimes hand off to a separate setup utility. Its
	// visible window also interrupts the return-to-Finder timer.
	if ((installer || installed) && m.count && !stalled) finder_since = 0;
	if (preview) {
		// Exclude boot desktops, the menu bar, and tool palettes.
		m.closing = 0;
		int count = m.count;
		m.count = 0;
		for (int i = 0; i < count; i++) {
			desk_rect d = m.rects[i];
			if (d.left > 0 && d.top >= 20 && d.right < (int)desk_w && d.bottom < (int)desk_h &&
			    d.right - d.left >= 240 && d.bottom - d.top >= 120 &&
			    d.left < (int)desk_w / 2 && d.right > (int)desk_w / 2) {
				m.rects[m.count++] = d;
				break;
			}
		}
		if (!m.count && !last.count) return;
		// Local apps can enter ModalDialog before their first idle
		// trap. Give the validated target window input immediately.
		// Profile snapshot producers still publish only a preview.
		if (target[0] && m.count) {
			__atomic_store_n(&app_ready, 1, __ATOMIC_RELEASE);
			m.h.type = DESK_SHAPE;
		}
	}
	// WindowList belongs to the current process. Background tasks may
	// run for arbitrarily long periods while Word still owns the screen.
	// Only the target itself can confirm that its last window closed.
	// Debounce short transitions while the Process Manager swaps globals.
	static uint32 empty_since;
	// Startup-app clones also switch low-memory globals while a background
	// task runs. A transient empty WindowList must not erase the document
	// and all its palettes. Genuine shutdown (closing) still goes through.
	if (!preview && !hiding_finder && !quitting && !m.closing && !m.count && last.count) {
		if (!target_front()) {
			empty_since = 0;
			set_gap(false);
			return;
		}
		uint32 ticks = ReadMacInt32(0x16a);
		if (!empty_since) empty_since = ticks;
		// The target's own CloseWindow or HideWindow has just emptied it,
		// but its next window may come without a patched call (an
		// installer's next dialog, a splash screen's main window): wait
		// as before, and have the desktop hold the old pixels meanwhile.
		if (ticks - empty_since < (installer ? installer_gap_ticks : 12u)) {
			if (from_wm) set_gap(true);
			return;
		}
	} else {
		empty_since = 0;
	}
	m.serial = last.serial;
	if (!memcmp(&m, &last, sizeof m)) {
		set_gap(false);
		quit_sent();
		return;
	}
	// The serial goes to the page first: the desktop holds the window's
	// pixels until this shape has come
	m.serial = shape_serial + 1;
	desk_wm_sync *page = wm_page;
	if (page) __atomic_store_n(&page->shape, m.serial, __ATOMIC_RELEASE);
	if (send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL) != sizeof m) {
		if (page) __atomic_store_n(&page->shape, shape_serial, __ATOMIC_RELEASE);
		set_gap(false);
		return;
	}
	shape_serial = m.serial;
	set_gap(false);		// after the serial: the desktop waits for this shape
	quit_sent();		// (any shape: the desktop has one with no windows held)
	{
		static bool reported;
		if (!reported && m.h.type == DESK_SHAPE && m.count && !m.closing) {
			printf("macbox: desktop: sent first active window layout (%u regions)\n", (unsigned)m.count);
			reported = true;
			__atomic_store_n(&window_shown, 1, __ATOMIC_RELEASE);
		}
		last = m;
	}
}

// The input thread, about once a tick: not inside a window call
static void publish_shape()
{
	if (__atomic_load_n(&wm_busy, __ATOMIC_ACQUIRE))
		return;
	pthread_mutex_lock(&shape_lock);
	publish_shape_locked(false);
	pthread_mutex_unlock(&shape_lock);
}

// wm_sync_macbox.cpp, the Mac thread
bool DeskWmSyncWanted(void)
{
	return desk_window_mode && __atomic_load_n(&shapes_on, __ATOMIC_ACQUIRE);
}

void DeskWmBusy(bool busy)
{
	pthread_mutex_lock(&shape_lock);
	__atomic_store_n(&wm_busy, busy, __ATOMIC_RELEASE);
	wm_page_busy();
	pthread_mutex_unlock(&shape_lock);
}

// ExitToShell's stub, before the original runs: the target's windows
// are still on the screen. Send the shape without them now, so that the
// desktop never copies the Mac's desktop painted where they were.
void DeskWmQuit(void)
{
	if (desk_fd < 0 || !__atomic_load_n(&shapes_on, __ATOMIC_ACQUIRE) ||
	    !__atomic_load_n(&app_ready, __ATOMIC_ACQUIRE) || !target_front())
		return;			// a helper, a launch preview: as before
	pthread_mutex_lock(&shape_lock);
	if (!quit_hold)
		printf("macbox: window sync: %.*s calls ExitToShell; its windows leave the desktop now\n",
		       (int)ReadMacInt8(0x910), (const char *)Mac2HostAddr(0x911));
	quit_hold = quit_unsent = true;
	quit_tick = ReadMacInt32(0x16a);
	wm_page_busy();
	publish_shape_locked(true);
	pthread_mutex_unlock(&shape_lock);
}

// An idle point of the target well after its ExitToShell: a new launch
// of it (or the Process Manager's last screen, which has no windows)
static void quit_hold_idle(void)
{
	if (!quit_hold || !target_front() || ReadMacInt32(0x16a) - quit_tick < 60)
		return;
	pthread_mutex_lock(&shape_lock);
	quit_hold = false;
	quit_sent();
	pthread_mutex_unlock(&shape_lock);
}

void DeskWmEnd(void)
{
	if (desk_fd < 0 || !__atomic_load_n(&shapes_on, __ATOMIC_ACQUIRE))
		return;
	pthread_mutex_lock(&shape_lock);
	publish_shape_locked(true);
	pthread_mutex_unlock(&shape_lock);
}

// The input thread: the desktop's sync page (DESK_SYNC, fd in input_fds[0])
static void wm_page_arrived(void)
{
	int fd = input_fds[0];
	input_fds[0] = -1;
	if (fd < 0 || wm_page) {
		if (fd >= 0) close(fd);
		return;
	}
	void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (p == MAP_FAILED) {
		printf("macbox: window sync: cannot map the desktop's page (%s)\n", strerror(errno));
		return;
	}
	desk_wm_sync *page = (desk_wm_sync *)p;
	pthread_mutex_lock(&shape_lock);
	page->shape = shape_serial;
	__atomic_store_n(&wm_page, page, __ATOMIC_RELEASE);
	wm_page_busy();
	pthread_mutex_unlock(&shape_lock);
	printf("macbox: window sync: the desktop holds this Mac's pixels during window moves and closes\n");
}

static bool desk_told_busy(void);

static void *desk_input_func(void *arg)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
	extern void CrashPoll(void);			// crash_macbox.cpp
	extern bool CrashKey(int code, int value);
	extern void MacboxWakeOnInput(void);
	extern uint32 macbox_tick_count(void);
	extern bool MacboxLongWait(void);
	// events, and the clipboard (up to 64 KB)
	static uint8 msg[DESK_CLIP_MSG_MAX + 4] __attribute__((aligned(4)));
	vector<uint8> clip;
	const bool shapes = integrated && !getenv("MACBOX_PRELOAD");
	__atomic_store_n(&shapes_on, shapes, __ATOMIC_RELEASE);
	if (shapes) {
		// The sync page for window moves and closes (an older desktop
		// does not answer: then nothing is held)
		struct desk_hdr want = { DESK_SYNC_WANT, sizeof want, desk_win };
		send(desk_fd, &want, sizeof want, MSG_DONTWAIT | MSG_NOSIGNAL);
	}
	unsigned buttons = 0;
	bool keys[KEY_MAX + 1] = {};
	unsigned held = 0;
	uint32 last_scan = 0;
	unsigned moves = 0;
	// Quiet scan: a whole Mac (no shape scan) that has had nothing from
	// desk for QUIET_SCAN_TICKS. Then the passive scan only feeds the tick
	// watchdog (500 ms), the crash and error-box checks (seconds) and the
	// Mac's clipboard, so it runs every QUIET_SCAN_MS instead of 100 ms.
	// In Snow's 16 MHz SE/30 each wake of this thread (two switches, poll,
	// two clock reads) took about 2 ms, 2% of the CPU at 10 a second, while
	// the Mac computed in front. Any message from desk wakes poll at once and
	// restores 100 ms. So does a tick count that did not move since the last
	// pass (30 ticks are due in 500 ms): the tick watchdog then gets its
	// 100 ms checks even when the stall begins in a quiet spell.
	// MACBOX_QUIET_SCAN=0 or /etc/macbox/no-quiet-scan turns it off.
	// After QUIET_LONG_TICKS (5 s) with nothing from desk the scan slows
	// again, to quiet_long_ms (2 s), bounded by CrashQuietMs(): the restart
	// keys, an error box and the hang watchdog still get their checks on
	// time; the tick watchdog's first look at a stall that begins in such a
	// spell comes up to 2 s later instead of 0.5 s (docs/background-wakes.md).
	// MACBOX_QUIET_SCAN_MS=500 or /etc/macbox/no-quiet-wakes keeps 500 ms.
	enum { QUIET_SCAN_TICKS = 60, QUIET_SCAN_MS = 500, QUIET_LONG_TICKS = 300 };
	// A Mac with windows in front scans its window shapes every 35 ms, so
	// a dragged or opened window follows at once. While it computes (desk
	// has been told it is busy, DESK_BUSY) and nothing has come from desk
	// for BUSY_SCAN_TICKS (0.7 s, desk's QUIET_FRONT_AFTER_INPUT), it moves
	// no windows of its own accord, and the Window Manager calls it makes
	// publish their shapes from the Mac thread (DeskWmEnd); the scan then
	// runs every 100 ms, the background rate. On the Quadra 610 those 35 ms
	// wakes were about 20 a second more, each two switches, a poll and
	// clock reads, during Speedometer's CPU test with the window visible.
	// The computing scan now runs every computing_ms (500 ms) instead of
	// 100 ms, under the same rules as the quiet scan: only while the ticks
	// run (a stalled tick count gets its 100 ms checks for the tick
	// watchdog) and no longer than CrashQuietMs() allows (restart keys,
	// error box, hang watchdog). A window the Mac moves without a Window
	// Manager call follows up to that late; input from desk, the Mac's next
	// idle point (DeskIdleAgain) and the exit wake the poll at once. The
	// clipboard reaches desk up to that late while the Mac computes.
	// MACBOX_SCAN_COMPUTING_MS=100 or /etc/macbox/no-computing-scan keeps
	// 100 ms (range 100-5000).
	enum { BUSY_SCAN_TICKS = 42, COMPUTING_SCAN_MS = 500 };
	extern int CrashQuietMs(int max_ms);
	const char *qs = getenv("MACBOX_QUIET_SCAN");
	const bool quiet_scan = !shapes && (!qs || strcmp(qs, "0")) &&
		access("/etc/macbox/no-quiet-scan", F_OK) != 0;
	int quiet_long_ms = 2000;
	if (const char *ql = getenv("MACBOX_QUIET_SCAN_MS"))
		quiet_long_ms = atoi(ql);
	if (access("/etc/macbox/no-quiet-wakes", F_OK) == 0)
		quiet_long_ms = QUIET_SCAN_MS;
	if (quiet_long_ms < QUIET_SCAN_MS)
		quiet_long_ms = QUIET_SCAN_MS;
	if (quiet_long_ms > 5000)
		quiet_long_ms = 5000;
	int computing_ms = COMPUTING_SCAN_MS;
	if (const char *cs = getenv("MACBOX_SCAN_COMPUTING_MS"))
		computing_ms = atoi(cs);
	if (access("/etc/macbox/no-computing-scan", F_OK) == 0)
		computing_ms = 100;
	if (computing_ms < 100)
		computing_ms = 100;
	if (computing_ms > 5000)
		computing_ms = 5000;
	if (shapes)
		printf("macbox: window shape scan every %d ms while the Mac computes\n", computing_ms);
	uint32 last_msg = macbox_tick_count(), last_pass = last_msg;
	uint32 computing_waits = 0, early_wakes = 0;	// (reported at the end)
	// One line per busy stretch (DESK_BUSY told) of a second or more,
	// logged when it ends (the Mac is idle again by then): how long it
	// lasted, how many scans it made, how many of them came while the Mac
	// computed (nothing from desk for 0.7 s) and how many of those were
	// long. A Mac killed with a signal never logs the end line, so these
	// are the record of what the scan did in each launch (the out/wake-cost
	// A/B). desk logs every busy change too, so the lines stay few.
	// (The length is wall time: the Mac's ticks can lag while it computes.)
	uint32 busy_scans = 0, busy_computing = 0, busy_long = 0;
	struct timespec busy_start = {};
	auto busy_end = [&]() {
		struct timespec t;
		clock_gettime(CLOCK_MONOTONIC, &t);
		const long ms = (t.tv_sec - busy_start.tv_sec) * 1000L + (t.tv_nsec - busy_start.tv_nsec) / 1000000L;
		if (busy_scans && ms >= 1000)
			printf("macbox: window shape scan: busy %ld.%ld s, %u scans, %u computing, %u long\n",
			       ms / 1000, ms % 1000 / 100, busy_scans, busy_computing, busy_long);
		busy_scans = busy_computing = busy_long = 0;
	};
	while (!desk_cancel) {
		// During a motion burst, give ADB the next position without walking
		// every Mac window or taking the clipboard lock on every sample.
		// The count bound keeps watchdogs alive even if the tick stalls.
		uint32 now = macbox_tick_count();
		const bool ticking = now != last_pass;
		last_pass = now;
		if (!moves || now != last_scan || moves >= 8) {
			moves = 0;
			last_scan = now;
			if (shapes) publish_shape();
			if (macbox_tick_watchdog)
				macbox_tick_watchdog();
			CrashPoll();
			if (desk_clip && RtbDeskClipTake(clip) &&
			    send(desk_fd, &clip[0], clip.size(), MSG_DONTWAIT | MSG_NOSIGNAL) < 0)
				printf("macbox: clipboard: could not send it to the desktop: %s\n", strerror(errno));
		}
		struct pollfd pf[2] = { { desk_fd, POLLIN, 0 }, { desk_wake_pipe[0], POLLIN, 0 } };
		// A focus or input event wakes poll immediately. Only the passive
		// shape scan runs less often while the Mac is behind other windows.
		// The socket always triggers an immediate wake. Passive window
		// scans can wait while the Mac thread itself is parked.
		const bool computing = shapes && desk_told_busy() && now - last_msg >= BUSY_SCAN_TICKS;
		int interval = MacboxLongWait() ? 150 :
			shapes && !computing && !__atomic_load_n(&desk_background, __ATOMIC_RELAXED) ? 35 : 100;
		if (quiet_scan && interval == 100 && ticking && now - last_msg >= QUIET_SCAN_TICKS) {
			interval = QUIET_SCAN_MS;
			if (quiet_long_ms > QUIET_SCAN_MS && now - last_msg >= QUIET_LONG_TICKS)
				interval = CrashQuietMs(quiet_long_ms);
		}
		if (shapes && desk_told_busy()) {
			if (!busy_scans)
				clock_gettime(CLOCK_MONOTONIC, &busy_start);
			busy_scans++;
			busy_computing += computing;
		} else if (busy_scans)
			busy_end();
		if (computing && interval == 100 && ticking && computing_ms > 100) {
			interval = CrashQuietMs(computing_ms);
			computing_waits++;
			busy_long++;
		}
		if (poll(pf, pf[1].fd >= 0 ? 2 : 1, interval) <= 0) {
			moves = 0;
			continue;
		}
		if (pf[1].revents) {
			char drain[16];
			early_wakes++;
			while (read(desk_wake_pipe[0], drain, sizeof drain) > 0) {}
			if (!(pf[0].revents)) {
				moves = 0;
				continue;
			}
		}
		unsigned consecutive = moves;
		int n = desk_recv_input(msg, sizeof msg);
		if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
		last_msg = macbox_tick_count();
		if (n <= 0) {
			__atomic_store_n(&desk_background, 0, __ATOMIC_RELAXED);
			SfDeskGone();		// a native file dialog cannot answer now
			MacboxWakeOnInput();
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
dispatch:
		moves = 0;
		if (n >= (int)sizeof(struct desk_clip) && ((struct desk_hdr *)msg)->type == DESK_CLIP) {
			if (desk_clip)
				RtbDeskClipGive(msg, n);
			MacboxWakeOnInput();
			continue;
		}
		if (n == sizeof(desk_file_answer) && ((desk_hdr *)msg)->type == DESK_FILE_ANSWER) {
			SfDeskAnswer((const desk_file_answer *)msg);
			MacboxWakeOnInput();
			continue;
		}
		if (n == sizeof(desk_file_hit) && ((desk_hdr *)msg)->type == DESK_FILE_HIT) {
			SfDeskHit((const desk_file_hit *)msg);
			MacboxWakeOnInput();
			continue;
		}
		if (n == sizeof(desk_direct) && ((desk_hdr *)msg)->type == DESK_DIRECT) {
			DeskDirectPost((const desk_direct *)msg);
			continue;
		}
		if (n == sizeof(desk_hdr) && ((desk_hdr *)msg)->type == DESK_SYNC) {
			wm_page_arrived();
			desk_drop_fds();
			continue;
		}
		desk_drop_fds();
		if (n == sizeof(desk_pcm) && ((desk_hdr *)msg)->type == DESK_PCM) {
			desk_pcm block;
			memcpy(&block, msg, sizeof block);
			DeskCapture(block);
			continue;
		}
		struct desk_event ev;
		if (n < (int)sizeof ev || ((struct desk_hdr *)msg)->type != DESK_EVENT)
			continue;
		memcpy(&ev, msg, sizeof ev);
		ShadowPoke();		// (nothing at the window's own depth)
		if (ev.kind == DESK_EV_MOUSE_MOVE) moves = consecutive + 1;
		// While the 68k is busy, several absolute motion events may have
		// accumulated. Deliver the latest position with a single ADB IRQ.
		// Never merge drag samples or cross a key/button/clipboard boundary.
		if (!buttons && ev.kind == DESK_EV_MOUSE_MOVE) {
			for (int i = 0; i < 7; i++) {
				n = desk_recv_input(msg, sizeof msg);
				if (n <= 0) break;
				struct desk_event next;
				if (n < (int)sizeof next) break;
				memcpy(&next, msg, sizeof next);
				if (next.h.type != DESK_EVENT || next.kind != DESK_EV_MOUSE_MOVE) break;
				ev = next;
				n = 0;
			}
			ADBMouseMoved(ev.x, ev.y);
			if (n > 0) {
				// Process the first non-motion record before polling again.
				goto dispatch;
			}
			continue;
		}
		switch (ev.kind) {
		case DESK_EV_MOUSE_MOVE:
			ADBMouseMoved(ev.x, ev.y);
			break;
		case DESK_EV_MOUSE_DOWN:
			buttons |= 1u << (ev.code < 3 ? ev.code : 0);
			CrashKey(ev.code == 1 ? BTN_RIGHT : ev.code == 2 ? BTN_MIDDLE : BTN_LEFT, 1);
			ADBMouseButtonAt(ev.x, ev.y, ev.code < 3 ? ev.code : 0, true);
			break;
		case DESK_EV_MOUSE_UP:
			buttons &= ~(1u << (ev.code < 3 ? ev.code : 0));
			ADBMouseButtonAt(ev.x, ev.y, ev.code < 3 ? ev.code : 0, false);
			break;
		case DESK_EV_END_SESSION:
		case DESK_EV_CLOSE: {
			if (ev.kind == DESK_EV_CLOSE && !desk_close_shutdown)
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
				if ((ev.value == 1 || ev.value == 0) && keys[ev.code] != (ev.value != 0)) {
					keys[ev.code] = ev.value != 0;
					if (ev.value) ++held; else --held;
				}
				if (ev.value == 1) ADBKeyDown(desk_adb[ev.code]);
				else if (ev.value == 0) ADBKeyUp(desk_adb[ev.code]);
			}
			break;
		case DESK_EV_ACTIVATE:
			__atomic_store_n(&desk_background, 0, __ATOMIC_RELAXED);
			break;
		case DESK_EV_DEACTIVATE:
			__atomic_store_n(&desk_background, 1, __ATOMIC_RELAXED);
			memset(keys, 0, sizeof keys);
			held = buttons = 0;
			// the user left this Mac: what its front application copied
			// goes to the desktop (rtb_macbox.cpp)
			if (desk_clip)
				RtbDeskClipLeave();
			break;
		}
		// Queue the ADB interrupt or publish the focus/close state before
		// waking a waiter, so it cannot go back to sleep ahead of input.
		__atomic_store_n(&desk_input_held, buttons || held, __ATOMIC_RELEASE);
		// ADB posts already wake both waiters. Focus and close events
		// have no ADB IRQ of their own.
		if (ev.kind != DESK_EV_MOUSE_MOVE && ev.kind != DESK_EV_MOUSE_DOWN &&
		    ev.kind != DESK_EV_MOUSE_UP && ev.kind != DESK_EV_KEY)
			MacboxWakeOnInput();
	}
	busy_end();
	if (shapes)
		printf("macbox: window shape scan: %u long waits while the Mac computed, %u early wakes\n",
		       computing_waits, early_wakes);
	return NULL;
}


/*
 *  Init/exit
 */

static bool desk_in_background(void)
{
	return __atomic_load_n(&desk_background, __ATOMIC_RELAXED) != 0;
}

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
	// name), else "Bluebox" (the Bluebox). The client name (About This Computer) is the same.
	char title[DESK_TITLE_LEN] = "Bluebox";
	const char *t = getenv("MACBOX_DESKTOP_TITLE");
	if (t && *t) {
		int k = 0;
		for (; *t && k < DESK_TITLE_LEN - 1; t++)
			if ((unsigned char)*t >= 0x20 && *t != 0x7f)
				title[k++] = *t;
		title[k] = 0;
		if (!k) strcpy(title, "Bluebox");
	}
	const char *cm = getenv("MACBOX_DESKTOP_CLOSE");
	desk_close_shutdown = cm && !strcmp(cm, "shutdown");
	if (cm && *cm && !desk_close_shutdown)
		fprintf(stderr, "macbox: MACBOX_DESKTOP_CLOSE=%s: unknown (only \"shutdown\"); no close box\n", cm);
	snprintf(hello.name, sizeof hello.name, "%s", title);
	struct desk_welcome wel = {};
	if (send(desk_fd, &hello, sizeof hello, MSG_NOSIGNAL) < 0 ||
	    desk_wait(DESK_WELCOME, &wel, sizeof wel, NULL) < 0) {
		fprintf(stderr, "macbox: no answer from the desktop\n");
		return false;
	}
	extern void AudioDeskNoOutput(void);	// audio_macbox.cpp
	if (wel.no_sound_out)
		AudioDeskNoOutput();

	// Mac screen size: MACBOX_DESKTOP_SIZE=WxH, else the "screen win/W/H"
	// pref, else 512x384 (the LC II's own screen); at most what fits
	int w = 512, h = 384;
	if (!parse_size(getenv("MACBOX_DESKTOP_SIZE"), &w, &h))
		parse_size(PrefsFindString("screen"), &w, &h);
	const char *framed = getenv("MACBOX_DESKTOP_FRAMED");
	installer = getenv("MACBOX_INSTALLER") != NULL;
	installed = getenv("MACBOX_INSTALLED") != NULL;
	const char *name = getenv("MACBOX_DESKTOP_TARGET");
	if (name && *name && strlen(name) <= 255)
		target[0] = rtb_utf8_to_mac((const uint8 *)name, strlen(name), target+1);
	integrated = (target[0] || appmac_name()) && !(framed && !strcmp(framed, "1"));
	// A user-launched system can request its own Space. The boot console,
	// seamless app windows and hidden snapshot producers keep their modes.
	const char *space = getenv("MACBOX_DESKTOP_SPACE");
	bool dedicated = space && !strcmp(space, "1") && desk_close_shutdown &&
		!integrated && !snapshot_preparing_app() && !getenv("MACBOX_PRELOAD");
	// An app Mac and a Mac that is being prepared for a snapshot start at
	// the window's own depth whatever depth their System Folder saved: no
	// snapshot is taken at a lower one (ScreenSnapshotSave), and an app Mac
	// has no Monitors control panel at hand to set it back. A Mac in a
	// framed window starts at the depth the user chose in Monitors.
	desk_wants_native = integrated || snapshot_preparing_app() || getenv("MACBOX_PRELOAD");
	int maxw = wel.screen_w - 4, maxh = wel.screen_h - wel.menubar_h - 24;
	if (integrated || dedicated) {
		// Global QuickDraw coordinates map directly onto the Linux desktop.
		maxw = w = wel.screen_w > 1280 ? 1280 : wel.screen_w;
		maxh = h = wel.screen_h > 1024 ? 1024 : wel.screen_h;
	}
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
	desk_depth = wel.depth == 32 || wel.depth == 16 ? wel.depth : 8;
	// Pin the launcher's resolved depth across snapshot creation and restore.
	const char *depth = getenv("MACBOX_DESKTOP_DEPTH");
	if (depth && (!strcmp(depth, "8") || !strcmp(depth, "16") || !strcmp(depth, "32")))
		desk_depth = atoi(depth);
	desk_wants_color = !wel.screen_gray && wel.screen_bits >= 4;
	desk_color_pending = desk_wants_color || desk_wants_native;
	bool fixed = snapshot_fb_fixed(fix_addr, fix_len, fix_x, fix_y, fix_bpp, fix_bpr);
	if (fixed) {
		if (fix_bpp != desk_depth || (fix_addr & 4095)) {
			fprintf(stderr, "macbox: restore: the snapshot's screen (%u bpp at 0x%08x) is not a desktop window's\n", fix_bpp, fix_addr);
			return false;
		}
		if ((integrated || dedicated) && (fix_x != (uint32)w || fix_y != (uint32)h)) {
			fprintf(stderr, "macbox: restore: screen size changed; need a new desktop snapshot\n");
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
	nw.flags = (integrated ? DESK_WF_APP : 0) | DESK_WF_POLL | DESK_WF_RAW | (desk_close_shutdown ? 0 : DESK_WF_NOCLOSE);
	if (dedicated) nw.flags |= DESK_WF_SPACE;
	if (desk_depth == 32) nw.flags |= DESK_WF_RGB32;
	if (desk_depth == 16) nw.flags |= DESK_WF_RGB16;
	// Finder profiles restore into framed windows. During hidden preparation
	// use the compositor's preload path with the same framebuffer dimensions.
	if (snapshot_preparing_app() && (integrated || getenv("MACBOX_PRELOAD"))) {
		nw.flags |= DESK_WF_APP | DESK_WF_PREPARE;
		if (getenv("MACBOX_PRELOAD")) nw.flags |= DESK_WF_PRELOAD;
	}
	if (fixed) nw.flags |= DESK_WF_RESTORE;
	// A screen-sized Mac gets the frame buffer's rows if they are wider,
	// so that full screen it can draw there directly (DeskDirectPoll). A
	// restored snapshot keeps the stride it was taken with.
	const uint32 own_bpr = (uint32)w * (desk_depth / 8);
	if (desk_depth == 8 && ((integrated || dedicated) ? !fixed || fix_bpr > own_bpr : false))
		nw.flags |= DESK_WF_FBSTRIDE;
	strcpy(nw.title, title);
	struct desk_window win;
	memset(&win, 0, sizeof win);	// (an older desk sends no fb_page_offset)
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
	// Direct drawing maps the window's pages back from it (DeskDirectPoll)
	desk_memfd = fd;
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
	mode.depth = desk_depth == 32 ? VDEPTH_32BIT : desk_depth == 16 ? VDEPTH_16BIT : VDEPTH_8BIT;
	mode.bytes_per_row = win.stride;
	mode.user_data = 0;
	vector<video_mode> modes;
	modes.push_back(mode);		// (the first mode: snapshots save its index)
	printf("macbox: desktop window %d \"%s\", %dx%d, %u bpp, %d bytes/row, at 0x%08x%s\n",
	       (int)desk_win, title, (int)mode.x, (int)mode.y, desk_depth, (int)mode.bytes_per_row, (unsigned)Host2MacAddr(desk_buf),
	       desk_close_shutdown ? ", close box shuts the Mac down" : "");
	// 1, 2 and 4 bpp (and 8 in a direct-colour window) at the same size
	shadow_surface surface = { desk_buf, desk_stride, desk_w, desk_h, desk_depth };
	ShadowInit(surface, mode, modes, desk_in_background, win.fb_page_offset);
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
	if (desk_wake_pipe[0] < 0 && pipe2(desk_wake_pipe, O_NONBLOCK | O_CLOEXEC) < 0)
		desk_wake_pipe[0] = desk_wake_pipe[1] = -1;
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

// System 7 falls back to Grays when no Display Preferences record matches
// this window. Ask QuickDraw to rebuild its own device and palette once,
// at task level before a snapshot can be taken. Leave later changes alone.
// The same call brings an app Mac whose System Folder saved a lower depth
// (video_shadow.cpp) back to the window's own, and again a Mac whose
// snapshot is due at a lower depth (DeskSnapshotNative).
extern "C" {
void macbox_set_color(void);
struct {
	uint32 ret, device;
	uint16 depth;
	int16 result;
	uint16 done;
	uint16 color;		// +14 SetDepth's flags: 1 Colors, 0 Grays
} macbox_color;
}
bool DeskStartColor(M68kRegisters *saved)
{
	if (macbox_color.ret) {
		if (!macbox_color.done) return true; // no snapshots inside SetDepth
		desk_color_pending = false;
		macbox_color.ret = 0;		// (DeskSnapshotNative may ask for another look)
		macbox_color.done = 0;
		printf("macbox: %s %s at %u bpp: SetDepth result %d\n", fbdev_wants_gray ? "screen" : "desktop",
		       macbox_color.color ? "color" : "grays", macbox_color.depth, macbox_color.result);
		return false;
	}
	// Startup extensions can visit idle before Display Manager has
	// applied the final preferences. Wait for the shell or target app.
	if (!HasMacStarted() || !ReadMacInt32(0xa1c) ||
	    !ram_span((uint32)saved - 2, 72) || (ReadMacInt16((uint32)saved - 2) & 0x0700)) return false;
	if (!target_front() && !(ReadMacInt8(0x910) == 6 && !memcmp(Mac2HostAddr(0x911), "Finder", 6)))
		return false;
	uint32 handle = ReadMacInt32(0x8a4); // MainDevice
	uint32 device = handle_data(handle, 26);
	if (!device) return false;
	uint32 pixmap = handle_data(ReadMacInt32(device + 22), 34);
	if (!pixmap) return false;
	const uint32 base = ReadMacInt32(pixmap);
	const uint16 bits = ReadMacInt16(pixmap + 32), color = ReadMacInt16(device + 20) & 1;
	bool fix;
	if (fbdev_wants_gray)			// full screen on a grey panel, in Colors
		fix = color && bits >= 2 && bits <= 8;
	else if (base == Host2MacAddr(desk_buf) && bits == desk_depth)
		fix = desk_wants_color && !color;	// the window's depth, in Grays
	else					// this monitor at a lower depth (its shadow screen)
		fix = desk_wants_native && ShadowDepth() && bits == ShadowDepth() && base != Host2MacAddr(desk_buf);
	if (!fix) { // different monitor, already color, or a depth the user chose
		desk_color_pending = false;
		return false;
	}
	macbox_color.color = !fbdev_wants_gray && (desk_wants_color || color);
	uint32 pc = (uint32)saved + 66; // EmulOpTrampoline, as for the close box
	macbox_color.ret = ReadMacInt32(pc);
	macbox_color.device = handle;
	macbox_color.depth = fbdev_wants_gray ? bits : desk_depth;
	WriteMacInt32(pc, (uint32)macbox_set_color);
	return true;
}

// ScreenSnapshotSave (video_fbdev.cpp) refused a snapshot because the Mac is
// at a lower depth. DeskStartColor looked once, when the Mac started; an
// application that lowers the depth itself, at any time, comes after that.
// A Mac that only exists to take its snapshot would wait for good, so it is
// set back to the window's depth again at the next idle point, and the
// snapshot is taken at the one after. False once that has been done three
// times without the depth staying: the application insists, and the caller
// gives the snapshot up.
bool DeskSnapshotNative(void)
{
	if (!desk_wants_native || !snapshot_preparing_app())
		return false;
	if (desk_color_pending)
		return true;
	if (desk_native_again >= 3)
		return false;
	desk_native_again++;
	desk_color_pending = true;
	return true;
}

// Whose idle visit may pause a background Mac: the target's, and beside a
// Finder-launched target the two processes that always run with it.
bool DeskIdleContext(void)
{
	return target_front() || (target[0] && background_idle_helper(Mac2HostAddr(0x910)));
}

// Only an idle, fully started app Mac can nap. Never delay a close request.
// A Mac whose window the desktop has not shown yet is still launching: no
// pause, unless no window comes for three minutes (an application with no
// window of its own). Only the Mac thread calls this.
bool DeskCanNap(void)
{
	if (!(integrated && __atomic_load_n(&desk_background, __ATOMIC_RELAXED) &&
	      __atomic_load_n(&app_ready, __ATOMIC_ACQUIRE) && !desk_cancel &&
	      !desk_close_pending && !desk_close_stage))
		return false;
	static LaunchNap launch;
	bool allowed = launch.allowed(__atomic_load_n(&shapes_on, __ATOMIC_ACQUIRE),
	                              __atomic_load_n(&window_shown, __ATOMIC_ACQUIRE), ReadMacInt32(0x16a));
	// The background wait pace holds the nap after a visit that skipped
	// its sleep (DeskIdleWait).
	return bg_pace_state > 0 ? bg_pace.can_nap(allowed) : allowed;
}

bool DeskQuietTarget(void)
{
	return integrated && !installer && !desk_cancel && !desk_close_pending && !desk_close_stage &&
	       !__atomic_load_n(&desk_background, __ATOMIC_RELAXED) &&
	       !__atomic_load_n(&desk_input_held, __ATOMIC_ACQUIRE) &&
	       __atomic_load_n(&app_ready, __ATOMIC_ACQUIRE);
}

void DeskIdlePoint(M68kRegisters *r)
{
	quit_hold_idle();
	if (integrated && !__atomic_load_n(&app_ready, __ATOMIC_RELAXED) &&
	    !snapshot_preparing_app() && HasMacStarted() && target_front() && ReadMacInt32(0xa1c))
		__atomic_store_n(&app_ready, 1, __ATOMIC_RELEASE);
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

/*
 *  Native Standard File (sf_macbox.cpp, docs/native-file-dialogs.md): ask
 *  the desktop for its Open or Save dialog over this Mac's window. The
 *  answer comes back on the input thread (SfDeskAnswer).
 */
bool DeskFileAsk(struct desk_file_ask *m)
{
	if (desk_fd < 0 || !desk_thread_active || desk_cancel)
		return false;
	m->h.type = DESK_FILE_ASK;
	m->h.len = sizeof *m;
	m->h.win = desk_win;
	return send(desk_fd, m, sizeof *m, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof *m;
}

// An application's customised dialog: before its DeskFileAsk, and again
// whenever the application's items change
bool DeskFileLayout(uint32 id, const struct sfl_layout *l)
{
	if (desk_fd < 0 || !desk_thread_active || desk_cancel)
		return false;
	static struct desk_file_layout m;	// (the Mac's thread only)
	m.h.type = DESK_FILE_LAYOUT;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	m.id = id;
	m.l = *l;
	return send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof m;
}

void DeskFileCancel(uint32 id)
{
	if (desk_fd < 0)
		return;
	struct desk_file_ask m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_FILE_CANCEL;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	m.id = id;
	send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL);
}

/*
 *  Quiet front Mac (desktop/src/wm.c, DESK_BUSY): the tick thread says when
 *  Mac OS has not reached an idle point for half a second, the Mac thread
 *  when it reaches one again. Only changes are sent. The lock keeps the
 *  two messages in the order of the state they report; the tick thread
 *  only tries it, so it never waits for the Mac thread.
 */
static pthread_mutex_t desk_busy_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32 desk_busy_sent;

// Input thread: has desk been told that the Mac is busy?
static bool desk_told_busy(void)
{
	return __atomic_load_n(&desk_busy_sent, __ATOMIC_RELAXED) != 0;
}

static void desk_busy_send(uint32 busy)
{
	struct desk_busy m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_BUSY;
	m.h.len = sizeof m;
	m.h.win = desk_win;
	m.busy = busy;
	if (send(desk_fd, &m, sizeof m, MSG_DONTWAIT | MSG_NOSIGNAL) == sizeof m)
		desk_busy_sent = busy;
}

// Tick thread, at most once a tick.
void DeskBusy(void)
{
	if (desk_fd < 0 || !desk_window_mode || __atomic_load_n(&desk_busy_sent, __ATOMIC_RELAXED) ||
	    pthread_mutex_trylock(&desk_busy_lock))
		return;
	if (!desk_busy_sent)
		desk_busy_send(1);
	pthread_mutex_unlock(&desk_busy_lock);
}

// Mac thread, at every idle point: one load unless desk was told busy.
void DeskIdleAgain(void)
{
	if (!__atomic_load_n(&desk_busy_sent, __ATOMIC_RELAXED))
		return;
	pthread_mutex_lock(&desk_busy_lock);
	const bool was = desk_busy_sent;
	if (desk_busy_sent && desk_fd >= 0)
		desk_busy_send(0);
	pthread_mutex_unlock(&desk_busy_lock);
	if (was && __atomic_load_n(&shapes_on, __ATOMIC_ACQUIRE))
		desk_input_wake();	// back to the 35 ms scan now, not after the computing interval
}

/*
 *  Launch progress for desk's Opening dialog (desktop/src/launch_progress.h,
 *  deskproto.h DESK_LAUNCH): Mac OS's boot milestones (DESK_LS_BOOT, from
 *  the Mac thread: the driver install and the 1 Hz check) and the pages of
 *  a first launch's snapshot (DESK_LS_SNAPSHOT). A new milestone goes at
 *  once, page counts at most four times a second; nothing once the
 *  application runs. Returns false if desk did not take the message (its
 *  socket full). Only an integrated app Mac has the dialog; the
 *  Bluebox's window sends its milestones and DESK_LS_READY for desk's login
 *  screen (appmac_macbox.cpp bluebox_second, desktop/src/bluebox_login.h).
 */
bool DeskLaunchProgress(int stage, uint32 done, uint32 total)
{
	static int last_stage;
	static uint32 last_done;
	static struct timespec last;
	if (desk_fd < 0 || !desk_win || !desk_window_mode) return true;
	if (stage == last_stage && done == last_done) return true;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	long ms = (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000;
	if (stage == last_stage && stage != DESK_LS_BOOT && done != total && ms < 250) return true;
	struct desk_launch m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_LAUNCH;
	m.h.len = DESK_LAUNCH_SHORT;
	m.h.win = desk_win;
	m.stage = stage;
	m.done = done;
	m.total = total;
	if (send(desk_fd, &m, DESK_LAUNCH_SHORT, MSG_DONTWAIT | MSG_NOSIGNAL) == DESK_LAUNCH_SHORT) {
		// (the milestones' times, for tuning the bar: at most four lines)
		static struct timespec first;
		if (!first.tv_sec) first = now;
		if (stage == DESK_LS_BOOT)
			printf("macbox: launch progress: boot milestone %u of %u, %.1f s after the first\n", done, total,
			       (now.tv_sec - first.tv_sec) + (now.tv_nsec - first.tv_nsec) / 1e9);
		last_stage = stage;
		last_done = done;
		last = now;
		return true;
	}
	if (stage == DESK_LS_BOOT)
		printf("macbox: launch progress: boot milestone %u not sent: %s\n", done, strerror(errno));
	return false;
}

void DeskVideoExit(void)
{
	if (desk_thread_active) {
		desk_cancel = true;
		desk_input_wake();
		pthread_join(desk_thread, NULL);
		desk_thread_active = false;
	}
	DeskDirectDrop();	// (the Mac thread has stopped)
	ShadowExit();		// before the window's buffer goes
	if (desk_memfd >= 0) close(desk_memfd);
	desk_memfd = -1;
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
	// A snapshot saves the window's own pages, not the frame buffer's
	if (DeskDirectDrop())
		DeskDirectChanged(true);
	*buf = desk_buf; *w = desk_w; *h = desk_h; *bpr = desk_stride;
	*map_len = (desk_size + 4095) & ~(size_t)4095;
	return true;
}
