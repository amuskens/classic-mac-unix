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

#include <signal.h>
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
#include "user_macbox.h"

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
static struct fb_var_screeninfo fb_var;
static struct fb_fix_screeninfo fb_fix;
static int tty_fd = -1;

static vector<int> input_fds;
static pthread_t input_thread;
static volatile bool input_thread_cancel = false;
static bool input_thread_active = false;
static uint8 adb_from_evdev[KEY_MAX + 1];


/*
 *  Monitor
 */

class fbdev_monitor_desc : public monitor_desc {
public:
	fbdev_monitor_desc(const vector<video_mode> &modes, video_depth depth, uint32 id)
		: monitor_desc(modes, depth, id) {}
	virtual void switch_to_current_mode(void) {}
	virtual void set_palette(uint8 *pal, int num);
	virtual void set_gamma(uint8 *gamma, int num) {}
};

void fbdev_monitor_desc::set_palette(uint8 *pal, int num)
{
	if (offscreen) {
		memcpy(off_pal, pal, (num > 256 ? 256 : num) * 3);
		return;
	}
	if (fb_fix.visual != FB_VISUAL_PSEUDOCOLOR || num <= 0)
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
	ioctl(fb_fd, FBIOPUTCMAP, &cmap);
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
	while (!input_thread_cancel) {
		// Also the tick thread's watchdog: this thread wakes at least
		// every 100 ms, independently of the tick thread's sleep.
		macbox_tick_watchdog();
		offscreen_shot();
		if (poll(pfds.data(), pfds.size(), 100) <= 0)
			continue;
		for (size_t i = 0; i < pfds.size(); i++) {
			if (!(pfds[i].revents & POLLIN)) continue;
			struct input_event ev[32];
			ssize_t n = read(pfds[i].fd, ev, sizeof ev);
			for (int j = 0; j < (int)(n / (ssize_t)sizeof ev[0]); j++) {
				const struct input_event &e = ev[j];
				if (e.type == EV_REL) {
					if (e.code == REL_X) dx += e.value;
					else if (e.code == REL_Y) dy += e.value;
				} else if (e.type == EV_KEY) {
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

bool VideoInit(bool classic)
{
	memset(adb_from_evdev, 0xff, sizeof adb_from_evdev);
	for (size_t i = 0; i < sizeof evdev_to_adb / sizeof evdev_to_adb[0]; i++)
		adb_from_evdev[evdev_to_adb[i].linux_code] = evdev_to_adb[i].adb;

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
	fb_base = (uint8 *)mmap(NULL, fb_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_base == MAP_FAILED) { perror("macbox: fb mmap"); return false; }
	uint8 *screen = fb_base + (fb_fix.smem_start & 4095);

	int bpp = fb_var.bits_per_pixel;
	if (bpp == 16 && fb_var.green.length == 5) bpp = 15;
	video_mode mode;
	mode.x = fb_var.xres;
	mode.y = fb_var.yres;
	mode.resolution_id = 0x80;
	mode.depth = depth_from_bpp(bpp);
	mode.bytes_per_row = fb_fix.line_length;
	mode.user_data = 0;
	vector<video_mode> modes;
	modes.push_back(mode);
	printf("macbox: screen %dx%d, %d bpp, %d bytes/row, at 0x%08x\n",
	       mode.x, mode.y, bpp, mode.bytes_per_row, (unsigned)Host2MacAddr(screen));

	fbdev_monitor_desc *monitor = new fbdev_monitor_desc(modes, mode.depth, mode.resolution_id);
	monitor->set_mac_frame_base(Host2MacAddr(screen));
	VideoMonitors.push_back(monitor);

	console_graphics(true);
	memset(screen, 0, (size_t)fb_fix.line_length * fb_var.yres);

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
	if (offscreen) return;
	console_graphics(false);
	if (fb_base && fb_base != MAP_FAILED) munmap(fb_base, fb_map_len);
	if (fb_fd >= 0) close(fb_fd);
	fb_fd = -1;
}

void VideoQuitFullScreen(void) { if (!offscreen) console_graphics(false); }
void VideoInterrupt(void) {}
void VideoRefresh(void) {}
