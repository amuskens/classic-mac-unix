/*
 *  video_fbdev.cpp - macbox video and input: the Linux framebuffer is mapped
 *  straight into the Mac address space (QuickDraw draws directly to the
 *  screen, no copying), the palette goes to FBIOPUTCMAP, and keyboard/mouse
 *  come from evdev (grabbed exclusively, so the Linux console doesn't also
 *  see the keystrokes).
 *
 *  "fbdevicefile none" runs the Mac without a screen or input (a second Mac
 *  next to the one on the console, docs/sandbox.md): QuickDraw draws into an
 *  offscreen 640x480x8 buffer. Creating STATEDIR/screenshot makes the input
 *  thread write STATEDIR/screen.ppm (and delete the request).
 *
 *  Part of macbox. Uses Basilisk II's video/ADB core (GPL v2).
 */

#include "sysdeps.h"

#include <errno.h>
#include <signal.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/vt.h>
#include <dirent.h>
#include <poll.h>
#include <vector>
using std::vector;

#include "cpu_emulation.h"
#include "main.h"
#include "adb.h"
#include "prefs.h"
#include "video.h"
#include "video_defs.h"

#define DEBUG 0
#include "debug.h"

#include "keymap_adb.h"
#include "snapshot.h"
#include "snapshot_screen.h"
#include "user_macbox.h"
#include "video_shadow.h"
#include "fb_map.h"

static bool offscreen = false;
static uint8 *off_screen;
static uint8 off_pal[256 * 3];
static const int OFF_W = 640, OFF_H = 480;

static void offscreen_shot(void)
{
	const char *sd = MacboxStateDir();
	if (!offscreen || !sd) return;
	char req[300], out[300], tmp[310];
	snprintf(req, sizeof req, "%s/screenshot", sd);
	if (access(req, F_OK) < 0) return;
	unlink(req);
	snprintf(out, sizeof out, "%s/screen.ppm", sd);
	snprintf(tmp, sizeof tmp, "%s.part", out);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", OFF_W, OFF_H);
	for (int i = 0; i < OFF_W * OFF_H; i++)
		fwrite(off_pal + off_screen[i] * 3, 1, 3, f);
	fclose(f);
	rename(tmp, out);
}

static int fb_fd = -1;
static uint8 *fb_base;
static size_t fb_map_len;
static size_t fb_slack;		// spare room mapped after the screen (fb_map.h)
static struct fb_var_screeninfo fb_var;
static struct fb_fix_screeninfo fb_fix;
static int tty_fd = -1;

static vector<int> input_fds;
static pthread_t input_thread;
static volatile bool input_thread_cancel = false;
static bool input_thread_active = false;
static uint8 adb_from_evdev[KEY_MAX + 1];
static bool headless;		// --headless (snapshot clones): screen in memory, no input


/*
 *  Monitor
 */

class fbdev_monitor_desc : public monitor_desc {
public:
	fbdev_monitor_desc(const vector<video_mode> &modes, video_depth depth, uint32 id)
		: monitor_desc(modes, depth, id) {}
	// A depth below the screen's own draws into a shadow screen
	// (video_shadow.cpp); the screen's depth draws into the frame buffer
	virtual void switch_to_current_mode(void)
	{
		uint32 base = ShadowSwitch(get_current_mode());
		if (base) set_mac_frame_base(base);
	}
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num) {}
};

/*
 *  Frame buffers without a Linux palette (CLUT) driver (docs/cards.md W2).
 *  macfb (patches/kernel/0040) reports them as STATIC_PSEUDOCOLOR and fails
 *  FBIOPUTCMAP; older kernels said PSEUDOCOLOR and dropped the colours
 *  silently ("Generic NuBus" cards). Either way the screen keeps the palette
 *  the real Mac OS loaded before Penguin ran, and nothing macbox does can
 *  change it. macbox keeps running at that depth: Mac OS's standard 256
 *  colours are probably what the card already holds if the Mac was in
 *  256 colours (not Grays) when Penguin started (unverified); palette
 *  changes from Mac programs are dropped. The fix is Thousands or Millions.
 */
static bool fb_no_clut = false;
static unsigned long fb_palette_drops = 0;

static void warn_no_clut(const char *why)
{
	char msg[512];
	snprintf(msg, sizeof msg,
	         "macbox: WARNING: %s (\"%.16s\", %d bpp) %s: Mac colours will be wrong "
	         "and Mac palette changes are dropped. Set the card to Thousands or "
	         "Millions in the Monitors control panel before booting Linux "
	         "(docs/cards-runbook.md).\n",
	         PrefsFindString("fbdevicefile") ? PrefsFindString("fbdevicefile") : "/dev/fb0",
	         fb_fix.id, fb_var.bits_per_pixel, why);
	fputs(msg, stderr);
	// Also into the kernel log, so dmesg and the console show it
	int k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	if (k >= 0) {
		char kmsg[520];
		int n = snprintf(kmsg, sizeof kmsg, "<4>%s", msg);
		if (write(k, kmsg, n) < 0) {}
		close(k);
	}
}

void fbdev_monitor_desc::set_palette(uint8 *pal, int num)
{
	// A shadow depth on a direct-colour screen converts its colours itself.
	// On an 8-bit screen its 2, 4 or 16 colours are the first entries of
	// the screen's palette, loaded below like any other.
	if (ShadowPalette(pal, num))
		return;
	if (offscreen) {
		if (num > 0) memcpy(off_pal, pal, (num > 256 ? 256 : num) * 3);
		return;
	}
	if (num <= 0)
		return;
	if (fb_no_clut) {
		if (fb_palette_drops++ == 0)
			fprintf(stderr, "macbox: palette change dropped (%d entries): the frame buffer has no palette driver\n", num);
		return;
	}
	if (fb_fix.visual != FB_VISUAL_PSEUDOCOLOR)
		return;
	uint16 r[256], g[256], b[256];
	if (num > 256) num = 256;
	for (int i = 0; i < num; i++) {
		r[i] = pal[i * 3 + 0] * 0x0101;
		g[i] = pal[i * 3 + 1] * 0x0101;
		b[i] = pal[i * 3 + 2] * 0x0101;
	}
	struct fb_cmap cmap;
	cmap.start = 0;
	cmap.len = num;
	cmap.red = r;
	cmap.green = g;
	cmap.blue = b;
	cmap.transp = NULL;
	if (fb_fd < 0)		// no frame buffer (headless): nothing to load
		return;
	if (ioctl(fb_fd, FBIOPUTCMAP, &cmap) < 0) {
		// EINVAL is macfb's "no palette driver" (patch 0040). Anything
		// else (EFAULT, ENOMEM in fb_set_user_cmap) may be transient:
		// log it once and keep trying with the next palette.
		static bool other_logged = false;
		if (errno == EINVAL) {
			fb_no_clut = true;
			warn_no_clut("refused the palette (FBIOPUTCMAP)");
		} else if (!other_logged) {
			other_logged = true;
			fprintf(stderr, "macbox: FBIOPUTCMAP failed (%s); will retry on the next palette change\n",
			        strerror(errno));
		}
	}
}

static video_depth depth_from_bpp(int bpp)
{
	switch (bpp) {
		case 1: return VDEPTH_1BIT;
		case 2: return VDEPTH_2BIT;
		case 4: return VDEPTH_4BIT;
		case 8: return VDEPTH_8BIT;
		case 15: case 16: return VDEPTH_16BIT;
		default: return VDEPTH_32BIT;
	}
}


/*
 *  Console: put the VT in graphics mode so fbcon stops drawing
 */

static void console_graphics(bool on)
{
	if (tty_fd < 0) {
		tty_fd = open("/dev/tty0", O_RDWR);
		if (tty_fd < 0)
			tty_fd = open("/dev/tty1", O_RDWR);
	}
	if (tty_fd >= 0)
		ioctl(tty_fd, KDSETMODE, on ? KD_GRAPHICS : KD_TEXT);
}


/*
 *  Input
 */

static bool test_bit(const unsigned long *bits, int bit)
{
	return bits[bit / (8 * sizeof(long))] & (1UL << (bit % (8 * sizeof(long))));
}

static void open_input_devices(void)
{
	DIR *d = opendir("/dev/input");
	if (!d) return;
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		if (strncmp(de->d_name, "event", 5) != 0)
			continue;
		char path[64];
		snprintf(path, sizeof path, "/dev/input/%s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0) continue;
		unsigned long evbits[(EV_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = {0};
		ioctl(fd, EVIOCGBIT(0, sizeof evbits), evbits);
		if (!test_bit(evbits, EV_KEY) && !test_bit(evbits, EV_REL)) { close(fd); continue; }
		char name[128] = "?";
		ioctl(fd, EVIOCGNAME(sizeof name), name);
		if (ioctl(fd, EVIOCGRAB, 1) < 0)
			printf("macbox: warning: could not grab %s\n", path);
		printf("macbox: input %s (%s)\n", path, name);
		input_fds.push_back(fd);
	}
	closedir(d);
}

// The Linux Terminal's confirmation (sandbox_macbox.cpp): macbox lets go
// of its exclusive hold on the input devices while the sandbox's helper
// process asks the user, and takes it back afterwards
void VideoInputGrab(bool on)
{
	for (size_t i = 0; i < input_fds.size(); i++)
		ioctl(input_fds[i], EVIOCGRAB, on ? 1 : 0);
}

static void *input_func(void *arg)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, NULL);

	vector<struct pollfd> pfds(input_fds.size());
	for (size_t i = 0; i < input_fds.size(); i++) {
		pfds[i].fd = input_fds[i];
		pfds[i].events = POLLIN;
	}
	int dx = 0, dy = 0;
	extern void macbox_tick_watchdog(void);	// main_macbox.cpp
	extern void CrashPoll(void);			// crash_macbox.cpp
	extern bool CrashKey(int code, int value);
	while (!input_thread_cancel) {
		// Also the tick thread's watchdog: this thread wakes at least
		// every 100 ms, independently of the tick thread's sleep.
		macbox_tick_watchdog();
		offscreen_shot();
		CrashPoll();	// restart keys, hang watchdog (docs/crash-handling.md)
		if (poll(pfds.data(), pfds.size(), 100) <= 0)
			continue;
		for (size_t i = 0; i < pfds.size(); i++) {
			if (!(pfds[i].revents & POLLIN)) continue;
			struct input_event ev[32];
			ssize_t n = read(pfds[i].fd, ev, sizeof ev);
			ShadowPoke();		// (nothing at the screen's own depth)
			for (int j = 0; j < (int)(n / (ssize_t)sizeof ev[0]); j++) {
				const struct input_event &e = ev[j];
				if (e.type == EV_REL) {
					if (e.code == REL_X) dx += e.value;
					else if (e.code == REL_Y) dy += e.value;
				} else if (e.type == EV_KEY) {
					if (CrashKey(e.code, e.value))
						continue;	// macbox's own keys
					if (e.code == BTN_LEFT || e.code == BTN_RIGHT || e.code == BTN_MIDDLE) {
						int b = e.code == BTN_LEFT ? 0 : e.code == BTN_RIGHT ? 1 : 2;
						if (e.value) ADBMouseDown(b); else ADBMouseUp(b);
					} else if (e.code <= KEY_MAX && adb_from_evdev[e.code] != 0xff) {
						int adb = adb_from_evdev[e.code];
						if (e.value == 1) ADBKeyDown(adb);
						else if (e.value == 0) ADBKeyUp(adb);
						// value 2 = autorepeat: Mac OS does its own repeat
					}
				} else if (e.type == EV_SYN && (dx || dy)) {
					ADBMouseMoved(dx, dy);
					dx = dy = 0;
				}
			}
		}
	}
	return NULL;
}


/*
 *  Init/exit
 */

// desktop (docs/desktop.md): MACBOX_DESKTOP=<socket> shows the Mac in a
// window of the native desktop instead of on /dev/fb0 (video_desk.cpp)
extern bool DeskVideoInit(bool classic);
extern void DeskVideoExit(void);
static bool desk_mode;
extern bool fbdev_wants_gray, desk_color_pending;	// video_desk.cpp

bool VideoInit(bool classic)
{
	if (getenv("MACBOX_DESKTOP") && *getenv("MACBOX_DESKTOP")) {
		desk_mode = true;
		return DeskVideoInit(classic);
	}
	memset(adb_from_evdev, 0xff, sizeof adb_from_evdev);
	for (size_t i = 0; i < sizeof evdev_to_adb / sizeof evdev_to_adb[0]; i++)
		adb_from_evdev[evdev_to_adb[i].linux_code] = evdev_to_adb[i].adb;

	// macbox snapshot (docs/snapshots.md): a restore maps the screen at the
	// snapshot's address (Mac OS holds pointers to it); --headless uses
	// memory instead of /dev/fb0 and no input devices.
	uint32 fix_addr = 0, fix_len = 0, fix_x = 0, fix_y = 0, fix_bpp = 0, fix_bpr = 0;
	bool fixed = snapshot_fb_fixed(fix_addr, fix_len, fix_x, fix_y, fix_bpp, fix_bpr);
	headless = snapshot_headless();
	if (headless) {
		memset(&fb_var, 0, sizeof fb_var);
		memset(&fb_fix, 0, sizeof fb_fix);
		fb_var.xres = fixed ? fix_x : 640;
		fb_var.yres = fixed ? fix_y : 480;
		fb_var.bits_per_pixel = fixed ? (fix_bpp == 15 ? 16 : fix_bpp) : 8;
		if (fix_bpp == 15) fb_var.green.length = 5;
		fb_fix.line_length = fixed ? fix_bpr : 640;
		fb_fix.visual = FB_VISUAL_PSEUDOCOLOR;
		fb_fix.smem_start = fixed ? (fix_addr & 4095) : 0;
		fb_fix.smem_len = fb_fix.line_length * fb_var.yres;
		fb_map_len = ((fb_fix.smem_start & 4095) + fb_fix.smem_len + 4095) & ~4095;
		// A cold boot (app Macs, docs/app-macs.md): slack after the screen,
		// as for "fbdevicefile none" (the ROM's screen fill runs past the end)
		fb_slack = fixed ? 0 : 65536;
		fb_base = (uint8 *)mmap(fixed ? (void *)(fix_addr & ~4095) : NULL, fb_map_len + fb_slack, PROT_READ | PROT_WRITE,
		                        MAP_PRIVATE | MAP_ANONYMOUS | (fixed ? MAP_FIXED : 0), -1, 0);
		if (fb_base == MAP_FAILED) { perror("macbox: headless screen mmap"); return false; }
		printf("macbox: headless (no frame buffer or input devices)\n");
	} else {
	const char *dev = PrefsFindString("fbdevicefile");
	if (!dev || !*dev) dev = "/dev/fb0";
	if (strcmp(dev, "none") == 0) {
		// No screen, no keyboard or mouse: an offscreen 8-bit buffer
		offscreen = true;
		// (with slack after the screen like a real frame buffer: the ROM's
		// screen fill runs one row past the end; it faulted without it)
		off_screen = (uint8 *)mmap(NULL, OFF_W * OFF_H + 65536, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (off_screen == MAP_FAILED) { perror("macbox: offscreen buffer"); return false; }
		for (int i = 0; i < 256; i++) memset(off_pal + i * 3, 255 - i, 3);
		video_mode mode;
		mode.x = OFF_W;
		mode.y = OFF_H;
		mode.resolution_id = 0x80;
		mode.depth = VDEPTH_8BIT;
		mode.bytes_per_row = OFF_W;
		mode.user_data = 0;
		vector<video_mode> modes;
		modes.push_back(mode);
		fb_fix.visual = FB_VISUAL_PSEUDOCOLOR;
		shadow_surface surface = { off_screen, (uint32)OFF_W, (uint32)OFF_W, (uint32)OFF_H, 8 };
		ShadowInit(surface, mode, modes, NULL);		// 1, 2 and 4 bpp
		fbdev_monitor_desc *monitor = new fbdev_monitor_desc(modes, mode.depth, mode.resolution_id);
		monitor->set_mac_frame_base(Host2MacAddr(off_screen));
		VideoMonitors.push_back(monitor);
		printf("macbox: no screen (fbdevicefile none): offscreen %dx%d, 8 bpp at 0x%08x, no input devices\n",
		       OFF_W, OFF_H, (unsigned)Host2MacAddr(off_screen));
		ADBSetRelMouseMode(true);
		pthread_attr_t attr;		// the input thread still runs the tick watchdog
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 128 * 1024);
		input_thread_active = pthread_create(&input_thread, &attr, input_func, NULL) == 0;
		pthread_attr_destroy(&attr);
		return true;
	}
	fb_fd = open(dev, O_RDWR);
	if (fb_fd < 0) { fprintf(stderr, "macbox: cannot open %s: %s\n", dev, strerror(errno)); return false; }
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &fb_var) < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fb_fix) < 0) {
		perror("macbox: fb ioctl");
		return false;
	}
	// smem_start may not be page aligned (DAFB: 0xf9000e00): the mapping starts
	// at the page boundary, so it must cover that offset plus the whole screen
	fb_map_len = ((fb_fix.smem_start & 4095) + fb_fix.smem_len + 4095) & ~4095;
	if (fixed && ((fix_addr & 4095) != (fb_fix.smem_start & 4095) || fix_len != fb_map_len)) {
		fprintf(stderr, "macbox: restore: frame buffer layout differs from the snapshot's\n");
		return false;
	}
	// with spare room after it: Mac OS writes past the end of the screen
	fb_base = (uint8 *)fb_map_slack(fb_fd, fb_map_len, 65536, fixed ? (void *)(uintptr)(fix_addr & ~4095) : NULL,
	                                &fb_slack);
	if (fb_base == MAP_FAILED) { perror("macbox: fb mmap"); return false; }
	}
	uint8 *screen = fb_base + (fb_fix.smem_start & 4095);

	// (a 24 bpp screen with 4-byte pixels is Millions: 32)
	int bpp = fb_draw_bpp(fb_var.bits_per_pixel, fb_var.green.length, fb_fix.line_length, fb_var.xres);
	video_mode mode;
	mode.x = fb_var.xres;
	mode.y = fb_var.yres;
	mode.resolution_id = 0x80;
	mode.depth = depth_from_bpp(bpp);
	mode.bytes_per_row = fb_fix.line_length;
	mode.user_data = 0;
	vector<video_mode> modes;
	modes.push_back(mode);		// (the first mode: snapshots save its index)
	printf("macbox: screen %dx%d, %d bpp, %d bytes/row, at 0x%08x (%.16s), %u KB spare after it\n",
	       mode.x, mode.y, bpp, mode.bytes_per_row, (unsigned)Host2MacAddr(screen), fb_fix.id,
	       (unsigned)(fb_slack >> 10));
	if (fb_var.bits_per_pixel == 24 && bpp == 32)
		printf("macbox: the frame buffer reports %d bpp: drawn as %d bpp\n", fb_var.bits_per_pixel, bpp);
	// (palette loading is still tried on a card that only probably has none)
	bool clut_doubtful = false;
	if (fb_fix.visual == FB_VISUAL_STATIC_PSEUDOCOLOR) {
		fb_no_clut = true;
		warn_no_clut("has no Linux palette driver");
	} else if (fb_fix.visual == FB_VISUAL_PSEUDOCOLOR && strncmp(fb_fix.id, "Generic NuBus", 13) == 0) {
		clut_doubtful = true;
		warn_no_clut("probably has no Linux palette driver (kernel without patch 0040)");
	}

	// 1, 2 and 4 bpp (and 8 on a direct-colour screen) at the same size.
	// Not on an 8-bit screen without a palette driver, known or probable:
	// black and white would come out as the card's colours 0 and 1. (A
	// driver that says PSEUDOCOLOR and only refuses the palette when it is
	// loaded is found too late for this: the Mac has its list of depths by
	// then.) A screen that is itself below 8 bpp has only its own depth,
	// as before.
	if ((bpp == 8 && !fb_no_clut && !clut_doubtful && fb_fix.visual == FB_VISUAL_PSEUDOCOLOR) ||
	    bpp == 15 || bpp == 16 || bpp == 32) {
		shadow_surface surface = { screen, fb_fix.line_length, fb_var.xres, fb_var.yres,
		                           (uint32)(bpp == 15 ? 16 : bpp) };
		ShadowInit(surface, mode, modes, NULL);
	}

	fbdev_monitor_desc *monitor = new fbdev_monitor_desc(modes, mode.depth, mode.resolution_id);
	monitor->set_mac_frame_base(Host2MacAddr(screen));
	VideoMonitors.push_back(monitor);

	// A grey panel (S05machine via macbox-start: MACBOX_GRAYS=1). Mac OS
	// in Colors there gives scrambled shades, and on a panel without a
	// Linux palette driver (the Duo's GSC) its colour table never reaches
	// the screen at all. Once the Mac has started, DeskStartColor
	// (video_desk.cpp) switches the main screen to Grays at its depth,
	// once; a later choice in Monitors is left alone.
	const char *gray = getenv("MACBOX_GRAYS");
	if (!headless && gray && !strcmp(gray, "1") && bpp >= 2 && bpp <= 8) {
		fbdev_wants_gray = true;
		desk_color_pending = true;
		printf("macbox: grey screen: the Mac starts in Grays\n");
	}

	if (!headless)
		console_graphics(true);
	memset(screen, 0, (size_t)fb_fix.line_length * fb_var.yres);

	if (!headless)
		open_input_devices();
	ADBSetRelMouseMode(true);
	pthread_attr_t attr;		// small stack (see the tick thread)
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	input_thread_active = pthread_create(&input_thread, &attr, input_func, NULL) == 0;
	pthread_attr_destroy(&attr);
	return true;
}

void VideoExit(void)
{
	if (desk_mode) {	// desktop window (video_desk.cpp)
		DeskVideoExit();
		return;
	}
	if (input_thread_active) {
		input_thread_cancel = true;
		pthread_join(input_thread, NULL);
		input_thread_active = false;
	}
	for (size_t i = 0; i < input_fds.size(); i++) {
		ioctl(input_fds[i], EVIOCGRAB, 0);
		close(input_fds[i]);
	}
	input_fds.clear();
	ShadowExit();		// before the screen is unmapped
	if (offscreen) return;
	if (!headless)
		console_graphics(false);
	if (fb_base && fb_base != MAP_FAILED) munmap(fb_base, fb_map_len + fb_slack);
	if (fb_fd >= 0) close(fb_fd);
	fb_fd = -1;
}

void VideoQuitFullScreen(void) { if (!offscreen && !desk_mode && !headless) console_graphics(false); }
// Direct drawing in a desktop window (video_desk.cpp), applied by the Mac
// thread between two instructions of Mac code
extern void DeskDirectPoll(void);
void VideoInterrupt(void) { if (desk_mode) DeskDirectPoll(); }
void VideoRefresh(void) {}


/*
 *  macbox snapshot (docs/snapshots.md): the screen is outside Mac RAM, so
 *  its geometry, address and pixels go into the snapshot.
 */

// A desktop window (video_desk.cpp): its buffer (width aligned to eight pixels)
extern bool DeskScreen(uint8 **buf, uint32 *w, uint32 *h, uint32 *bpr, uint32 *map_len);
extern bool DeskSnapshotNative(void);	// have the Mac set back to the window's depth

// The video driver's state (VIDE chunk) after a restore must be the screen's
// own mode at the screen's address. ScreenSnapshotSave only saves that, so
// anything else is a damaged snapshot.
static bool restored_mode_native(uint32 screen_addr, uint32 bpr)
{
	if (VideoMonitors.empty())
		return false;
	const video_mode &m = VideoMonitors[0]->get_current_mode();
	if (VideoMonitors[0]->get_mac_frame_base() == screen_addr && m.bytes_per_row == bpr && !ShadowDepth())
		return true;
	fprintf(stderr, "macbox: restore: the snapshot's video mode is not the screen's own depth\n");
	return false;
}

bool ScreenSnapshotSave(SnapBuf &b)
{
	// At a lower depth the Mac's screen address is the shadow screen's
	// (video_shadow.cpp), which a clone could not put in the same place
	// with the same pixels. The snapshot is retried at later idle points,
	// when Monitors is back at the screen's depth.
	if (ShadowDepth()) {
		// A Mac that only exists to take this snapshot (an app Mac's first
		// start) has nobody to set Monitors back. In a desktop window
		// macbox does it; on the full screen and --headless, or when the
		// application lowers the depth again each time, the Mac goes on
		// without the snapshot.
		if (snapshot_preparing_app() && !(desk_mode && DeskSnapshotNative()))
			snapshot_refusal_final = true;
		static char why[96];
		snprintf(why, sizeof why, "the Mac's screen is at %d bpp, below its own depth%s", ShadowDepth(),
		         snapshot_refusal_final ? "" : " (set Monitors back to take a snapshot)");
		snapshot_refusal = why;
		return false;
	}
	if (desk_mode) {	// the screen is a desktop window's buffer: same layout
		uint8 *buf; uint32 w, h, bpr, map_len;
		if (!DeskScreen(&buf, &w, &h, &bpr, &map_len)) {
			snapshot_refusal = "the desktop window is not set up";
			return false;
		}
		b.u32(Host2MacAddr(buf)); b.u32(map_len);
		b.u32(w); b.u32(h); b.u32(bpr / w * 8); b.u32(bpr);
		snapshot_screen_save(b, buf, bpr, h);
		return true;
	}
	if (offscreen) {	// fbdevicefile none (a macbox-run Mac without a screen)
		snapshot_refusal = "the Mac has no screen (fbdevicefile none; snapshots need the full screen or --headless)";
		return false;
	}
	uint32 bpp = fb_var.bits_per_pixel;
	if (bpp == 16 && fb_var.green.length == 5) bpp = 15;
	uint8 *screen = fb_base + (fb_fix.smem_start & 4095);
	uint32 len = fb_fix.line_length * fb_var.yres;
	b.u32(Host2MacAddr(screen)); b.u32(fb_map_len);
	b.u32(fb_var.xres); b.u32(fb_var.yres); b.u32(bpp); b.u32(fb_fix.line_length);
	b.u32(len);
	b.put(screen, len);
	return true;
}

bool ScreenSnapshotRestore(SnapReader &r)
{
	uint32 addr = r.u32(); r.u32();
	uint32 x = r.u32(), y = r.u32(), depth = r.u32();
	uint32 bpr = r.u32(), len = r.u32();
	bool rows = len & SNAP_ROWS;
	len &= ~SNAP_ROWS;
	if (desk_mode) {	// DeskVideoInit made the window the snapshot's size, at its address
		uint8 *buf; uint32 w, h, dbpr, map_len;
		if (r.bad || !DeskScreen(&buf, &w, &h, &dbpr, &map_len) || addr != Host2MacAddr(buf) ||
		    x != w || y != h || depth != dbpr / w * 8 || bpr != dbpr || len != bpr * y) {
			fprintf(stderr, "macbox: restore: desktop window geometry or address differs from the snapshot's\n");
			return false;
		}
		if (!restored_mode_native(addr, bpr))
			return false;
		return snapshot_screen_read(r, buf, bpr, y, rows);
	}
	uint8 *screen = fb_base + (fb_fix.smem_start & 4095);
	if (r.bad || addr != Host2MacAddr(screen) || x != fb_var.xres || y != fb_var.yres ||
	    bpr != fb_fix.line_length || len != bpr * y) {
		fprintf(stderr, "macbox: restore: screen geometry or address differs from the snapshot's\n");
		return false;
	}
	if (!restored_mode_native(addr, bpr))
		return false;
	return snapshot_screen_read(r, screen, bpr, y, rows);
}

// Write the screen as a PPM (8-bit indexed with the Mac palette, or 16/32-bit
// direct); used for --headless instances, which have no frame buffer.
bool ScreenSnapshotPPM(int fd)
{
	FILE *f = fdopen(fd, "wb");		// fd: created 0600 in the snapshot directory
	if (!f) { close(fd); return false; }
	if (VideoMonitors.empty()) { fclose(f); return false; }
	const uint8 *pal = VideoMonitors[0]->snapshot_palette();
	uint32 bpp = fb_var.bits_per_pixel, xres = fb_var.xres, yres = fb_var.yres, bpr = fb_fix.line_length;
	uint8 *screen = fb_base + (fb_fix.smem_start & 4095);
	if (desk_mode) {	// a desktop window: its buffer
		uint32 map_len;
		if (!DeskScreen(&screen, &xres, &yres, &bpr, &map_len)) { fclose(f); return false; }
		bpp = bpr / xres * 8;
	}
	fprintf(f, "P6\n%u %u\n255\n", xres, yres);
	uint8 *row = (uint8 *)malloc(xres * 3);
	for (uint32 y = 0; y < yres && row; y++) {
		const uint8 *s = screen + y * bpr;
		for (uint32 x = 0; x < xres; x++) {
			uint8 *d = row + 3 * x;
			if (bpp <= 8) {
				uint32 bit = x * bpp;
				uint8 v = (s[bit >> 3] >> (8 - bpp - (bit & 7))) & ((1 << bpp) - 1);
				d[0] = pal[v * 3]; d[1] = pal[v * 3 + 1]; d[2] = pal[v * 3 + 2];
			} else if (bpp == 16) {
				uint16 v = (s[2 * x] << 8) | s[2 * x + 1];
				d[0] = ((v >> 10) & 31) << 3; d[1] = ((v >> 5) & 31) << 3; d[2] = (v & 31) << 3;
			} else {
				d[0] = s[4 * x + 1]; d[1] = s[4 * x + 2]; d[2] = s[4 * x + 3];
			}
		}
		fwrite(row, 3, xres, f);
	}
	bool ok = row != NULL && !ferror(f);
	free(row);
	ok = fflush(f) == 0 && fsync(fileno(f)) == 0 && ok;
	return fclose(f) == 0 && ok;
}
