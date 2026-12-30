/*
 * server.c - the desktop server: frame buffer, evdev input, the client
 * socket, session programs, and the server's own windows (About, notes).
 *
 *   desk [-b] [-v] [-u USER] [-s SESSIONFILE] [-S SOCKET] [-f /dev/fb0|none]
 *   desk -R          put the console back into text mode (after a crash)
 *
 * The server runs as root (it owns the frame buffer and the input devices).
 * Without a usable frame buffer (no monitor) it runs on a 640x480 screen in
 * memory, for Remote Access (fb_memory; DESK_HEADLESS=0 exits instead).
 * With -u, USER is the session's user (docs/accounts.md): the socket belongs
 * to USER, USER's programs may connect, and the programs the desktop starts
 * (session file, menus) run as USER, not as root.
 *
 * See docs/desktop.md.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/kd.h>
#include <linux/rtc.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <arpa/inet.h>
#include <netinet/tcp.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <grp.h>
#include <sys/types.h>

#include "wm.h"
#include "deskdirty.h"
#include "controls.h"
#include "display.h"
#include "tcpip.h"
#include "boxsettings.h"
#include "mission.h"
#include "dockprefs.h"
#include "panels.h"
#include "printconf.h"
#include "clip.h"
#include "filedialog.h"
#include "grants.h"
#include "screenmode.h"
#include "route.h"
#include "appreg.h"
#include "restrict.h"
#include "launch_boost.h"
#include "mac_priority.h"
#include "rom_note.h"
#include "pin.h"
#include "bluebox_pref.h"
#include "about_mem.h"

static pid_t spawn_argv(char *const argv[]);
static int bluebox_descendant(pid_t pid);
static int user_groups(gid_t *g, int max);
static int user_file(const char *name, char *text, int size, int write);
struct Client;
static void mount_granted_places(struct Client *c);

#define MAX_CLIENTS 16
#define MAX_INPUTS 8
#define MAX_CLIENT_WINDOWS 10 /* desktop, seven folders, command dialog and patterns panel */
#define MAX_WIN_PIXELS (1024 * 768)

typedef struct Client {
	int fd;
	pid_t pid;
	uid_t uid;
	char name[32];
	int nwins;
	int mac;		/* has a raw-input window: a macbox (see new_window) */
	int restricted;		/* sent DESK_RESTRICT (restrict.h): for good */
	int opened;		/* windows it has ever opened */
	unsigned restrict_refused;
	int verified_mac, manage_nice, launch_nice, applied_nice, policy;
	int was_front, was_exclusive, was_full, was_playing, on_sound_rung;
	/* The sound rung (mac_priority.h): until when desk counts the Mac as
	 * playing (ms, 0 none), and its tick thread: tid (0 not looked up,
	 * -1 not found), the nice and slice desk gave it (tick_nice INT_MIN:
	 * untouched, at the launch nice). */
	uint32_t sound_until;
	int tick_nice, tick_slice;
	pid_t tick_tid;
	LaunchBoost boost;	/* favoured while its app window starts (launch_boost.h) */
	uint32_t dropped;	/* events the client did not read in time */
	struct desk_pcm pcm[3];
	unsigned queued, next;
	ClipPeer clip;		/* the session clipboard's view of it (clip.c) */
	RoutePeer route;	/* its requests to open documents in app Macs (route.c) */
	int places_mounted;	/* its granted places were mounted when it connected (grants.c) */
	PlaceAsks asks;		/* a Mac's requests about places: their rate, the user's refusals */
	int named;		/* its DESK_HELLO came: the name stays */
	uint32_t file_refused;	/* its file dialog requests that were refused, for the log */
	int ram_mb;		/* a Mac's RAM (--ramsize) for About: 0 not read, -1 none */
} Client;

static Client *clients[MAX_CLIENTS];
static int listen_fd = -1;
typedef struct {
	int fd, monotonic;
	int dx, dy; /* one evdev report can straddle two reads */
	int rem_x, rem_y; /* Mouse panel: fractional tracking */
} Input;
static Input inputs[MAX_INPUTS];
static int ninputs;
static struct pollfd mouse_fds[MAX_INPUTS];
static int nmice;
enum {
	POINTER_NICE = -8, POINTER_BURST_MS = 100
};
/* desk's own nice: DESK_NICE (-5) above the Mac ladder's top rung, or -3
 * with /etc/desk/no-sound-priority at start (mac_priority.h). */
static int desktop_nice = DESK_NICE_PLAIN;
/* desk's nice as measured after input_priority_init: the ladder runs only
 * if desk really holds DESK_NICE, so no Mac rung can reach desk's. */
static int desk_held_nice;
static int can_boost, boosted;
static uint32_t boost_until;
static struct { uint32_t samples, over17, over50, peak; } pointer_lag;
static int fb_fd = -1, tty_fd = -1;
static struct fb_var_screeninfo fb_var;
static struct fb_fix_screeninfo fb_fix;
static uint8_t *fb_map, *shadow;
static size_t fb_map_len, fb_offset;
static int fb_bpp;
static Surface screen;
static int verbose, hide_boot_mac, use_dirty_pages;
static const char *sock_path = DESK_SOCKET_DEFAULT;
static volatile sig_atomic_t quit_flag, dump_flag, child_flag;
static Win *about_win;
static Win *clip_win;		/* Edit > Show Clipboard */
/* set while a client (not the user) changes which window is in front: the
 * window that comes forward then is not sent the clipboard (clip.c) */
static int clip_quiet;
static uint32_t about_next;
static int mods, input_shared;
static Display display;
/* -u USER: the session's user (0 = none: clients run as the server does) */
static uid_t sess_uid;
static gid_t sess_gid;
static char sess_name[33], sess_home[256];

static void logf_(const char *fmt, ...)
{
	va_list ap;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	fprintf(stderr, "desk %5ld.%03ld: ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}
#define LOG(...) logf_(__VA_ARGS__)
#define VLOG(...) do { if (verbose) logf_(__VA_ARGS__); } while (0)

static uint32_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000u + ts.tv_nsec / 1000000;
}

uint32_t plat_now_ms(void) { return now_ms(); }

/* A launcher that has exited, or is a zombie, no longer runs. */
int plat_pid_alive(uint32_t pid)
{
	char path[32], stat[128];
	snprintf(path, sizeof path, "/proc/%u/stat", (unsigned)pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return 0;
	ssize_t n = read(fd, stat, sizeof stat - 1);
	close(fd);
	if (n <= 0) return 0;
	stat[n] = 0;
	const char *paren = strrchr(stat, ')');
	return !paren || (paren[1] == ' ' && paren[2] != 'Z' && paren[2] != 'X');
}

uint32_t plat_now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000000u + ts.tv_nsec / 1000;
}

/* ------------------------------------------------------- frame buffer */

static void console_graphics(int on)
{
	if (tty_fd < 0)
		tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
	if (tty_fd >= 0)
		ioctl(tty_fd, KDSETMODE, on ? KD_GRAPHICS : KD_TEXT);
}

static unsigned mac_depth, depth_override;
static uint32_t colors[256];

static int set_palette(const uint8_t (*brand)[3])
{
	/* Leave the console colors intact, including during the boot splash. */
	if (display.console) return 0;
	uint16_t r[256], g[256], b[256];
	int count = brand ? 16 : fb_bpp <= 8 ? 1 << fb_bpp : 256;
	for (int i = 0; i < count; i++) {
		const uint8_t *rgb = brand ? brand[i] : wm_truecolor ? desk_palette[i] : display.rgb[i];
		r[i] = rgb[0] * 0x0101;
		g[i] = rgb[1] * 0x0101;
		b[i] = rgb[2] * 0x0101;
		colors[i] = rgb[0] << 16 | rgb[1] << 8 | rgb[2];
		if (fb_bpp == 16) colors[i] = display_rgb555(colors[i]);
	}
	struct fb_cmap cmap = { 0, count, r, g, b, NULL };
	/* (the screen in memory has no colour table: Remote Access sends
	 * desk_palette's colours) */
	if (fb_fd >= 0 && fb_fix.visual == FB_VISUAL_PSEUDOCOLOR && ioctl(fb_fd, FBIOPUTCMAP, &cmap) < 0) {
		LOG("FBIOPUTCMAP: %s", strerror(errno));
		return 0;
	}
	return 1;
}

/* A Mac drawing straight into an 8-bit frame buffer: its own colours. */
static int put_cmap(const uint8_t (*rgb)[3])
{
	if (fb_fd < 0) return 0;
	uint16_t r[256], g[256], b[256];
	for (int i = 0; i < 256; i++) {
		r[i] = rgb[i][0] * 0x0101;
		g[i] = rgb[i][1] * 0x0101;
		b[i] = rgb[i][2] * 0x0101;
	}
	struct fb_cmap cmap = { 0, 256, r, g, b, NULL };
	if (ioctl(fb_fd, FBIOPUTCMAP, &cmap) < 0) {
		LOG("direct drawing: FBIOPUTCMAP: %s", strerror(errno));
		return 0;
	}
	return 1;
}

/* The splash owns the display until the first desktop repaint. Fixed
 * palettes and packed displays use the normal conversion path throughout. */
int plat_startup_palette(const uint8_t (*rgb)[3])
{
	if (!wm_truecolor && (fb_bpp != 8 || display.gray || fb_fix.visual != FB_VISUAL_PSEUDOCOLOR))
		return 0;
	return set_palette(rgb);
}

/* The first visible pixel. */
static uint8_t *fb_pixels(void)
{
	return fb_map + (fb_fix.smem_start & 4095) + fb_offset;
}

/* Why fb_init gave up, for the one line about the screen in memory. */
static char fb_why[128];
/* Set when fb_init found no monitor: no frame buffer device at all, or a
 * screen too small to show anything. Only then does desk fall back to a
 * screen in memory. A real screen in a format desk cannot draw on keeps
 * the old exit, so that S49desktop's recovery hands the monitor, keyboard
 * and mouse to the console instead of to a desktop nobody can see. */
static int fb_absent;
enum { FB_MIN_W = 512, FB_MIN_H = 342 };	/* the smallest Mac screen */

static int fb_refuse(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static int fb_refuse(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(fb_why, sizeof fb_why, fmt, ap);
	va_end(ap);
	LOG("%s", fb_why);
	return -1;
}

static int fb_init(const char *dev, int min_size)
{
	fb_absent = 0;
	fb_fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fb_fd < 0) {
		fb_absent = errno == ENOENT || errno == ENODEV || errno == ENXIO;
		return fb_refuse("cannot open %s: %s", dev, strerror(errno));
	}
	if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &fb_var) < 0 || ioctl(fb_fd, FBIOGET_FSCREENINFO, &fb_fix) < 0)
		return fb_refuse("fb ioctl: %s", strerror(errno));
	/* With no monitor Mac OS keeps a tiny screen in RAM (32x32x1 seen on
	 * the Quadra 610): nothing could be shown on it */
	if (min_size && (fb_var.xres < FB_MIN_W || fb_var.yres < FB_MIN_H) && (fb_absent = 1))
		return fb_refuse("%s is %ux%u, smaller than %dx%d", dev, fb_var.xres, fb_var.yres, FB_MIN_W, FB_MIN_H);
	fb_bpp = fb_var.bits_per_pixel;
	/* Quadra DAFB calls its padded xRGB framebuffer 24-bit. */
	if (fb_bpp == 16 || fb_bpp == 24 || fb_bpp == 32) {
		if (fb_bpp == 16 && (fb_fix.visual != FB_VISUAL_TRUECOLOR ||
		    fb_var.red.offset != 10 || fb_var.green.offset != 5 || fb_var.blue.offset != 0 ||
		    fb_var.red.length != 5 || fb_var.green.length != 5 || fb_var.blue.length != 5 ||
		    fb_var.red.msb_right || fb_var.green.msb_right || fb_var.blue.msb_right ||
		    ((fb_fix.smem_start | fb_fix.line_length) & 1))) {
			return fb_refuse("16-bit framebuffer requires aligned RGB555 pixels");
		}
		if (fb_fix.line_length < fb_var.xres * (fb_bpp == 16 ? 2 : 4))
			return fb_refuse("%u bytes/row is too short", fb_fix.line_length);
		/* wm.c allocates the direct-colour plane when a Mac needs it */
		wm_truecolor = fb_bpp;
	} else if (fb_bpp == 1 || fb_bpp == 2 || fb_bpp == 4 || fb_bpp == 8) {
		if (fb_fix.line_length < (fb_var.xres * fb_bpp + 7) / 8)
			return fb_refuse("%u bytes/row is too short", fb_fix.line_length);
		const char *gray = getenv("DESK_GRAYSCALE");
		display_init(&display, fb_bpp, fb_var.grayscale == 1 || (gray && !strcmp(gray, "1")),
			     fb_fix.visual == FB_VISUAL_MONO10);
		const char *console = getenv("DESK_CONSOLE_PALETTE");
		if (fb_bpp == 8 && !display.gray && console && !strcmp(console, "1")) {
			ConsolePalette *p = malloc(sizeof *p);
			if (!p) return fb_refuse("out of memory");
			display_console_init(p);
			display.console = p;
			LOG("using 8-bit console palette with software dithering");
		}
	} else {
		return fb_refuse("%d bits per pixel: unsupported framebuffer format", fb_bpp);
	}
	gfx_screen_bits = fb_bpp;
	/* The visible screen starts at the panning offset, if a driver has
	 * one (macfb does not), and must fit in the memory it reports. */
	if ((fb_var.xoffset * fb_bpp) % 8) {
		return fb_refuse("x offset %u at %d bpp: unsupported framebuffer layout", fb_var.xoffset, fb_bpp);
	}
	fb_offset = (size_t)fb_var.yoffset * fb_fix.line_length + fb_var.xoffset * fb_bpp / 8;
	if (fb_offset + (size_t)fb_fix.line_length * fb_var.yres > fb_fix.smem_len) {
		return fb_refuse("framebuffer memory (%u bytes) is smaller than the screen", fb_fix.smem_len);
	}
	/* smem_start may not be page aligned (DAFB): map from the page start */
	fb_map_len = ((fb_fix.smem_start & 4095) + fb_fix.smem_len + 4095) & ~4095UL;
	fb_map = mmap(NULL, fb_map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
	if (fb_map == MAP_FAILED) {
		fb_map = NULL;
		return fb_refuse("fb mmap: %s", strerror(errno));
	}
	/* PowerPC maps it cache-inhibited: fills there avoid dcbz (gfx.h) */
	gfx_set_uncached(fb_map, fb_map_len);
	uint8_t *pix = fb_pixels();
	if (fb_bpp == 8 && !display.gray && !display.console) {
		surface_init(&screen, pix, fb_var.xres, fb_var.yres, fb_fix.line_length);
		wm_direct_fb = 1;
	} else {
		/* Indexed shadow for desktop drawing and cursor save/restore. */
		shadow = calloc(fb_var.xres, fb_var.yres);
		if (!shadow)
			return fb_refuse("out of memory");
		surface_init(&screen, shadow, fb_var.xres, fb_var.yres, fb_var.xres);
	}
	LOG("screen %dx%d, %d bpp, %d bytes/row", fb_var.xres, fb_var.yres, fb_bpp, fb_fix.line_length);
	return 0;
}


/* Undo what a failed fb_init set up, so that nothing still uses the device. */
static void fb_release(void)
{
	if (fb_map) munmap(fb_map, fb_map_len);
	gfx_set_uncached(NULL, 0);
	if (fb_fd >= 0) close(fb_fd);
	fb_fd = -1;
	fb_map = NULL;
	fb_map_len = fb_offset = 0;
	free(shadow);
	shadow = NULL;
	free((void *)display.console);
	display.console = NULL;
	wm_truecolor = wm_direct_fb = 0;
}

/* No usable frame buffer (no monitor: patch 0218 leaves no fb0, or Mac OS
 * kept a tiny screen): an 8-bit pseudocolour screen in ordinary memory, as
 * the Quadra's built-in video has, seen only through Remote Access. fb_fd
 * stays -1, which keeps every ioctl, the depth switch and direct drawing
 * away from it; fb_var and fb_fix describe the memory so that the rest of
 * the server needs nothing else. DESK_HEADLESS_SIZE=WxH changes the size. */
static int fb_memory(const char *why)
{
	int w = 640, h = 480;
	const char *size = getenv("DESK_HEADLESS_SIZE");
	if (size) {
		int sw, sh;
		char end;
		if (sscanf(size, "%dx%d%c", &sw, &sh, &end) == 2 && sw >= FB_MIN_W && sh >= FB_MIN_H &&
		    sw <= 2048 && sh <= 2048)
			w = sw & ~3, h = sh;
		else
			LOG("DESK_HEADLESS_SIZE=%s: want WxH from %dx%d to 2048x2048; using %dx%d", size,
			    FB_MIN_W, FB_MIN_H, w, h);
	}
	fb_release();
	memset(&fb_var, 0, sizeof fb_var);
	memset(&fb_fix, 0, sizeof fb_fix);
	snprintf(fb_fix.id, sizeof fb_fix.id, "memory");
	fb_var.xres = fb_var.xres_virtual = w;
	fb_var.yres = fb_var.yres_virtual = h;
	fb_var.bits_per_pixel = 8;
	fb_var.red.length = fb_var.green.length = fb_var.blue.length = 8;
	fb_fix.type = FB_TYPE_PACKED_PIXELS;
	fb_fix.visual = FB_VISUAL_PSEUDOCOLOR;
	fb_fix.line_length = w;
	fb_fix.smem_len = (uint32_t)w * h;
	fb_map_len = (fb_fix.smem_len + 4095) & ~4095UL;
	fb_map = mmap(NULL, fb_map_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (fb_map == MAP_FAILED) {
		fb_map = NULL;
		LOG("no usable screen (%s), and no memory for one: %s", why, strerror(errno));
		return -1;
	}
	fb_bpp = gfx_screen_bits = 8;
	display_init(&display, 8, 0, 0);
	surface_init(&screen, fb_map, w, h, w);
	wm_direct_fb = 1;
	LOG("no usable screen (%s): running on a %dx%d screen in memory; use Remote Access to see it",
	    why, w, h);
	return 0;
}

/* The screen in memory: what has no device behind it (no tty, palette,
 * blanking or depth change). */
static int fb_in_memory(void)
{
	return fb_fd < 0 && fb_map;
}

static void remote_damage(Rect r);
static int energy_level;
void plat_present(Rect r)
{
	if (rect_empty(r))
		return;
	r = rect_isect(r, rect_make(0, 0, screen.w, screen.h));
	remote_damage(r);
	if (!shadow || energy_level == 2) return;
	/* (wm.c takes the screen back before it draws; this catches the rest) */
	wm_direct_stop();
	uint8_t *pix = fb_pixels();
	if (fb_bpp == 16) {
		display_present_rgb555(&screen, wm_rgb16, colors, pix, fb_fix.line_length, r);
		return;
	}
	if (wm_truecolor) {
		for (int y = r.y0; y < r.y1; y++) {
			uint32_t *d = (uint32_t *)(pix + y * fb_fix.line_length);
			const uint8_t *s = shadow + y * screen.w;
			const uint32_t *rgb = wm_rgb ? wm_rgb + y * screen.w : NULL;
			if (!rgb)
				for (int x = r.x0; x < r.x1; x++) d[x] = colors[s[x]];
			else
				for (int x = r.x0; x < r.x1; x++)
					d[x] = s[x] == WM_DIRECT && rgb[x] ? rgb[x] & 0xffffff : colors[s[x]];
		}
		return;
	}
	display_present(&display, &screen, pix, fb_fix.line_length, r);
}

/* --------------------------------------------------------------- input */

static int test_bit(const unsigned long *bits, int bit)
{
	return (bits[bit / (8 * sizeof(long))] >> (bit % (8 * sizeof(long)))) & 1;
}

static void input_init(void)
{
	DIR *d = opendir("/dev/input");
	struct dirent *de;
	if (!d)
		return;
	while ((de = readdir(d)) && ninputs < MAX_INPUTS) {
		if (strncmp(de->d_name, "event", 5))
			continue;
		char path[64], name[64] = "?";
		snprintf(path, sizeof path, "/dev/input/%.40s", de->d_name);
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd < 0)
			continue;
		unsigned long ev[(EV_MAX + 8 * sizeof(long)) / (8 * sizeof(long))] = { 0 };
		ioctl(fd, EVIOCGBIT(0, sizeof ev), ev);
		if (!test_bit(ev, EV_KEY) && !test_bit(ev, EV_REL)) {
			close(fd);
			continue;
		}
		ioctl(fd, EVIOCGNAME(sizeof name), name);
		if (ioctl(fd, EVIOCGRAB, 1) < 0) {
			LOG("warning: cannot grab %s", path);
			input_shared = 1;
		}
		LOG("input %s (%s)", path, name);
		if (test_bit(ev, EV_REL))
			mouse_fds[nmice++] = (struct pollfd){ fd, POLLIN, 0 };
		/* Time clicks at the input device, even when a repaint delayed poll. */
		int clock_id = CLOCK_MONOTONIC;
		inputs[ninputs++] = (Input){ .fd=fd, .monotonic=ioctl(fd, EVIOCSCLOCKID, &clock_id) == 0 };
	}
	closedir(d);
}

/* During painting only test readiness. Dispatching a button there could
 * destroy the window whose pixels are still being copied. */
int plat_mouse_pending(void)
{
	if (nmice && poll(mouse_fds, nmice, 0) > 0)
		for (int i = 0; i < nmice; i++)
			if (mouse_fds[i].revents & POLLIN) return 1;
	return 0;
}

static int sound_priority_switch(void)
{
	return !getenv("DESK_NO_SOUND_PRIORITY") && access("/etc/desk/no-sound-priority", F_OK) != 0;
}

/* Keep the code that draws the screen in memory, within a budget (pin.h).
 * DESK_NO_PIN or /etc/desk/no-pin leaves it all to the kernel. */
extern void desk_pin_text_begin(void), desk_pin_text_end(void);
extern const char desk_pin_data_begin[], desk_pin_data_end[];
static long meminfo_kb(const char *key);
static void pin_hot(void)
{
	if (getenv("DESK_NO_PIN") || access("/etc/desk/no-pin", F_OK) == 0) {
		LOG("pin: off");
		return;
	}
	long total = meminfo_kb("MemTotal"), page = sysconf(_SC_PAGESIZE);
	size_t budget = pin_budget(total);
	if (page <= 0) budget = 0;
	struct pin_range part[2];
	part[0] = pin_pages((uintptr_t)desk_pin_text_begin, (uintptr_t)desk_pin_text_end, page, budget);
	part[1] = pin_pages((uintptr_t)desk_pin_data_begin, (uintptr_t)desk_pin_data_end, page,
	                    budget - part[0].len);
	for (int i = 0; i < 2; i++)
		if (part[i].len && mlock((void *)part[i].start, part[i].len)) {
			LOG("pin: %s: %s", i ? "tables" : "code", strerror(errno));
			part[i].len = 0;
		}
	LOG("pin: %lu K of code and %lu K of tables kept in memory (budget %lu K of %ld K)",
	    (unsigned long)part[0].len / 1024, (unsigned long)part[1].len / 1024,
	    (unsigned long)budget / 1024, total);
}

/* What a change of the front window read back from the disk: a way to see
 * whether the pin holds the right pages. With DESK_PIN_TRACE or
 * /etc/desk/pin-trace, desk notes which pages of its own program file
 * are in memory (mincore(); the answer is the same for every process
 * that runs the file, so the Finder's misses show too) when a key or the
 * mouse arrives, before acting on it and at most once a second. Three
 * seconds after the front window changes it logs the pages that came in
 * since the last note, as offsets into the file's image and page counts.
 * mincore() looks every page up in the page cache: a note or a report
 * of the 380 pages costs 0.15 to 0.3 s on a 16 MHz 68030, which is why
 * this is a diagnostic with a switch of its own (the session starts
 * desk with -v) and not the way desk chooses what to lock. A miss brings its neighbours along (the kernel reads up to 32
 * pages around it), so one line is one miss or a few. */
extern char __executable_start[], _edata[];
static struct {
	int on, pending, front;
	uint32_t noted, due;
	unsigned char *seen, *now;
	size_t pages, page;
	uintptr_t base;
	long majflt;
} pin_trace;

static long major_faults(void)
{
	struct rusage ru;
	return getrusage(RUSAGE_SELF, &ru) ? 0 : ru.ru_majflt;
}

/* mincore() refuses a range with a hole (between the program's code and
 * its data): halve it until the hole is alone, and call that page absent. */
static void pin_resident(uintptr_t base, size_t pages, unsigned char *vec)
{
	if (!pages || !mincore((void *)base, pages * pin_trace.page, vec)) return;
	if (pages == 1) {
		vec[0] = 0;
		return;
	}
	size_t half = pages / 2;
	pin_resident(base, half, vec);
	pin_resident(base + half * pin_trace.page, pages - half, vec + half);
}

static void pin_trace_tick(int input)
{
	if (!pin_trace.on) return;
	uint32_t now = now_ms();
	Win *f = wm_front();
	int front = f ? f->id : 0;
	if (!pin_trace.seen) {
		long page = sysconf(_SC_PAGESIZE);
		if (page <= 0) { pin_trace.on = 0; return; }
		pin_trace.page = page;
		pin_trace.base = (uintptr_t)__executable_start & ~(uintptr_t)(page - 1);
		pin_trace.pages = ((uintptr_t)_edata - pin_trace.base + page - 1) / page;
		pin_trace.seen = malloc(2 * pin_trace.pages);
		if (!pin_trace.seen) { pin_trace.on = 0; return; }
		pin_trace.now = pin_trace.seen + pin_trace.pages;
		pin_trace.front = front;
		pin_trace.noted = now - 1000;
		input = 1;
	}
	if (pin_trace.pending) {
		if ((int32_t)(now - pin_trace.due) < 0) return;
		pin_trace.pending = 0;
		pin_trace.front = front;
		pin_resident(pin_trace.base, pin_trace.pages, pin_trace.now);
		int in = 0, lines = 0;
		for (size_t i = 0; i < pin_trace.pages; i++)
			in += (pin_trace.now[i] & 1) && !(pin_trace.seen[i] & 1);
		LOG("pin trace: front window changed: %d of %lu pages read back, %ld major faults in desk",
		    in, (unsigned long)pin_trace.pages, major_faults() - pin_trace.majflt);
		for (size_t i = 0; i < pin_trace.pages && lines < 40; i++) {
			if (!(pin_trace.now[i] & 1) || (pin_trace.seen[i] & 1)) continue;
			size_t j = i;
			while (j < pin_trace.pages && (pin_trace.now[j] & 1) && !(pin_trace.seen[j] & 1)) j++;
			LOG("pin trace:   +%#lx, %lu pages", (unsigned long)(i * pin_trace.page), (unsigned long)(j - i));
			lines++;
			i = j;
		}
		input = 1;
	}
	if (front != pin_trace.front) {
		/* The change has been painted already: the note from before it
		 * is the one to compare with. */
		pin_trace.pending = 1;
		pin_trace.due = now + 3000;
		return;
	}
	if (input && (uint32_t)(now - pin_trace.noted) >= 1000) {
		pin_trace.noted = now;
		pin_trace.majflt = major_faults();
		pin_resident(pin_trace.base, pin_trace.pages, pin_trace.seen);
	}
}

/* Quiet front Mac (wm.c). Read at startup and again, at most once a
 * second, when a Mac reports that it is busy, so a test can turn it off
 * and on between two runs without restarting desk. */
static int quiet_front_switch(void)
{
	return !getenv("DESK_NO_QUIET_FRONT") && access("/etc/desk/no-quiet-front", F_OK) != 0;
}

/* Unattended display share and write-only copies (wm.c, docs/desktop.md),
 * read at the same times as the quiet front switch. DESK_DISPLAY_SHARE
 * sets the share in percent (0 or 100: off); /etc/desk/no-display-share
 * and /etc/desk/no-write-only turn them off. */
static void display_switches(void)
{
	const char *e = getenv("DESK_DISPLAY_SHARE");
	int share = e && *e ? atoi(e) : WM_DISPLAY_SHARE;
	if (share < 0 || share > 100) share = WM_DISPLAY_SHARE;
	if (access("/etc/desk/no-display-share", F_OK) == 0) share = 0;
	int write_only = !getenv("DESK_NO_WRITE_ONLY") && access("/etc/desk/no-write-only", F_OK) != 0;
	static int logged;
	if (!logged || share != wm_display_share || write_only != wm_write_only)
		LOG("display: unattended share %d%%, write-only copies %s", share, write_only ? "on" : "off");
	logged = 1;
	wm_display_share = share;
	wm_write_only = write_only;
}

static void input_priority_apply(void);

static void input_priority_init(void)
{
	input_priority_apply();
	errno = 0;
	int nice = getpriority(PRIO_PROCESS, 0);
	desk_held_nice = nice == -1 && errno ? 0 : nice;
	if (desk_held_nice > DESK_NICE)
		LOG("desktop at nice %d, not %d: the sound priority ladder stays off", desk_held_nice, DESK_NICE);
}

static void input_priority_apply(void)
{
	desktop_nice = desk_nice(sound_priority_switch());
	if (sched_getscheduler(0) != SCHED_OTHER || getpriority(PRIO_PROCESS, 0) != 0) return;
	/* A short fair-scheduler slice helps a newly awakened input loop run
	 * ahead of a CPU-bound task. Never pass the boost to session apps. */
#if defined(SCHED_FLAG_RESET_ON_FORK) && defined(SYS_sched_setattr)
	struct sched_attr attr = {
		.size = sizeof attr, .sched_policy = SCHED_OTHER,
		.sched_flags = SCHED_FLAG_RESET_ON_FORK, .sched_nice = desktop_nice,
		.sched_runtime = 200000
	};
	if (!sched_setattr(0, &attr, 0)) {
		can_boost = 1;
		return;
	}
#endif
	struct sched_param normal = {0};
	if (sched_setscheduler(0, SCHED_OTHER | SCHED_RESET_ON_FORK, &normal) < 0 ||
	    setpriority(PRIO_PROCESS, 0, desktop_nice) < 0)
		LOG("desktop priority unchanged: %s", strerror(errno));
	else can_boost = 1;
}

static void mouse_priority(uint32_t now)
{
	if (!can_boost) return;
	boost_until = now + POINTER_BURST_MS;
	if (boosted) return;
	if (!setpriority(PRIO_PROCESS, 0, POINTER_NICE)) boosted = 1;
	else can_boost = 0;
}

static int input_timeout(uint32_t now, int timeout)
{
	if (!boosted) return timeout;
	int left = (int32_t)(boost_until - now);
	if (left > 0) return timeout < 0 || left < timeout ? left : timeout;
	if (setpriority(PRIO_PROCESS, 0, desktop_nice) < 0) {
		LOG("cannot restore desktop priority: %s", strerror(errno));
		can_boost = 0;
	}
	boosted = 0;
	return timeout;
}

/* US layout, enough for text clients; raw (Mac) windows use the codes */
static int key_char(int code, int shift)
{
	static const char *lower = "\0\0331234567890-=\b\tqwertyuiop[]\n\0asdfghjkl;'`\0\\zxcvbnm,./\0*\0 ";
	static const char *upper = "\0\033!@#$%^&*()_+\b\tQWERTYUIOP{}\n\0ASDFGHJKL:\"~\0|ZXCVBNM<>?\0*\0 ";
	if (code >= 0 && code <= KEY_SPACE)
		return (unsigned char)(shift ? upper : lower)[code];
	/* ADB Clear is reported as Num Lock. The Apple keypad always types
	 * digits, including with Shift held. Multiply is in the table above. */
	switch (code) {
	case KEY_KP0: return '0';
	case KEY_KP1: return '1';
	case KEY_KP2: return '2';
	case KEY_KP3: return '3';
	case KEY_KP4: return '4';
	case KEY_KP5: return '5';
	case KEY_KP6: return '6';
	case KEY_KP7: return '7';
	case KEY_KP8: return '8';
	case KEY_KP9: return '9';
	case KEY_KPPLUS: return '+';
	case KEY_KPMINUS: return '-';
	case KEY_KPSLASH: return '/';
	case KEY_KPEQUAL: return '=';
	case KEY_KPDOT: return '.';
	case KEY_KPCOMMA: return ',';
	case KEY_KPENTER: return '\n';
	default: return 0;
	}
}

static int users_active(void);
static void user_input(int code, int ch);
enum { USER_RELEASE = -1 };	/* user_input: the mouse button went up */

static int session_admin(void);
#include "remote.h"
static void remote_damage(Rect r)
{
	if (viewer >= 0) rf.dirty = rect_union(rf.dirty,r);
}

/* The input hint (input_hint.h, docs/desktop.md "Input hint"): a file
 * "input" beside desk's socket, /run/desk/input, from the first keyboard
 * or mouse event until DESK_INPUT_HOLD_MS (0 to 10000, default 2000)
 * after the last. deskindex reads no folders and bluescsi-wifi polls
 * at its quiet rate while it is there. Off with /etc/desk/no-input-hint
 * or DESK_NO_INPUT_HINT (looked at when desk starts). */
#include "input_hint.h"
static char input_hint_path[sizeof ((struct sockaddr_un *)0)->sun_path];
static struct input_hint input_hint;
static int input_hint_on = -1, input_hold_ms = INPUT_HINT_HOLD;
static uint32_t input_hint_bursts;
static int input_hint_enabled(void)
{
	if (input_hint_on >= 0) return input_hint_on;
	input_hint_on = !getenv("DESK_NO_INPUT_HINT") && access("/etc/desk/no-input-hint", F_OK) != 0;
	const char *slash = strrchr(sock_path, '/');
	int len = slash ? (int)(slash - sock_path) : 0;
	if (!slash || len + 7 > (int)sizeof input_hint_path) input_hint_on = 0;
	else snprintf(input_hint_path, sizeof input_hint_path, "%.*s/input", len, sock_path);
	if (input_hint_path[0]) unlink(input_hint_path);
	const char *s = getenv("DESK_INPUT_HOLD_MS");
	long hold = s ? strtol(s, NULL, 10) : INPUT_HINT_HOLD;
	input_hold_ms = hold >= 0 && hold <= 10000 ? (int)hold : INPUT_HINT_HOLD;
	LOG("input hint %s, hold %d ms", input_hint_on ? input_hint_path : "off", input_hold_ms);
	return input_hint_on;
}
static void input_hint_note(uint32_t now)
{
	if (!input_hint_enabled() || !input_hint_event(&input_hint, now)) return;
	input_hint_bursts++;
	int fd = open(input_hint_path, O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW, 0644);
	if (fd >= 0) close(fd);
	else LOG("input hint %s: %s", input_hint_path, strerror(errno));
}
static void update_input_hint(int quitting)
{
	if (!input_hint_enabled() || !input_hint.shown) return;
	if (quitting) input_hint.shown = 0;
	else if (!input_hint_expired(&input_hint, now_ms(), input_hold_ms)) return;
	unlink(input_hint_path);
}

static void handle_input(Input *in)
{
	struct input_event ev[64];
	ssize_t n = read(in->fd, ev, sizeof ev);
	if (n <= 0)
		return;
	input_hint_note(now_ms());
	WmMotion motion = {0};
	uint32_t read_ms = now_ms(), now = read_ms;
	for (int i = 0; i < (int)(n / sizeof ev[0]); i++) {
		struct input_event *e = &ev[i];
		if (in->monotonic)
			now = e->input_event_sec * 1000u + e->input_event_usec / 1000;
		if (e->type == EV_REL && e->code == REL_X) { in->dx += e->value; continue; }
		if (e->type == EV_REL && e->code == REL_Y) { in->dy += e->value; continue; }
		if (e->type == EV_SYN && e->code == SYN_DROPPED) {
			in->dx = in->dy = 0;
			continue;
		}
		int report = e->type == EV_SYN && e->code == SYN_REPORT;
		int wheel = e->type == EV_REL && e->code == REL_WHEEL && e->value;
		if (!report && !wheel && e->type != EV_KEY) continue;
		if (in->dx || in->dy) {
			mouse_priority(read_ms);
			if (in->monotonic && (int32_t)(read_ms - now) >= 0) {
				uint32_t lag = read_ms - now;
				pointer_lag.samples++;
				pointer_lag.over17 += lag >= 17;
				pointer_lag.over50 += lag >= 50;
				if (lag > pointer_lag.peak) pointer_lag.peak = lag;
			}
			wm_motion_report(&motion, prefs_accel(in->dx, &in->rem_x), prefs_accel(in->dy, &in->rem_y), now);
			in->dx = in->dy = 0;
		}
		if (report) continue;
		wm_motion_flush(&motion);
		if (wheel) {
			if (!users_active()) wm_scroll(e->value < -32 ? 32 : e->value > 32 ? -32 : -e->value, now);
		} else {
			if (e->code == BTN_LEFT || e->code == BTN_RIGHT || e->code == BTN_MIDDLE) {
				if (users_active()) {
					if (e->code == BTN_LEFT) user_input(e->value ? BTN_LEFT : USER_RELEASE, 0);
					continue;
				}
				int b = e->code == BTN_LEFT ? 0 : e->code == BTN_RIGHT ? 1 : 2;
				VLOG("button %d %s at %d,%d", b, e->value ? "down" : "up", wm_ptr_x, wm_ptr_y);
				wm_button(b, e->value, now);
				continue;
			}
			int bit = 0;
			switch (e->code) {
			case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: bit = DESK_MOD_SHIFT; break;
			case KEY_LEFTCTRL: case KEY_RIGHTCTRL: bit = DESK_MOD_CTRL; break;
			case KEY_LEFTALT: case KEY_RIGHTALT: bit = DESK_MOD_ALT; break;
			case KEY_LEFTMETA: case KEY_RIGHTMETA: bit = DESK_MOD_META; break;
			}
			if (bit) {
				if (e->value) mods |= bit; else mods &= ~bit;
			}
			/* Keyboard panel: Delay until repeat Off. */
			if (e->value == 2 && !desk_prefs.v[P_REPEAT_DELAY] && desk_prefs.h.type) continue;
			int ch = e->value ? key_char(e->code, mods & DESK_MOD_SHIFT) : 0;
			if (users_active()) {
				if (!input_shared && (e->value == 1 || (e->value == 2 && e->code == KEY_BACKSPACE)))
					user_input(e->code, ch);
				continue;
			}
			wm_key(e->code, e->value, ch, mods, now);
		}
	}
	wm_motion_flush(&motion);
}

/* ------------------------------------------------------------- clients */

static int send_msg(Client *c, void *msg, int len, int fd)
{
	struct iovec iov = { msg, len };
	struct msghdr mh = { 0 };
	char cbuf[CMSG_SPACE(sizeof(int))];
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	if (fd >= 0) {
		memset(cbuf, 0, sizeof cbuf);
		mh.msg_control = cbuf;
		mh.msg_controllen = sizeof cbuf;
		struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
		cm->cmsg_level = SOL_SOCKET;
		cm->cmsg_type = SCM_RIGHTS;
		cm->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(cm), &fd, sizeof(int));
	}
	if (sendmsg(c->fd, &mh, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
		if (errno == EAGAIN)
			c->dropped++;
		return -1;
	}
	return 0;
}

/* ------------------------------------------------------ direct drawing */

/* docs/desktop.md "Direct drawing": the frame buffer goes to a full-screen
 * Mac whose screen has exactly its format, so QuickDraw draws on the
 * display with no copying. 8 bits: the indexed frame buffer the desktop
 * draws on itself, with the Mac's colours the desktop's (identity
 * palette). 1 bit: black is 1, as on the Mac. The pixels must start on a
 * page: a Mac keeps its screen's address. */
/* A 1-bit screen may start inside its page: the client's shadow screen
 * starts at the same place in its own (DESK_WINDOW fb_page_offset). The
 * 8-bit window buffer is the memfd's pages, so there it must be 0. */
static unsigned direct_page_offset(void)
{
	return fb_fd >= 0 && fb_bpp == 1 ? fb_fix.smem_start & 4095 : 0;
}

static int direct_fb_ok(void)
{
	/* A Mac maps the frame buffer from its start: no panning offset */
	if (fb_fd < 0 || display.console || fb_offset)
		return 0;
	if (fb_bpp == 8)
		return !(fb_fix.smem_start & 4095) && wm_direct_fb && !display.gray &&
		       fb_fix.visual == FB_VISUAL_PSEUDOCOLOR;
	/* The Mac's 1 bits are black: MONO01 (MONO10 is the reverse) */
	return fb_bpp == 1 && fb_fix.visual == FB_VISUAL_MONO01;
}

int plat_direct_capable(const Win *w)
{
	const Client *c = w->cl;
	return direct_fb_ok() && c && c->mac && c->fd >= 0 && viewer < 0 && !energy_level &&
	       w->bw == screen.w && w->bh == screen.h &&
	       (fb_bpp != 8 || w->stride == (int)fb_fix.line_length);
}

int plat_direct_offer(Win *w)
{
	static uint32_t serial;
	Client *c = w->cl;
	int p[2];
	if (!c || pipe2(p, O_CLOEXEC) < 0)
		return -1;
	struct desk_direct m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_DIRECT;
	m.h.len = sizeof m;
	m.h.win = w->id;
	m.on = 1;
	m.bpp = fb_bpp;
	m.stride = fb_fix.line_length;
	m.w = screen.w;
	m.h_ = screen.h;
	m.offset = direct_page_offset();
	m.serial = ++serial;
	int fds[2] = { fb_fd, p[1] };
	struct iovec iov = { &m, sizeof m };
	struct msghdr mh = { 0 };
	char cbuf[CMSG_SPACE(sizeof fds)];
	memset(cbuf, 0, sizeof cbuf);
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof cbuf;
	struct cmsghdr *cm = CMSG_FIRSTHDR(&mh);
	cm->cmsg_level = SOL_SOCKET;
	cm->cmsg_type = SCM_RIGHTS;
	cm->cmsg_len = CMSG_LEN(sizeof fds);
	memcpy(CMSG_DATA(cm), fds, sizeof fds);
	int ok = sendmsg(c->fd, &mh, MSG_DONTWAIT | MSG_NOSIGNAL) == (ssize_t)sizeof m;
	close(p[1]);
	if (!ok) {
		close(p[0]);
		return -1;
	}
	w->direct_fd = p[0];
	if (w->direct_grants < 3)
		LOG("direct drawing offered to %s (pid %d): %d bpp, %u bytes/row",
		    c->name, (int)c->pid, fb_bpp, fb_fix.line_length);
	return 0;
}

/* The client closes the pipe once it draws into its own buffer again (or
 * dies). Wait at most 300 ms: a Mac thread that is stopped cannot answer,
 * and the desktop must not hang on it. */
void plat_direct_revoke(Win *w)
{
	if (w->direct_fd < 0) return;
	Client *c = w->cl;
	if (c && c->fd >= 0) {
		struct desk_direct m;
		memset(&m, 0, sizeof m);
		m.h.type = DESK_DIRECT;
		m.h.len = sizeof m;
		m.h.win = w->id;
		send_msg(c, &m, sizeof m, -1);
	}
	uint32_t t0 = plat_now_ms();
	int done = 0;
	for (;;) {
		int left = 300 - (int)(plat_now_ms() - t0);
		if (left <= 0) break;
		struct pollfd pf = { w->direct_fd, POLLIN, 0 };
		int r = poll(&pf, 1, left);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		char b[16];
		ssize_t n = read(w->direct_fd, b, sizeof b);
		if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) { done = 1; break; }
	}
	if (!done)
		LOG("direct drawing: window %d did not give the screen back within 300 ms", w->id);
	else if (w->direct_revokes <= 3)
		LOG("direct drawing: window %d gave the screen back in %u ms", w->id,
		    (unsigned)(plat_now_ms() - t0));
	if (w->direct_clut)
		set_palette(NULL);	/* wm.c repaints the window through its table */
	/* A 1-bit screen: until the Mac's window catches up, the desktop's
	 * own copy of the screen is older than what the Mac drew. Read the
	 * frame buffer back, so that anything presented meanwhile is current. */
	if (fb_bpp == 1 && shadow && fb_map) {
		const uint8_t *pix = fb_pixels();
		for (int y = 0; y < screen.h; y++) {
			const uint8_t *row = pix + (size_t)y * fb_fix.line_length;
			uint8_t *d = shadow + (size_t)y * screen.w;
			for (int x = 0; x < screen.w; x++)
				d[x] = row[x >> 3] & (0x80 >> (x & 7)) ? C_BLACK : C_WHITE;
		}
	}
	close(w->direct_fd);
	w->direct_fd = -1;
}

static void send_error(Client *c, int code, const char *msg)
{
	struct desk_error e;
	memset(&e, 0, sizeof e);
	e.h.type = DESK_ERROR;
	e.h.len = sizeof e;
	e.code = code;
	snprintf(e.msg, sizeof e.msg, "%s", msg);
	send_msg(c, &e, sizeof e, -1);
}

/* Send the clipboard to W's client if it wants it and does not have it */
static void clip_offer(Win *w)
{
	Client *c = w->cl;
	if (!c || !clip_activate(&c->clip))
		return;
	size_t len;
	const struct desk_clip *m = clip_message(&len);
	struct desk_clip h = *m;
	h.h.win = w->id;
	struct iovec iov[2] = { { &h, sizeof h }, { (uint8_t *)m + sizeof h, len - sizeof h } };
	struct msghdr mh = { .msg_iov = iov, .msg_iovlen = 2 };
	if (sendmsg(c->fd, &mh, MSG_DONTWAIT | MSG_NOSIGNAL) < 0) {
		clip_unsent(&c->clip);
		c->dropped++;
		LOG("could not send the clipboard to %s (pid %d): %s", c->name, c->pid, strerror(errno));
	} else
		VLOG("clipboard %u (%u bytes) sent to %s (pid %d)", m->gen, (unsigned)len, c->name, c->pid);
}

/* The launcher chooses a snapshot cache before connecting to desk.
 * DESK_WELCOME and the snapshot geometry check remain authoritative. */
static int session_admin(void);
static void set_depth(unsigned override)
{
	depth_override = override;
	mac_depth = override ? override : box_screen_depth();
	if (strcmp(sock_path, DESK_SOCKET_DEFAULT)) return;
	int fd = open("/run/desk/depth.tmp", O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) { LOG("cannot record desktop depth: %s", strerror(errno)); return; }
	int ok = dprintf(fd, "%u\n", mac_depth) > 0;
	if (close(fd) || !ok || rename("/run/desk/depth.tmp", "/run/desk/depth"))
		LOG("cannot publish desktop depth: %s", strerror(errno));
}

/* ------------------------------------------- the real screen's depth */

/* Displays > Screen (docs/desktop.md, "Screen depth"): the depths the card
 * can show and how each is reached. Live: the frame buffer driver changes
 * depth (kernel patch 0222, the ColorBoard 264 at 1-8 bpp) and the desktop
 * redraws at once. Next start: the mode byte in the card's slot PRAM,
 * which the card's primary init reads before Mac OS starts. Found once,
 * when Displays first opens, while the screen is still at the depth Mac
 * OS left: the PRAM byte is recognised by holding that depth's mode. */
static void power(int cmd);
static struct {
	int probed, slot;
	int live[33];		/* by bpp */
	CardModes card;
	int pram_at;		/* PRAM offset of the mode byte, -1 if none */
	int pram_mode;		/* what that byte holds now */
	int boot_bpp, next_bpp;	/* next_bpp: saved for the next start */
	const char *why;	/* why there is no choice */
	int bpps[6], n;		/* the choices, in Monitors' order */
	char labels[6][40];
	const char *items[6];
} scr = { .pram_at = -1 };

static int screen_bpp(void) { return fb_bpp == 24 ? 32 : fb_bpp; }

static int read_file(const char *path, uint8_t *buf, size_t max)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) return -1;
	size_t n = 0;
	for (ssize_t r; n < max && (r = read(fd, buf + n, max - n)) != 0; ) {
		if (r < 0 && errno == EINTR) continue;
		if (r < 0) { close(fd); return -1; }
		n += r;
	}
	close(fd);
	return n;
}

static void screen_choices(void)
{
	static const int order[] = {1, 2, 4, 8, 16, 32};
	scr.n = 0;
	for (int i = 0; i < 6; i++) {
		int b = order[i], cur = b == screen_bpp();
		int live = scr.live[b] && fb_bpp <= 8;
		int later = scr.pram_at >= 0 && screenmode_by_bpp(&scr.card, b);
		if (!cur && !live && !later) continue;
		snprintf(scr.labels[scr.n], sizeof scr.labels[0], "%s%s", screenmode_name(b),
			 !cur && !live ? " (after restart)" : "");
		scr.items[scr.n] = scr.labels[scr.n];
		scr.bpps[scr.n++] = b;
	}
}

static void screen_probe(void)
{
	if (scr.probed) { screen_choices(); return; }
	scr.probed = 1;
	scr.boot_bpp = screen_bpp();
	scr.why = fb_in_memory() ? "No monitor: a screen in memory, for Remote Access." :
		  "Set in Mac OS (Monitors) before Linux starts.";
	if (fb_fd < 0 || display.console || fb_offset) { screen_choices(); return; }
	/* Live: ask the driver without changing anything (FB_ACTIVATE_TEST).
	 * A driver that cannot change depth hands back its own. */
	for (int b = 1; b <= 8 && fb_bpp <= 8; b <<= 1) {
		struct fb_var_screeninfo v = fb_var;
		v.bits_per_pixel = b;
		v.activate = FB_ACTIVATE_TEST;
		scr.live[b] = b == fb_bpp || (!ioctl(fb_fd, FBIOPUT_VSCREENINFO, &v) && v.bits_per_pixel == (unsigned)b);
	}
	/* Next start: the card's ROM modes and its byte in slot PRAM */
	scr.slot = screenmode_slot(fb_fix.smem_start);
	if (scr.slot) {
		char path[64];
		snprintf(path, sizeof path, "/sys/bus/nubus/devices/slot.%X/rom", scr.slot);
		enum { ROM_MAX = 1 << 20 };
		uint8_t *rom = malloc(ROM_MAX), pram[SCREENMODE_PRAM];
		int n = rom ? read_file(path, rom, ROM_MAX) : -1;
		const ScreenMode *cur = NULL;
		if (n > 0 && !screenmode_parse_rom(rom, n, fb_var.xres, fb_var.yres, &scr.card))
			cur = screenmode_by_bpp(&scr.card, screen_bpp());
		free(rom);
		if (!cur)
			LOG("screen: slot %X: no ROM modes for %dx%d at %d bpp (%s, %d bytes read)", scr.slot, fb_var.xres,
			    fb_var.yres, screen_bpp(), n < 0 ? strerror(errno) : "not in the ROM", n);
		else if (read_file("/dev/nvram", pram, sizeof pram) != SCREENMODE_PRAM)
			LOG("screen: cannot read /dev/nvram: %s", strerror(errno));
		else if ((scr.pram_at = screenmode_find_pram(pram, scr.slot, scr.card.board_id, cur->id)) < 0)
			LOG("screen: slot %X: no slot PRAM byte holds mode 0x%02x (board ID 0x%04x); the next start's depth stays Mac OS's",
			    scr.slot, cur->id, scr.card.board_id);
		else {
			scr.pram_mode = cur->id;
			LOG("screen: slot %X: mode 0x%02x (%d bpp) in PRAM at 0x%02x; %d modes in the ROM",
			    scr.slot, cur->id, cur->bpp, scr.pram_at, scr.card.n);
		}
	}
	int live = 0;
	for (int b = 1; b <= 8; b <<= 1) live += scr.live[b] && b != fb_bpp;
	LOG("screen: %d bpp; %d other depths now, %s at the next start", fb_bpp, live,
	    scr.pram_at >= 0 ? "the ROM's modes" : "none");
	screen_choices();
}

/* Write mode ID into the slot PRAM byte, after checking that the byte still
 * holds what the panel last saw there; read all of PRAM back. */
static int screen_pram(int id)
{
	if (scr.pram_at < 0) return -1;
	if (id == scr.pram_mode) return 0;
	uint8_t old[SCREENMODE_PRAM], check[SCREENMODE_PRAM];
	int fd = open("/dev/nvram", O_RDWR | O_EXCL | O_CLOEXEC | O_NOFOLLOW), ok = 0;
	if (fd < 0) { LOG("screen: /dev/nvram: %s", strerror(errno)); return -1; }
	if (pread(fd, old, sizeof old, 0) == (ssize_t)sizeof old &&
	    screenmode_find_pram(old, scr.slot, scr.card.board_id, scr.pram_mode) == scr.pram_at) {
		uint8_t b = id;
		ok = pwrite(fd, &b, 1, scr.pram_at) == 1 && pread(fd, check, sizeof check, 0) == (ssize_t)sizeof check;
		old[scr.pram_at] = id;
		if (ok && memcmp(old, check, sizeof old)) {
			b = scr.pram_mode;
			if (pwrite(fd, &b, 1, scr.pram_at) != 1) LOG("screen: could not put PRAM byte 0x%02x back", scr.pram_at);
			ok = 0;
		}
	} else
		LOG("screen: slot PRAM changed since Displays read it; not writing");
	close(fd);
	if (!ok) { LOG("screen: could not save mode 0x%02x in PRAM", id); return -1; }
	LOG("screen: PRAM 0x%02x: mode 0x%02x -> 0x%02x", scr.pram_at, scr.pram_mode, id);
	scr.pram_mode = id;
	return 0;
}

/* Change the frame buffer's depth between indexed depths and redraw. The
 * desktop draws in its 8-bit palette's numbers either way: on the frame
 * buffer itself at 8-bit colour, in the shadow otherwise (fb_init). */
static int screen_switch(int bpp)
{
	if (fb_bpp > 8 || bpp > 8 || !scr.live[bpp]) return -1;
	int w = fb_var.xres, h = fb_var.yres, was_direct = !shadow;
	uint8_t *keep = NULL;
	if (was_direct && !(keep = malloc((size_t)w * h))) return -1;
	wm_direct_stop();
	if (keep)
		for (int y = 0; y < h; y++)
			memcpy(keep + (size_t)y * w, fb_pixels() + (size_t)y * fb_fix.line_length, w);
	struct fb_var_screeninfo v = fb_var, nv;
	struct fb_fix_screeninfo nf;
	v.bits_per_pixel = bpp;
	v.activate = FB_ACTIVATE_NOW;
	if (ioctl(fb_fd, FBIOPUT_VSCREENINFO, &v) < 0 || ioctl(fb_fd, FBIOGET_VSCREENINFO, &nv) < 0 ||
	    ioctl(fb_fd, FBIOGET_FSCREENINFO, &nf) < 0 || nv.bits_per_pixel != (unsigned)bpp ||
	    nv.xres != fb_var.xres || nv.yres != fb_var.yres ||
	    nf.line_length < (unsigned)(w * bpp + 7) / 8 ||
	    (size_t)nf.line_length * h > fb_map_len - (fb_fix.smem_start & 4095) ||
	    nf.smem_start != fb_fix.smem_start) {
		LOG("screen: %d bpp refused (%s)", bpp, strerror(errno));
		v = fb_var;
		v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
		ioctl(fb_fd, FBIOPUT_VSCREENINFO, &v);
		free(keep);
		wm_redraw_all();
		return -1;
	}
	int old = fb_bpp;
	fb_var = nv;
	fb_fix = nf;
	fb_bpp = gfx_screen_bits = bpp;
	const char *gray = getenv("DESK_GRAYSCALE");
	display_init(&display, bpp, nv.grayscale == 1 || (gray && !strcmp(gray, "1")), nf.visual == FB_VISUAL_MONO10);
	int direct = bpp == 8 && !display.gray;
	if (direct && shadow) {
		uint8_t *pix = fb_pixels();
		for (int y = 0; y < h; y++)
			memcpy(pix + (size_t)y * fb_fix.line_length, shadow + (size_t)y * w, w);
		free(shadow);
		shadow = NULL;
		surface_init(&screen, pix, w, h, fb_fix.line_length);
		wm_direct_fb = 1;
	} else if (!direct && !shadow) {
		shadow = keep;
		keep = NULL;
		surface_init(&screen, shadow, w, h, w);
		wm_direct_fb = 0;
	}
	free(keep);
	set_palette(NULL);
	/* box_screen_depth() follows gfx_screen_bits: new Macs, and the
	 * launcher's choice of snapshot cache, see the new screen */
	set_depth(depth_override);
	wm_redraw_all();
	LOG("screen: %d -> %d bpp, %u bytes/row, visual %u", old, bpp, fb_fix.line_length, fb_fix.visual);
	return 0;
}

static void screen_choose(int bpp)
{
	if (!session_admin()) return;
	const ScreenMode *m = screenmode_by_bpp(&scr.card, bpp);
	if (bpp == screen_bpp()) {
		/* back to the depth the screen has: nothing to do at restart */
		if (scr.next_bpp && m && !screen_pram(m->id)) scr.next_bpp = 0;
		return;
	}
	if (scr.live[bpp] && fb_bpp <= 8) {
		if (screen_switch(bpp)) {
			wm_note("Displays", "The screen could not change to this depth.", 300, 70, -1, -1);
			return;
		}
		/* and the next start too, as Monitors does */
		if (m && !screen_pram(m->id)) scr.next_bpp = 0;
		return;
	}
	if (!m || screen_pram(m->id)) {
		wm_note("Displays", "Cannot save the depth in the card's parameter RAM.", 300, 70, -1, -1);
		return;
	}
	scr.next_bpp = bpp;
}

/* ------------------------------------------------------------ Displays */

static Win *display_win;
static UiState display_ui;
static int collect_pages(Win *w, uint32_t *bits);
enum { DISPLAY_W = 312, SCREEN_DY = 96, DISPLAY_H = 236 + SCREEN_DY, SCREEN_POPUP = 6, SCREEN_RESTART = 7 };
static UiControl depths[7];
static int ndepths;
static void display_controls(void)
{
	static const char *labels[] = {"256 colors (8 bit)", "Thousands (16 bit)", "Millions (32 bit)", "Match desktop"};
	int flags = session_admin() ? 0 : UI_DISABLED, dy = SCREEN_DY;
	for (int i = 0; i < 4; i++)
		depths[i] = (UiControl){.id=i+1, .kind=UI_RADIO, .group=1, .label=labels[i],
			.r=rect_make(15, dy+27+i*20, 185, 20), .value=depth_override == (i == 3 ? 0 : 8u << i), .flags=flags};
	depths[4] = (UiControl){.id=5, .kind=UI_CHECK, .label="Use page tracking when available",
		.r=rect_make(15,dy+166,280,20), .value=use_dirty_pages, .flags=flags};
	int sel = 0, shown = scr.next_bpp ? scr.next_bpp : screen_bpp();
	for (int i = 0; i < scr.n; i++)
		if (scr.bpps[i] == shown) sel = i;
	depths[5] = (UiControl){SCREEN_POPUP, UI_POPUP, rect_make(15, 28, 200, 24), .value=sel,
		.flags=scr.n > 1 ? flags : UI_DISABLED, .items=scr.items, .count=scr.n};
	ndepths = 6;
	if (scr.next_bpp)
		depths[ndepths++] = (UiControl){SCREEN_RESTART, UI_BUTTON, rect_make(222, 28, 76, 24), "Restart",
			.flags=flags};
}
static void display_draw(void)
{
	Surface s;
	Win *w = display_win;
	surface_init(&s, w->buf, w->bw, w->bh, w->stride);
	Rect bounds = rect_make(0, 0, w->bw, w->bh);
	int dy = SCREEN_DY;
	gfx_fill(&s, bounds, C_WHITE);
	gfx_text(&s, 14, 20, "Screen", C_BLACK, 1);
	display_controls();
	char line[96];
	if (scr.next_bpp)
		snprintf(line, sizeof line, "%s after you restart.", screenmode_name(scr.next_bpp));
	else if (scr.n > 1) {
		int now = 0, later = 0;
		for (int i = 0; i < scr.n; i++)
			if (scr.bpps[i] == screen_bpp()) continue;
			else if (scr.live[scr.bpps[i]] && fb_bpp <= 8) now++;
			else later++;
		snprintf(line, sizeof line, "%s", !later ? "Changes at once." : !now ? "Changes when you restart." :
			 "Some depths change when you restart.");
	} else
		snprintf(line, sizeof line, "%s", scr.why ? scr.why : "");
	gfx_text(&s, 15, 70, line, C_GRAY5, 0);
	if (scr.pram_at >= 0 && !scr.next_bpp)
		gfx_text(&s, 15, 86, "Mac OS starts at this depth too.", C_GRAY5, 0);
	gfx_hline(&s, 12, 300, dy - 4, C_GRAY3);
	gfx_text(&s, 14, dy+20, "MacBox color depth", C_BLACK, 1);
	ui_draw(&s, &display_ui, depths, ndepths);
	for (int i = 0; i < 6; i++)
		for (int j = 0; j < 6; j++)
			gfx_fill(&s, rect_make(226 + 10*i, dy + 34 + 10*j, 10, 10), 36*j + i*6 + 2);
	gfx_frame(&s, rect_make(225, dy + 33, 62, 62), C_BLACK);
	gfx_hline(&s, 12, 300, dy + 110, C_GRAY3);
	gfx_text(&s, 14, dy + 126, "Applies when you start a Mac or app.", C_BLACK, 0);
	char mode[48];
	if (fb_bpp == 16) strcpy(mode, "Desktop: thousands of colors");
	else if (wm_truecolor) strcpy(mode, "Desktop: millions of colors");
	else if (fb_bpp == 1) strcpy(mode, "Desktop: black and white");
	else snprintf(mode, sizeof mode, "Desktop: %d %s", 1 << fb_bpp, display.gray ? "grays" : "colors");
	gfx_text(&s, 14, dy + 145, mode, C_GRAY5, 0);
	gfx_hline(&s, 12, 300, dy + 157, C_GRAY3);
	gfx_text(&s, 15, dy + 202, "Clear to compare row scanning this session.", C_GRAY5, 0);
	gfx_text(&s, 15, dy + 223, "Control-Command-F for a full-screen Mac.", C_BLACK, 0);
	wm_damage(w, bounds);
}

void box_publish_depth(unsigned depth)
{
	set_depth(depth);
	if (display_win) display_draw();
}

static void display_open(void)
{
	if (display_win) { wm_select(display_win); return; }
	screen_probe();
	enum { W = DISPLAY_W, H = DISPLAY_H };
	uint8_t *buf = calloc(W, H);
	if (!buf) return;
	display_win = wm_create(W, H, (screen.w - W)/2, 40, "Displays", 0, buf, W, NULL, WK_DISPLAY);
	display_ui = (UiState){0};
	if (display_win) display_draw();
	else free(buf);
}

#include "desk_audio.h"

void plat_event(Win *w, struct desk_event *ev)
{
	if (!w->cl) {
		if (w->kind == WK_DOCK) {
			dock_prefs_event(w, ev);
			if (ev->kind != DESK_EV_CLOSE) return;
		}
		if (w->kind == WK_MISSION) {
			mission_event(w, ev);
			if (ev->kind != DESK_EV_CLOSE) return;
		}
		if (w->kind == WK_PREFS) {
			panels_event(w, ev);
			if (ev->kind != DESK_EV_CLOSE) return;
		}
		if (w->kind == WK_AUDIO) sound_event(ev);
		if (w->kind == WK_DISPLAY) {
			if (ev->kind == DESK_EV_CLOSE) display_win = NULL;
			else if (w == display_win) {
				int id = ui_event(&display_ui, depths, ndepths, rect_make(0,0,w->bw,w->bh), ev);
				if (id == 5 && session_admin()) {
					use_dirty_pages = display_ui.value;
					for (int i = 0; i < wm_nwins; i++) {
						Win *a = wm_wins[i];
						if (!(a->flags & DESK_WF_POLL) || !a->cl) continue;
						a->dirty_pages = use_dirty_pages ? collect_pages : NULL;
						a->resume_page = 0;
						a->next_poll = a->next_audit = a->misses = 0;
					}
					LOG("MacBox page tracking %s", use_dirty_pages ? "requested" : "off");
					display_draw();
					wm_redraw_all();
				} else if (id > 0 && id <= 4) {
					unsigned d = id == 4 ? 0 : 8u << (id-1);
					if (!session_admin() || box_set_depth(d))
						wm_note("Displays", "Cannot save the system default. Check admin access and disk.", 300, 70, -1, -1);
					else box_publish_depth(d);
				} else if (id == SCREEN_POPUP && session_admin() && display_ui.value >= 0 &&
					   display_ui.value < scr.n) {
					screen_choose(scr.bpps[display_ui.value]);
					screen_choices();
					if (display_win) display_draw();
				} else if (id == SCREEN_RESTART && session_admin()) {
					power(CMD_RESTART);
				} else if (id) display_draw();
			}
		}
		if (w->kind == WK_BOX) {
			box_event(w, ev);
			if (ev->kind != DESK_EV_CLOSE) return;
		}
		if (w->kind == WK_FILE) {
			fdlg_event(w, ev);
			if (ev->kind != DESK_EV_CLOSE) return;
		}
		if (w->kind == WK_REMOTE) remote_event(ev);
		if (w->kind == WK_TCPIP) tcp_event(w, ev);
		if (ev->kind == DESK_EV_CLOSE) {
			if (w == about_win)
				about_win = NULL;
			if (w == clip_win)
				clip_win = NULL;
			wm_free_server_window(w);
		}
		return;
	}
	/* A Mac waiting in a native Open or Save dialog gets no input: a click
	 * or a key would wait in its event queue and act after the dialog.
	 * Its dialog comes to the front instead. */
	Win *file_dialog = fdlg_for_owner(w);
	if (file_dialog && (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_MOUSE_UP ||
			    ev->kind == DESK_EV_MOUSE_MOVE || ev->kind == DESK_EV_KEY ||
			    ev->kind == DESK_EV_SCROLL || ev->kind == DESK_EV_MENU)) {
		if (ev->kind == DESK_EV_MOUSE_DOWN || (ev->kind == DESK_EV_KEY && ev->value == 1))
			wm_select(file_dialog);
		return;
	}
	if (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_MOUSE_UP) ev->mods = mods | rf.mods;
	if (ev->kind == DESK_EV_KEY) w->ev_keys++;
	else if (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_MOUSE_UP) w->ev_buttons++;
	else if (ev->kind == DESK_EV_MOUSE_MOVE) w->ev_moves++;
	/* The clipboard goes to a client only when its window comes to the
	 * front, and before the activate event (docs/desktop.md, "Clipboard") */
	if (ev->kind == DESK_EV_ACTIVATE && !clip_quiet)
		clip_offer(w);
	else if (ev->kind == DESK_EV_DEACTIVATE)
		clip_deactivate(&w->cl->clip, now_ms());
	else if (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_MENU || (ev->kind == DESK_EV_KEY && ev->value))
		clip_used(&w->cl->clip);	/* the user works in it: it may set the clipboard */
	ev->h.type = DESK_EVENT;
	ev->h.len = sizeof *ev;
	ev->h.win = w->id;
	send_msg(w->cl, ev, sizeof *ev, -1);
}

/* Only a root-launched MacBox can request automatic fullscreen at
 * creation or get focus-dependent scheduling. Use the socket peer,
 * never a client-provided PID, name or window title. */
static int mac_peer(const Client *c)
{
	if (c->uid || c->pid <= 1) return 0;
	char path[48];
	struct stat expected, actual;
	snprintf(path, sizeof path, "/proc/%d/exe", (int)c->pid);
	return !stat("/usr/bin/macbox", &expected) && !stat(path, &actual) &&
	       actual.st_dev == expected.st_dev && actual.st_ino == expected.st_ino;
}

static void mac_priority_init(Client *c, int flags)
{
	if (!(flags & DESK_WF_RAW) || (flags & (DESK_WF_PREPARE | DESK_WF_PRELOAD)) ||
	    !mac_peer(c)) return;
	c->verified_mac = 1;
	c->tick_nice = INT_MIN;
	c->launch_nice = getpriority(PRIO_PROCESS, c->pid);
	c->applied_nice = c->launch_nice;
	c->manage_nice = c->launch_nice == 5 || c->launch_nice == 0;
}

int plat_app_pid(const Win *w)
{
	const Client *c = w->cl;
	if (!c || c->pid <= 1 || c->pid == getpid()) return 0;
	if (c->mac) return c->verified_mac ? c->pid : 0;
	return sess_uid && c->uid == sess_uid ? c->pid : 0;
}

/* The launch key comes from the kernel's cgroup, never a window title. */
static int mac_instance(pid_t pid, char id[33])
{
	char path[48], line[128];
	snprintf(path, sizeof path, "/proc/%d/cgroup", (int)pid);
	FILE *f = fopen(path, "r");
	if (!f) return 0;
	int found = 0;
	while (fgets(line, sizeof line, f)) {
		static const char prefix[] = "0::/macbox-";
		if (strncmp(line, prefix, sizeof prefix - 1)) continue;
		char *name = line + sizeof prefix - 1;
		size_t len = strspn(name, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-");
		if (!len || len > 32 || name[len] != '\n') break;
		name[len] = 0;
		strcpy(id, name);
		found = 1;
		break;
	}
	fclose(f);
	return found;
}

/* An app Mac normally reports SIGKILL as an unexpected exit (including
 * out-of-memory kills). Mark only this launch's existing root-owned claim. */
static int force_claim(pid_t pid)
{
	char path[96], id[33], prefix[24];
	snprintf(prefix, sizeof prefix, "app%u-", sess_uid);
	if (!mac_instance(pid, id) || strncmp(id, prefix, strlen(prefix))) return -1;
	snprintf(path, sizeof path, "/run/macbox/%s.claim", id);
	int dir = open(path, O_RDONLY | O_CLOEXEC | O_DIRECTORY | O_NOFOLLOW);
	if (dir < 0) return -1;
	int mark = openat(dir, "force-quit", O_CREAT | O_EXCL | O_CLOEXEC | O_WRONLY, 0600);
	if (mark < 0) { close(dir); return -1; }
	close(mark);
	return dir;
}

/* A client can go away while the user is confirming. SO_PEERPIDFD
 * references the original connecting task even if its PID was reused.
 * No desktop protocol message can request this operation. */
int plat_force_quit(const Win *w)
{
	int pid = plat_app_pid(w), fd;
	socklen_t len = sizeof fd;
	if (!pid || getsockopt(w->cl->fd, SOL_SOCKET, SO_PEERPIDFD, &fd, &len) < 0) return -1;
	int mark = -1, rc = -1;
	if (w->cl->verified_mac) {
		mark = force_claim(pid);
		rc = syscall(SYS_pidfd_send_signal, fd, SIGKILL, NULL, 0);
	} else {
		/* Do not lend the server's credentials to a native client that
		 * has changed identity since connecting. */
		pid_t child = fork();
		if (!child) {
			if (setgroups(0, NULL) || setresgid(sess_gid, sess_gid, sess_gid) ||
			    setresuid(sess_uid, sess_uid, sess_uid)) _exit(1);
			_exit(syscall(SYS_pidfd_send_signal, fd, SIGKILL, NULL, 0) ? 1 : 0);
		}
		if (child > 0) {
			int status;
			pid_t result;
			do result = waitpid(child, &status, 0); while (result < 0 && errno == EINTR);
			if (result == child && WIFEXITED(status) && !WEXITSTATUS(status)) rc = 0;
		}
	}
	close(fd);
	if (mark >= 0) {
		if (rc) unlinkat(mark, "force-quit", 0);
		close(mark);
	}
	if (!rc) LOG("force quit: %s (pid %d)", w->cl->name, pid);
	else LOG("force quit failed for pid %d", pid);
	return rc;
}

/* Nice and fair-scheduler slice of one Mac thread. slice: the tick
 * thread's 0.3 ms EEVDF slice (MAC_TICK_SLICE_NS, shorter than the 0.7 ms
 * default, so under PREEMPT_SHORT it preempts a running default task when
 * it wakes, with no larger share of the CPU) with reset-on-fork, or 0 for
 * the default slice. Returns 0 or -1 with errno. */
static int mac_thread_attr(pid_t tid, int nice, int slice, int had_slice)
{
#if defined(SCHED_FLAG_RESET_ON_FORK) && defined(SYS_sched_setattr)
	if (slice || had_slice) {
		struct sched_attr attr = {
			.size = sizeof attr, .sched_policy = SCHED_OTHER,
			.sched_flags = slice ? SCHED_FLAG_RESET_ON_FORK : 0, .sched_nice = nice,
			.sched_runtime = slice ? MAC_TICK_SLICE_NS : 0
		};
		if (!sched_setattr(tid, &attr, 0)) return 0;
		if (errno == ESRCH) return -1;
		/* An older kernel without the slice: the nice alone. */
	}
#endif
	return setpriority(PRIO_PROCESS, tid, nice);
}

static void mac_priority(Win *w, int value)
{
	Client *c = w ? w->cl : NULL;
	if (!c || !c->manage_nice || c->applied_nice == value) return;
	/* Verify the original socket peer is still alive. A queued socket
	 * event can outlive its sender. Older kernels keep the launch nice. */
	int fd;
	socklen_t len = sizeof fd;
	if (getsockopt(c->fd, SOL_SOCKET, SO_PEERPIDFD, &fd, &len) < 0) {
		LOG("MacBox pid %d kept launch priority: %s", c->pid, strerror(errno));
		c->manage_nice = 0;
		return;
	}
	struct pollfd peer = { fd, POLLIN, 0 };
	/* Linux applies PRIO_PROCESS to the main emulation thread. Do not
	 * demote the input, audio and clock threads when a Mac loses focus. */
	if (poll(&peer, 1, 0) == 0) {
		if (!setpriority(PRIO_PROCESS, c->pid, value)) {
			c->applied_nice = value;
			VLOG("MacBox pid %d nice %d buttons %u", c->pid, value, w->ev_buttons);
		} else if (errno != ESRCH)
			LOG("MacBox pid %d cannot set nice %d: %s", c->pid, value, strerror(errno));
	}
	close(fd);
}

/* Sound rung counters, in the stats dump: rungs applied, dropped, and
 * raises that found no macbox-tick thread (an older macbox). */
static struct { unsigned raised, dropped, no_tick; } sound_rungs;

static int read_comm(const char *path, char *comm, size_t size)
{
	FILE *f = fopen(path, "re");
	if (!f) return 0;
	int ok = fgets(comm, size, f) != NULL;
	fclose(f);
	if (ok) comm[strcspn(comm, "\n")] = 0;
	return ok;
}

/* The Mac's tick thread, which macbox names macbox-tick. A name is no
 * security boundary, but desk only looks among the threads of this
 * verified Mac (the caller has checked the socket peer is alive) and only
 * gives it the Mac's own sound rung. The cached tid is checked again on
 * every use, so a thread that ended is never mistaken for another. */
static pid_t mac_tick_tid(Client *c)
{
	char path[64], comm[20];
	if (c->tick_tid > 0) {
		snprintf(path, sizeof path, "/proc/%d/task/%d/comm", (int)c->pid, (int)c->tick_tid);
		if (read_comm(path, comm, sizeof comm) && !strcmp(comm, "macbox-tick")) return c->tick_tid;
		c->tick_tid = 0;
	}
	snprintf(path, sizeof path, "/proc/%d/task", (int)c->pid);
	DIR *d = opendir(path);
	if (!d) return 0;
	struct dirent *e;
	c->tick_tid = -1;
	while ((e = readdir(d))) {
		int tid = atoi(e->d_name);
		if (tid <= 0 || tid == c->pid) continue;
		snprintf(path, sizeof path, "/proc/%d/task/%d/comm", (int)c->pid, tid);
		if (read_comm(path, comm, sizeof comm) && !strcmp(comm, "macbox-tick")) {
			c->tick_tid = tid;
			break;
		}
	}
	closedir(d);
	return c->tick_tid > 0 ? c->tick_tid : 0;
}

/* The active Mac's tick thread goes onto its sound rung (nice and short
 * slice) and back to the launch nice and default slice when the sound
 * stops or the Mac goes behind. Checked against the original socket peer
 * like mac_priority. */
static void sound_threads_priority(Client *c, const MacRung *r)
{
	int nice = r->tick ? r->tick_nice : c->launch_nice;
	if (!r->tick && c->tick_nice == INT_MIN) return;
	if (c->tick_nice == nice && c->tick_slice == r->tick) return;
	int fd;
	socklen_t len = sizeof fd;
	if (getsockopt(c->fd, SOL_SOCKET, SO_PEERPIDFD, &fd, &len) < 0) return;
	struct pollfd peer = { fd, POLLIN, 0 };
	if (poll(&peer, 1, 0) == 0) {
		pid_t tid = mac_tick_tid(c);
		if (!tid) {
			if (r->tick) sound_rungs.no_tick++;
			c->tick_nice = INT_MIN;
		} else if (!mac_thread_attr(tid, nice, r->tick, c->tick_slice)) {
			c->tick_nice = r->tick ? nice : INT_MIN;
			c->tick_slice = r->tick;
		} else if (errno != ESRCH)
			LOG("MacBox pid %d tick thread %d cannot set nice %d: %s", c->pid, (int)tid, nice,
			    strerror(errno));
	}
	close(fd);
}

static int priority_dirty = 1;
void box_priority_changed(void)
{
	priority_dirty = 1;
}

/* Launch boost counters, in the stats dump: boosts started, ended by the
 * window being shown, by the time limit, by the window going away before
 * it was shown, and by the off switch. */
static struct { unsigned started, shown, timeout, gone, off; } launch_boosts;

/* The off switch, looked at no more than once a second (it is read on
 * every main-loop pass while a Mac launches), so it also ends a running
 * boost. */
static int launch_boost_enabled(uint32_t now)
{
	static int enabled;
	static uint32_t checked;
	static int known;
	if (!known || now - checked >= 1000) {
		enabled = !getenv("DESK_NO_LAUNCH_BOOST") && access("/etc/desk/no-launch-boost", F_OK) != 0;
		checked = now;
		known = 1;
	}
	return enabled;
}

/* At the end of a boost, return the Mac's helper threads that inherited
 * the boost nice (created while it ran) to the launch nice; mac_priority
 * handles the main thread. Checked against the original socket peer like
 * mac_priority, so a reused PID is never touched. Returns the number of
 * threads reniced. */
static int launch_boost_reset_threads(Client *c)
{
	int fd, n = 0;
	socklen_t len = sizeof fd;
	if (getsockopt(c->fd, SOL_SOCKET, SO_PEERPIDFD, &fd, &len) < 0) return 0;
	struct pollfd peer = { fd, POLLIN, 0 };
	char path[40];
	snprintf(path, sizeof path, "/proc/%d/task", (int)c->pid);
	DIR *d = poll(&peer, 1, 0) == 0 ? opendir(path) : NULL;
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			int tid = atoi(e->d_name);
			if (tid <= 0 || tid == c->pid) continue;
			/* A tick thread on its sound rung is desk's to manage
			 * (sound_threads_priority), even at LAUNCH_BOOST_NICE. */
			if (tid == c->tick_tid && c->tick_nice != INT_MIN) continue;
			errno = 0;
			int cur = getpriority(PRIO_PROCESS, tid);
			if (cur == -1 && errno) continue;
			int want = launch_boost_thread_nice(cur, c->launch_nice);
			if (want == cur) continue;
			if (!setpriority(PRIO_PROCESS, tid, want)) n++;
			else if (errno != ESRCH)
				LOG("MacBox pid %d thread %d cannot set nice %d: %s", c->pid, tid, want, strerror(errno));
		}
		closedir(d);
	}
	close(fd);
	return n;
}

/* From creation until the desktop shows it, an app Mac's emulation thread
 * runs at LAUNCH_BOOST_NICE, in front or behind, and nothing else here
 * changes its priority. Returns whether the Mac is boosted now. */
static int launch_boost(Win *w, uint32_t now)
{
	Client *c = w->cl;
	if (!(w->flags & DESK_WF_APP) || c->boost.state == BOOST_DONE) return 0;
	int starting = w->phase == WM_STARTING;
	int enabled = starting ? launch_boost_enabled(now) : 1, event;
	int on = launch_boost_step(&c->boost, enabled, starting, now, &event);
	if (event == BOOST_EV_START) {
		launch_boosts.started++;
		LOG("launch boost: MacBox pid %d \"%s\" nice %d until its window is shown (at most %d s)",
		    c->pid, w->title, LAUNCH_BOOST_NICE, LAUNCH_BOOST_MS / 1000);
	} else if (event != BOOST_EV_NONE) {
		const char *why = "the off switch";
		if (event == BOOST_EV_TIMEOUT) { launch_boosts.timeout++; why = "the time limit"; }
		else if (event == BOOST_EV_OFF) launch_boosts.off++;
		else if (w->phase == WM_VISIBLE) { launch_boosts.shown++; why = "window shown"; }
		else { launch_boosts.gone++; why = "window not shown"; }
		/* Back to the launch nice, then let the normal rules below
		 * decide afresh as if focus had just changed. */
		mac_priority(w, c->launch_nice);
		int threads = launch_boost_reset_threads(c);
		LOG("launch boost: MacBox pid %d \"%s\" ended after %u ms (%s), %d helper threads reset; "
		    "%u started, %u shown, %u timed out",
		    c->pid, w->title, now - c->boost.since, why, threads, launch_boosts.started,
		    launch_boosts.shown, launch_boosts.timeout);
		c->was_front = -1;
	}
	if (on) mac_priority(w, LAUNCH_BOOST_NICE);
	return on;
}

/* For the poll timeout: when the next running boost times out. */
static int launch_boost_timeout(uint32_t now, int timeout)
{
	for (int i = 0; i < wm_nwins; i++) {
		Client *c = wm_wins[i]->cl;
		int t = c && c->manage_nice ? launch_boost_wait(&c->boost, now) : -1;
		if (t >= 0 && (timeout < 0 || t < timeout)) timeout = t;
	}
	return timeout;
}

/* The sound ladder's off switch, looked at no more than once a second
 * like the launch boost's. Turning it off restores the Macs at once. */
static int sound_priority_enabled(uint32_t now)
{
	static int enabled, known;
	static uint32_t checked;
	if (!known || now - checked >= 1000) {
		enabled = sound_priority_switch();
		checked = now;
		known = 1;
	}
	return enabled;
}

/* For the poll timeout: when the next Mac's sound rung lapses, so it
 * drops back without waiting for other activity. Clears lapsed ones. */
static int sound_priority_timeout(uint32_t now, int timeout)
{
	for (int i = 0; i < MAX_CLIENTS; i++) {
		Client *c = clients[i];
		if (!c || !c->sound_until) continue;
		if (!mac_sound_playing(c->sound_until, now)) {
			/* Lapsed: update_mac_priority drops it on the next pass. */
			c->sound_until = 0;
			if (c->was_playing) timeout = 0;
			continue;
		}
		int t = (int)(c->sound_until - now);
		if (timeout < 0 || t < timeout) timeout = t;
	}
	return timeout;
}

static void update_mac_priority(void)
{
	static int defaults, last_ladder = -1;
	Win *front = wm_active_mac();
	uint32_t now = now_ms();
	int ladder = sound_priority_enabled(now) && desk_held_nice <= DESK_NICE;
	int changed = ladder != last_ladder;
	last_ladder = ladder;
	if (priority_dirty) defaults = box_priority(sess_uid, NULL);
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		Client *c = w->cl;
		if (!c || !c->manage_nice || !(w->flags & DESK_WF_RAW)) continue;
		if (launch_boost(w, now)) continue;
		/* A Space can be added without changing focus, or removed
		 * while hidden. Cache the effective mode separately per Mac. */
		int active = w == front;
		int exclusive = w->exclusive;
		int full = ladder && active && exclusive && wm_fullscreen(w);
		int playing = ladder && mac_sound_playing(c->sound_until, now);
		if (!priority_dirty && !changed && c->was_front == active && c->was_exclusive == exclusive &&
		    c->was_full == full && c->was_playing == playing) continue;
		c->was_front = active;
		c->was_exclusive = exclusive;
		c->was_full = full;
		c->was_playing = playing;
		/* Keep startup at launch nice until the first activation. Read
		 * settings only then and on Save, never while switching apps. */
		if (!c->policy && !active && !exclusive) continue;
		if (!c->policy || priority_dirty) {
			char instance[33];
			int policy = mac_instance(c->pid, instance) ? box_priority(sess_uid, instance) : BOX_AUTO;
			c->policy = policy ? policy : defaults;
		}
		/* The guest's ADB and timer threads run independently of the
		 * emulation thread. Keep the normal foreground gap to those
		 * helpers even when Photoshop owns the entire screen. */
		w->favor_foreground = exclusive || c->policy == BOX_FOREGROUND;
		/* One ladder (mac_priority.h): full-screen, front, behind, and
		 * the Mac's sound threads one step above its own rung. */
		MacState state = {active, exclusive, full, w->favor_foreground, playing, ladder};
		MacRung rung = mac_rung(&state);
		/* The CPU-bound main thread keeps the default slice. */
		mac_priority(w, rung.main_nice);
		sound_threads_priority(c, &rung);
		if (rung.sound != c->on_sound_rung) {
			if (rung.sound) sound_rungs.raised++;
			else sound_rungs.dropped++;
			c->on_sound_rung = rung.sound;
		}
	}
	priority_dirty = 0;
}

/* The quiet hint (docs/quadra-speed.md, "Quiet host"): a file "quiet"
 * beside desk's socket, /run/desk/quiet, exists while a Mac is the active
 * window, the one the person is using, or computes with only the desktop
 * in front (quiet_hint.h has the rules and why). Services that poll read
 * it and poll less: the Finder looks for new volumes and changed folders
 * every 6 s instead of 1.5 s, and bluescsi-wifi waits up to 1 s between
 * idle reads instead of 0.25 s. Off with /etc/desk/no-quiet-hint or
 * DESK_NO_QUIET_HINT (looked at when desk starts); then the file is never
 * there. DESK_QUIET_HOLD_MS (0 to 10000, default 3000) is how long it
 * outlasts its reason; 0, or /etc/desk/quiet-hint-front-only, gives the
 * first version: an active Mac only, cleared at once. */
#include "quiet_hint.h"
static char quiet_hint_path[sizeof ((struct sockaddr_un *)0)->sun_path];
/* And "busy" beside it, /run/desk/busy, while the hint is shown and a Mac
 * said it computes (DESK_BUSY: no idle point for 500 ms). bluescsi-wifi
 * then lets its idle interval grow faster (macbox/bluescsi_poll.h, the
 * quiet ramp). Only while the hint is shown, so only when no other
 * application is in front. */
static char busy_hint_path[sizeof ((struct sockaddr_un *)0)->sun_path];
static int busy_hint_shown;
static struct quiet_hint quiet_hint;
static int quiet_hold_ms, quiet_background;
static enum quiet_front quiet_front_kind(int *any_mac)
{
	*any_mac = 0;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if ((w->flags & DESK_WF_RAW) && w->phase != WM_PRELOADING && w->phase != WM_CLOSING)
			*any_mac = 1;
	}
	if (wm_active_mac()) return QF_MAC;
	Win *f = wm_front();
	if (!f || (f->flags & DESK_WF_DESKTOP)) return QF_NONE;
	return (f->flags & DESK_WF_RAW) ? QF_MAC_IDLE : QF_OTHER;
}
static void write_hint_file(const char *path)
{
	int fd = open(path, O_WRONLY|O_CREAT|O_CLOEXEC|O_NOFOLLOW, 0644);
	if (fd >= 0) close(fd);
	else LOG("quiet hint %s: %s", path, strerror(errno));
}
static void write_quiet_hint(void) { write_hint_file(quiet_hint_path); }
static int any_mac_busy(void)
{
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if ((w->flags & DESK_WF_RAW) && w->mac_busy && w->phase != WM_PRELOADING && w->phase != WM_CLOSING)
			return 1;
	}
	return 0;
}
static void update_quiet_hint(int quitting)
{
	static int enabled = -1;
	static enum quiet_reason last = QR_OFF;
	if (enabled < 0) {
		enabled = !getenv("DESK_NO_QUIET_HINT") && access("/etc/desk/no-quiet-hint", F_OK) != 0;
		const char *slash = strrchr(sock_path, '/');
		int len = slash ? (int)(slash - sock_path) : 0;
		if (!slash || len + 7 > (int)sizeof quiet_hint_path) enabled = 0;
		else {
			snprintf(quiet_hint_path, sizeof quiet_hint_path, "%.*s/quiet", len, sock_path);
			snprintf(busy_hint_path, sizeof busy_hint_path, "%.*s/busy", len, sock_path);
		}
		if (quiet_hint_path[0]) unlink(quiet_hint_path);
		if (busy_hint_path[0]) unlink(busy_hint_path);
		const char *s = getenv("DESK_QUIET_HOLD_MS");
		long hold = s ? strtol(s, NULL, 10) : 3000;
		quiet_hold_ms = hold >= 0 && hold <= 10000 ? (int)hold : 3000;
		if (access("/etc/desk/quiet-hint-front-only", F_OK) == 0) quiet_hold_ms = 0;
		quiet_background = quiet_hold_ms > 0;
		LOG("quiet hint %s, hold %d ms%s", enabled ? quiet_hint_path : "off", quiet_hold_ms,
		    quiet_background ? ", also for a Mac behind the desktop" : "");
	}
	uint32_t now = now_ms();
	int any_mac;
	enum quiet_reason r = QR_OFF;
	if (enabled && !quitting) {
		enum quiet_front front = quiet_front_kind(&any_mac);
		r = quiet_hint_reason(front, any_mac, quiet_background);
	}
	int on = enabled && !quitting && quiet_hint_want(&quiet_hint, r, now, quiet_hold_ms);
	/* Log what changes it, so a bench run shows when and why. */
	if (on != quiet_hint.shown || (on && r != last && r != QR_HOLD))
		LOG("quiet hint %s (%s)", on ? "on" : "off",
		    r == QR_FRONT ? "a Mac is active" : r == QR_BACKGROUND ? "a Mac behind the desktop" :
		    r == QR_HOLD ? (on ? "held" : "hold ended") : quitting ? "quitting" : "another window or no Mac");
	last = r;
	if (on != quiet_hint.shown) {
		quiet_hint.shown = on;
		quiet_hint.checked = now;
		if (on) write_quiet_hint();
		else unlink(quiet_hint_path);
	} else if (quiet_hint_recheck(&quiet_hint, now) && access(quiet_hint_path, F_OK)) {
		LOG("quiet hint: %s was removed, made again", quiet_hint_path);
		write_quiet_hint();
	}
	int busy = on && any_mac_busy();
	if (busy != busy_hint_shown && busy_hint_path[0]) {
		busy_hint_shown = busy;
		if (busy) write_hint_file(busy_hint_path);
		else unlink(busy_hint_path);
		VLOG("busy hint %s", busy ? "on" : "off");
	}
}

static void log_mouse_queue(void)
{
	LOG("  mouse queue: %u reports, %u >=17 ms, %u >=50 ms, max %u ms",
	    pointer_lag.samples, pointer_lag.over17, pointer_lag.over50, pointer_lag.peak);
}

static void sound_threads_reset(Client *c)
{
	static const MacRung silent = {0, 0, 0, 0};
	if (c && c->manage_nice) sound_threads_priority(c, &silent);
}

static void destroy_client_window(Win *w)
{
	fdlg_owner_gone(NULL, w);
	if (w->cl && w->cl->manage_nice) {
		mac_priority(w, w->cl->launch_nice);
		sound_threads_reset(w->cl);
	}
	if (w->cl && w->cl->boost.state == BOOST_ON) {
		w->cl->boost.state = BOOST_DONE;
		launch_boosts.gone++;
		int threads = launch_boost_reset_threads(w->cl);
		LOG("launch boost: MacBox pid %d \"%s\" ended after %u ms (window closed), %d helper threads reset",
		    w->cl->pid, w->title, now_ms() - w->cl->boost.since, threads);
	}
	if (w->polls && verbose) log_mouse_queue();
	if (w->polls)
		LOG("window \"%s\" closed: %u polls, %u us average, %u rows copied, %u page polls, %u clean, %u direct rows",
		    w->title, w->polls, w->poll_us / w->polls, w->poll_rows, w->page_polls, w->clean_polls, w->direct_rows);
	uint8_t *buf = w->buf;
	size_t size = w->buf_size;
	void *sync = (void *)w->wm_sync;
	if (w->holds)
		LOG("window \"%s\": %u polls held for a window move or close, %u of them past %d ms",
		    w->title, w->holds, w->holds_capped, WM_HOLD_MS);
	if (w->poll_races)
		LOG("window \"%s\": %u polls overlapped the start of a window call", w->title, w->poll_races);
	if (w->cl)
		w->cl->nwins--;
	wm_destroy(w);
	if (buf)
		munmap(buf, size);
	if (sync)
		munmap(sync, 4096);
}

/* An app Mac's sync page (deskproto.h, struct desk_wm_sync): one sealed
 * page, read-only here, written by macbox */
static void sync_page(Client *c, Win *w)
{
	if (w->wm_sync) {
		send_error(c, EBUSY, "the window has its sync page");
		return;
	}
	int fd = memfd_create("desk-sync", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0 || ftruncate(fd, 4096) < 0 ||
	    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0) {
		send_error(c, errno, "memfd");
		if (fd >= 0) close(fd);
		return;
	}
	void *p = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		send_error(c, errno, "mmap");
		close(fd);
		return;
	}
	struct desk_hdr r = { DESK_SYNC, sizeof r, w->id };
	if (send_msg(c, &r, sizeof r, fd)) {
		munmap(p, 4096);
		close(fd);
		return;
	}
	close(fd);
	w->wm_sync = p;
	VLOG("app %s: sync page", w->title);
}

static void client_gone(int slot)
{
	Client *c = clients[slot];
	VLOG("client %s (pid %d) gone, %u events dropped", c->name, c->pid, c->dropped);
	if (c->clip.sets || c->clip.refused)
		LOG("client %s (pid %d): clipboard set %u times, refused %u times", c->name, c->pid,
		    c->clip.sets, c->clip.refused);
	fdlg_owner_gone(c, NULL);
	clip_quiet = 1;
	for (int i = wm_nwins - 1; i >= 0; i--)
		if (wm_wins[i]->cl == c)
			destroy_client_window(wm_wins[i]);
	clip_quiet = 0;
	close(c->fd);
	free(c);
	clients[slot] = NULL;
}

/* Is PID in a Mac's box (the cgroup macbox-NAME, docs/sandbox.md)? */
static int in_mac_box(pid_t pid)
{
	char p[48], buf[256];
	snprintf(p, sizeof p, "/proc/%d/cgroup", (int)pid);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 1;		/* gone or unreadable: do not trust it */
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n < 0)
		return 1;
	/* Empty: no cgroup v2 hierarchy has been mounted yet (the kernel
	 * shows the "0::" line only after the first mount), so no Mac's box
	 * exists; macbox mounts cgroup2 before it makes one. Desk's own
	 * programs start that early. */
	if (n == 0)
		return 0;
	buf[n] = 0;
	return strstr(buf, "::/macbox-") != NULL;
}

static void accept_client(void)
{
	int fd = accept4(listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (fd < 0)
		return;
	struct ucred cr;
	socklen_t len = sizeof cr;
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) < 0 ||
	    (cr.uid != 0 && cr.uid != getuid() && !(sess_uid && cr.uid == sess_uid))) {
		LOG("refused a client (uid %d)", (int)cr.uid);
		close(fd);
		return;
	}
	/* Nothing from inside a Mac's sandbox but macbox itself, which
	 * connects while it is still root (red-team E2: Mac code can drive a
	 * Linux Terminal shell; a shell must not put windows on the screen
	 * that take the keyboard). The shells do not see /run/desk at all
	 * (their /run is private); this is the second check. */
	if (cr.uid != 0 && in_mac_box(cr.pid)) {
		LOG("refused a client from a Mac's sandbox (pid %d, uid %d)", (int)cr.pid, (int)cr.uid);
		close(fd);
		return;
	}
	int slot;
	for (slot = 0; slot < MAX_CLIENTS && clients[slot]; slot++)
		;
	if (slot == MAX_CLIENTS) {
		LOG("too many clients");
		close(fd);
		return;
	}
	Client *c = calloc(1, sizeof *c);
	if (!c) {
		close(fd);
		return;
	}
	c->fd = fd;
	c->pid = cr.pid;
	c->uid = cr.uid;
	/* macbox itself (root, in its box): a Mac for the clipboard's rules */
	c->clip.is_mac = in_mac_box(cr.pid);
	strcpy(c->name, "?");
	clients[slot] = c;
	/* bigger send buffer: a burst of pointer events must not be dropped,
	 * and the clipboard (up to 64 KB) must fit */
	int sz = 96 * 1024;
	setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &sz, sizeof sz);
}

static Win *client_win(Client *c, uint32_t id)
{
	Win *w = wm_find(id);
	return (w && w->cl == c) ? w : NULL;
}

static int collect_pages(Win *w, uint32_t *bits)
{
	int n = desk_dirty_pages(w->cl->pid, w->buf, w->buf_size, bits);
	if (n < 0) {
		int e = errno;
		/* The server creates the buffer before the client can map it. */
		if (e == EAGAIN || (e == ENOENT && w->polls < 8)) return -2;
		VLOG("window %d: using row sampling (%s)", w->id, strerror(e));
		return -1;
	}
	if (!w->page_polls) VLOG("window %d: PMMU tracking enabled", w->id);
	return n;
}

/* A restricted connection asked for what it gave up (restrict.h). Its own
 * code never does, so after a few the connection is closed: every refusal
 * is a line in the log, and the log is kept in memory. The caller looks
 * at restrict_spent() once it is done with the message. */
static void restrict_refuse(Client *c, unsigned type, const char *why)
{
	c->restrict_refused++;
	LOG("refused message %u from %s (pid %d), which restricted its connection: %s (%u refused)",
	    type, c->name, (int)c->pid, why, c->restrict_refused);
	send_error(c, EPERM, "restricted");
}

/* Has the restricted client in this slot been refused once too often? Then
 * it is gone when this returns 1, its window with it. */
static int restrict_spent(int slot)
{
	Client *c = clients[slot];
	if (!c->restricted || !desk_restrict_drop(c->restrict_refused))
		return 0;
	LOG("closed the connection of %s (pid %d): it restricted itself and then sent %u messages it may not send",
	    c->name, (int)c->pid, c->restrict_refused);
	client_gone(slot);
	return 1;
}

static void new_window(Client *c, struct desk_new_window *m)
{
	int w = m->w, h = m->h_;
	/* A Mac (macbox) asks for its one window before Mac code runs. Mac
	 * code can use macbox's connection, so after that the connection may
	 * not open more windows, retitle them or bring them to the front: a
	 * Mac must not put up look-alike windows or take the keyboard from
	 * another window (with several Macs on the desktop, sandbox.md 3) */
	if (c->mac) {
		send_error(c, EPERM, "a Mac has one window");
		return;
	}
	/* A client that restricted itself (Expedition, which a page may have
	 * taken over) has one framed window for as long as it is connected:
	 * no frameless or raw window, and no second one that comes to the
	 * front by itself and takes the keys meant for another window. */
	if (c->restricted && !desk_restrict_window(m->flags, c->opened)) {
		restrict_refuse(c, DESK_NEW_WINDOW, c->opened ? "it has had its one window" : "not a window it may have");
		return;
	}
	int dedicated = m->flags & DESK_WF_SPACE;
	if (dedicated && (c->nwins ||
	    (m->flags & ~(DESK_WF_RGB16 | DESK_WF_RGB32 | DESK_WF_RESTORE | DESK_WF_FBSTRIDE)) !=
	        (DESK_WF_SPACE | DESK_WF_RAW | DESK_WF_POLL) || !mac_peer(c))) {
		send_error(c, EPERM, "only a full-system Mac may start in its own Space");
		return;
	}
	int desktop = m->flags == (DESK_WF_FINDER | DESK_WF_DESKTOP | DESK_WF_NOCLOSE) &&
	              w == screen.w && h == screen.h - MENUBAR_H;
	if (desktop) {
		for (int i = 0; i < wm_nwins; i++)
			if (wm_wins[i]->flags & DESK_WF_DESKTOP) {
				send_error(c, EBUSY, "desktop already open");
				return;
			}
	}
	int app = (m->flags & (DESK_WF_APP | DESK_WF_POLL | DESK_WF_RAW)) ==
	          (DESK_WF_APP | DESK_WF_POLL | DESK_WF_RAW);
	if (w < 16 || h < 16 || w > screen.w || h > screen.h ||
	    ((app || dedicated) ? (w > 1280 || h > 1024 || h < MENUBAR_H) : (!desktop && w * h > MAX_WIN_PIXELS))) {
		send_error(c, EINVAL, "bad window size");
		return;
	}
	if (c->nwins >= MAX_CLIENT_WINDOWS) {
		send_error(c, ENOSPC, "too many windows");
		return;
	}
	unsigned format = (m->flags & DESK_WF_RAW) ? m->flags & (DESK_WF_RGB16 | DESK_WF_RGB32) : 0;
	if (format == (DESK_WF_RGB16 | DESK_WF_RGB32)) {
		send_error(c, EINVAL, "ambiguous pixel format");
		return;
	}
	int bytes = format == DESK_WF_RGB32 ? 4 : format ? 2 : 1;
	/* A zoomable client keeps a fixed stride and a sparse sealed mapping.
	 * Only pages drawn into by the client need physical memory. */
	int zoom = wm_zoom_flags(m->flags);
	int stride = ((zoom ? screen.w : w) * bytes + 3) & ~3;
	/* A screen-sized Mac may later draw straight into the frame buffer
	 * (direct drawing): give it the frame buffer's rows. */
	if ((m->flags & (DESK_WF_FBSTRIDE | DESK_WF_RAW)) == (DESK_WF_FBSTRIDE | DESK_WF_RAW) && !zoom &&
	    bytes == 1 && w == screen.w && h == screen.h && wm_direct_on && direct_fb_ok() && fb_bpp == 8 &&
	    (int)fb_fix.line_length > stride && fb_fix.line_length <= 4096)
		stride = fb_fix.line_length;
	/* a few spare rows: a Mac's ROM writes just past the last row while it
	 * sets up the screen (Basilisk also allocates its frame buffers with
	 * two extra rows) */
	size_t size = ((size_t)stride * ((zoom ? screen.h : h) + 8) + 4095) & ~4095UL;
	int fd = memfd_create("desk-window", MFD_CLOEXEC | MFD_ALLOW_SEALING);
	if (fd < 0 || ftruncate(fd, size) < 0 ||
	    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK | F_SEAL_GROW | F_SEAL_SEAL) < 0) {
		send_error(c, errno, "memfd");
		if (fd >= 0) close(fd);
		return;
	}
	uint8_t *buf = mmap(NULL, size, PROT_READ, MAP_SHARED, fd, 0);
	if (buf == MAP_FAILED) {
		send_error(c, errno, "mmap");
		close(fd);
		return;
	}
	m->title[DESK_TITLE_LEN - 1] = 0;
	int flags = m->flags & (DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE);
	if (desktop || zoom || m->flags == DESK_WF_FINDER) flags = m->flags;
	/* a raw window is a Mac's (also with the sandbox off, when no cgroup
	 * says so): the clipboard's Mac rules apply to its client */
	if (app)
		flags |= DESK_WF_APP | (m->flags & (DESK_WF_PREPARE | DESK_WF_RESTORE | DESK_WF_PRELOAD));
	flags |= format | dedicated;
	if (hide_boot_mac && !app && (flags & DESK_WF_RAW) && (flags & DESK_WF_NOCLOSE))
		flags |= WM_BOOT_MAC;
	if (flags & DESK_WF_RAW)
		c->clip.is_mac = 1;
	/* a new window comes to the front at the client's request, not the
	 * user's: no clipboard with that activation */
	clip_quiet = 1;
	Win *win = wm_create(w, h, m->x, m->y, m->title, flags, buf, stride, c, WK_CLIENT);
	clip_quiet = 0;
	if (!win) {
		send_error(c, ENOSPC, "too many windows");
		munmap(buf, size);
		close(fd);
		return;
	}
	/* The Bluebox desk started at login (not any other Mac window without
	 * a close box): its steps count for the login's wait. A Bluebox that
	 * restarts while the login waits for it stays hidden too; once the
	 * wait is over, the main loop clears hide_boot_mac (wm_bluebox_ended). */
	if ((flags & (DESK_WF_RAW | DESK_WF_NOCLOSE | DESK_WF_APP)) == (DESK_WF_RAW | DESK_WF_NOCLOSE) &&
	    wm_bluebox_waiting()) {
		if (bluebox_descendant(c->pid)) wm_bluebox_window(win);
		else LOG("bluebox: window \"%s\" of pid %d is not the Bluebox started at login", m->title, (int)c->pid);
	}
	if ((flags & WM_BOOT_MAC) && !wm_bluebox_waiting())
		hide_boot_mac = 0;
	win->buf_size = size;
	if (use_dirty_pages && (flags & DESK_WF_POLL)) win->dirty_pages = collect_pages;
	c->nwins++;
	c->opened++;
	if (flags & DESK_WF_RAW)
		c->mac = 1;
	mac_priority_init(c, flags);
	if (c->verified_mac && place_offer_due(&c->asks, now_ms()))
		mount_granted_places(c);
	struct desk_window r;
	memset(&r, 0, sizeof r);
	r.h.type = DESK_WINDOW;
	r.h.len = sizeof r;
	r.h.win = win->id;
	r.w = w;
	r.h_ = h;
	r.stride = stride;
	r.size = size;
	r.fb_page_offset = direct_page_offset();
	int sent = send_msg(c, &r, sizeof r, fd);
	close(fd);
	/* desk_wait drops events before DESK_WINDOW. Send the initial guest
	 * pointer and activation only after the mapping reply is queued. */
	if (dedicated && !sent) {
		clip_quiet = 1;
		wm_launch_space(win);
		clip_quiet = 0;
	}
	if (flags & DESK_WF_RAW)
		LOG("client %s (pid %d): Mac window %d \"%s\" %dx%d at %d,%d%s", c->name, (int)c->pid, win->id,
		    win->title, w, h, win->content.x0, win->content.y0, (flags & DESK_WF_NOCLOSE) ? "" : ", close box");
	else
		VLOG("client %s: window %d \"%s\" %dx%d at %d,%d flags %x", c->name, win->id, win->title,
		     w, h, win->content.x0, win->content.y0, flags);
}

static int client_front(Client *c)
{
	Win *f = wm_front();
	return f && f->cl == c;
}

static void clip_window_update(void);

/* Built-in controls share the session's clipboard. Only the focused
 * control handles the command, and a failed Cut must leave its text. */
int plat_copy_text(const char *text, size_t n)
{
	static ClipPeer peer;
	struct desk_clip *m = clip_text_packet(text, n);
	if (!m) return -1;
	int err = clip_set(&peer, m, m->h.len, 1, now_ms());
	free(m);
	if (err) return -1;
	clip_window_update();
	return 0;
}

const uint8_t *plat_paste_text(size_t *n)
{
	*n = 0;
	return clip_flavor(DESK_CLIP_TEXT, n);
}

static void clip_message_in(Client *c, const void *msg, size_t n)
{
	int err = clip_set(&c->clip, msg, n, client_front(c), now_ms());
	if (err) {
		/* log the first refusals of each client, then every 100th; of a
		 * restricted one, which a page may drive, ever fewer */
		if (c->clip.confined ? desk_restrict_logs(c->clip.refused) : c->clip.refused <= 5 || c->clip.refused % 100 == 0)
			LOG("refused the clipboard from %s (pid %d%s): %s (%u refused)", c->name, c->pid,
			    c->clip.is_mac ? ", a Mac" : c->clip.confined ? ", restricted" : "",
			    err == EPERM ? "its window is not in front" : err == EBUSY ? "too often" :
			    err == EMSGSIZE ? "too large" : err == EPROTONOSUPPORT ? "a type it may not set" : "malformed",
			    c->clip.refused);
		send_error(c, err, "clipboard refused");
		return;
	}
	VLOG("clipboard %u set by %s (pid %d): %u bytes", clip_generation(), c->name, c->pid,
	     (unsigned)clip_bytes());
	/* the front window's client gets it at once (it is in front: the user
	 * works in it); everybody else when their window comes forward */
	Win *f = wm_front();
	if (f && f->cl && f->cl != c)
		clip_offer(f);
	clip_window_update();
}

/* Is NAME a profile macbox-app would take: a regular file (not a link) in
 * /etc/macbox/apps, root's, that only root can write? */
static int app_profile_ok(const char *name)
{
	char path[64];
	struct stat st;
	if (!route_app_ok(name))
		return 0;
	snprintf(path, sizeof path, "/etc/macbox/apps/%s", name);
	return lstat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & (S_IWGRP | S_IWOTH));
}

/* A Mac or the Linux Finder asks to open a document in an app Mac (DESK_OPEN; route.c has the
 * rules). The desktop runs `desk-app --open APP PATH [N]` as the session's
 * user, without a shell; N is the launch of APP whose window is nearest the
 * front (desk-app checks that it runs, else starts a new one). That window
 * comes to the front now, as the user's choice (so it is handed the
 * clipboard); a new launch's window comes to the front when it opens. */
static void open_message_in(Client *c, const void *msg, size_t n)
{
	char app[DESK_APP_LEN], path[DESK_OPEN_PATH];
	int finder = 0;
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->cl == c && (wm_wins[i]->flags & DESK_WF_DESKTOP)) finder = 1;
	int err = route_check(&c->route, msg, n, c->clip.is_mac || finder, client_front(c) && c->clip.used,
			      sess_uid ? sess_home : "/root", now_ms(), app, path);
	if (!err && !app_profile_ok(app)) {
		err = ENOENT;
		c->route.opens--;
		c->route.refused++;
	}
	if (err) {
		if (c->route.refused <= 5 || c->route.refused % 100 == 0)
			LOG("refused to open a document for %s (pid %d): %s (%u refused)", c->name, c->pid,
			    err == EPERM ? (c->clip.is_mac || finder ? "its window is not in front, or the user has not used it"
						 : "not a Mac or Finder") :
			    err == EBUSY ? "too often" : err == ENOENT ? "no such application profile" : "malformed",
			    c->route.refused);
		send_error(c, err, "open refused");
		return;
	}
	/* the launch of APP nearest the front (Mac windows of other clients) */
	const char *titles[MAX_WINDOWS];
	Win *wins[MAX_WINDOWS];
	int nt = 0;
	for (int i = 0; i < wm_nwins; i++)
		if (!wm_wins[i]->phase && wm_wins[i]->cl && wm_wins[i]->cl != c && (wm_wins[i]->flags & DESK_WF_RAW) &&
		    !(wm_wins[i]->flags & DESK_WF_NOCLOSE)) {
			wins[nt] = wm_wins[i];
			titles[nt++] = wm_wins[i]->title;
		}
	int launch = route_target(app, titles, nt);
	char num[8];
	snprintf(num, sizeof num, "%d", launch);
	char *argv[] = { "/usr/bin/desk-app", "--open", app, path, num, NULL };
	pid_t pid = spawn_argv(argv);
	LOG("open from %s (pid %d): \"%s\" in %s (%s) by desk-app (pid %d)", c->name, c->pid, path, app,
	    launch ? "a running launch" : "a new launch", (int)pid);
	if (launch)
		for (int i = 0; i < nt; i++)
			if (route_target(app, &titles[i], 1) == launch) {
				wm_select(wins[i]);
				break;
			}
}

/* ---------------------------------------------- native Standard File */

/* The shared folder of the Mac in client C: the record macbox wrote as
 * root before any Mac code ran (rtb_macbox.cpp, write_share_record),
 * /run/macbox/UID/INSTANCE/toolbox.share, found by the cgroup the kernel
 * reports for the socket's peer. Never anything the Mac says. */
static int mac_share_root(Client *c, char *root, size_t size)
{
	char instance[33], path[96];
	if (!mac_peer(c) || !mac_instance(c->pid, instance))
		return -1;
	unsigned uids[2] = { sess_uid, 0 };
	for (int k = 0; k < (sess_uid ? 2 : 1); k++) {
		snprintf(path, sizeof path, "/run/macbox/%u/%s/toolbox.share", uids[k], instance);
		int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
		if (fd < 0)
			continue;
		struct stat st;
		char buf[DESK_FILE_REL + 1];
		ssize_t n = -1;
		if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 022) &&
		    st.st_size > 1 && st.st_size < (off_t)sizeof buf)
			n = read(fd, buf, sizeof buf - 1);
		close(fd);
		if (n < 2 || buf[0] != '/' || buf[n - 1] != '\n')
			continue;
		buf[n - 1] = 0;
		if (strchr(buf, '\n') || (size_t)n > size)
			continue;
		memcpy(root, buf, n);	/* n bytes, with the NUL, fit: checked above */
		return 0;
	}
	return -1;
}

/* To the Mac: the dialog is open (NUMBER 0), or the user used one of the
 * application's own items in it */
void plat_file_hit(void *cookie, uint32_t id, int number, int value, const char *name)
{
	Client *c = NULL;
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i] == cookie) c = clients[i];
	if (!c)
		return;
	struct desk_file_hit m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_FILE_HIT;
	m.h.len = sizeof m;
	m.id = id;
	m.item = number;
	m.value = value;
	snprintf(m.name, sizeof m.name, "%s", name ? name : "");
	send_msg(c, &m, sizeof m, -1);
}

static void file_answer_to(Client *c, uint32_t id, int status, int replacing, uint32_t type, const char *rel)
{
	struct desk_file_answer a;
	memset(&a, 0, sizeof a);
	a.h.type = DESK_FILE_ANSWER;
	a.h.len = sizeof a;
	a.id = id;
	a.status = status;
	a.replacing = replacing;
	a.type = type;
	snprintf(a.path, sizeof a.path, "%s", rel);
	send_msg(c, &a, sizeof a, -1);
}

void plat_file_answer(void *cookie, uint32_t id, int status, int replacing, uint32_t type, const char *rel)
{
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i] == cookie) {
			LOG("native file dialog for %s (pid %d), request %u: %s%s%s", clients[i]->name, clients[i]->pid, id,
			    status == DESK_FILE_OK ? "\"" : status == DESK_FILE_CANCELLED ? "cancelled" : "refused",
			    status == DESK_FILE_OK ? rel : "", status == DESK_FILE_OK ? "\"" : "");
			file_answer_to(clients[i], id, status, replacing, type, rel);
		}
}

/* Each application's last choice, kept in the user's home and read and
 * written there as the user (user_file) */
int plat_file_history(char *text, int size, int write)
{
	return user_file(".desk-file-history", text, size, write);
}

/* ------------------------------------------------ granted places (grants.c)
 * What a Mac may use beyond its shared folder: the user's home folders
 * and other volumes, mounted into its Volumes folder from out here. */

/* The Mac of client C: its record key and its shared folder */
static int mac_grant_key(Client *c, char key[GRANT_KEY], char *root, size_t size)
{
	char instance[33];
	return c->verified_mac && mac_peer(c) && mac_instance(c->pid, instance) &&
	       grants_key(sess_uid, instance, key) && mac_share_root(c, root, size) == 0;
}

/* When a Mac connects, and again when it has asked for an Open or Save
 * dialog (a disk may have come since; place_offer_due says how often):
 * the places it was granted before are mounted, and the others are
 * offered as closed folders, which bring the question when the Mac looks
 * into one. */
static void mount_granted_places(Client *c)
{
	char key[GRANT_KEY], root[DESK_FILE_REL];
	Place places[PLACE_MAX];
	if (!sess_uid || !mac_grant_key(c, key, root, sizeof root))
		return;
	int first = !c->places_mounted;
	c->places_mounted = 1;
	int n = places_list(sess_home, places, PLACE_MAX);
	for (int i = 0; i < n; i++)
		if (grants_has(sess_uid, key, places[i].id)) {
			if (!first)
				continue;	/* (a dialog mounts what is new when a file is chosen) */
			int err = grants_mount(c->pid, root, &places[i]);
			LOG("places: \"%s\" for %s (pid %d, %s): %s", places[i].name, c->name, c->pid, key,
			    err ? "could not be mounted" : "mounted");
		} else if (grants_offer(c->pid, root, &places[i]) && first)
			LOG("places: \"%s\" could not be offered to %s (pid %d, %s)", places[i].name, c->name,
			    c->pid, key);
}

/* The places the dialog offers the Mac of C, and how the question names it */
static int file_places(Client *c, FilePlace *out, char who[PLACE_WHO])
{
	char key[GRANT_KEY], root[DESK_FILE_REL];
	Place places[PLACE_MAX];
	if (!sess_uid || !mac_grant_key(c, key, root, sizeof root))
		return 0;
	/* by its key, which is the kernel's word; what the Mac calls itself
	 * only where the key says nothing, and marked (grants_who) */
	grants_who(key, c->named ? c->name : "", who);
	int n = places_list(sess_home, places, FDLG_PLACES < PLACE_MAX ? FDLG_PLACES : PLACE_MAX);
	for (int i = 0; i < n; i++) {
		memset(&out[i], 0, sizeof out[i]);
		snprintf(out[i].name, sizeof out[i].name, "%s", places[i].name);
		snprintf(out[i].path, sizeof out[i].path, "%s", places[i].path);
		out[i].home = places[i].home;
		out[i].readonly = places[i].readonly;
		out[i].granted = grants_has(sess_uid, key, places[i].id);
	}
	return n;
}

/* The user chose a file in the place NAME in the dialog of this client:
 * that is the grant. Mount it (again: Home may have new folders) and
 * record it. */
int plat_file_grant(void *cookie, const char *name)
{
	Client *c = NULL;
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i] == cookie) c = clients[i];
	char key[GRANT_KEY], root[DESK_FILE_REL];
	Place places[PLACE_MAX];
	if (!c || !sess_uid || !mac_grant_key(c, key, root, sizeof root))
		return -1;
	int n = places_list(sess_home, places, PLACE_MAX);
	for (int i = 0; i < n; i++) {
		if (strcmp(places[i].name, name))
			continue;
		int had = grants_has(sess_uid, key, places[i].id);
		int err = grants_mount(c->pid, root, &places[i]);
		if (err) {
			LOG("places: \"%s\" for %s (pid %d, %s) could not be mounted (%d)", name, c->name, c->pid, key, err);
			return -1;
		}
		if (!had) {
			LOG("places: the user allowed %s (pid %d, %s) to use \"%s\"%s", c->name, c->pid, key, name,
			    grants_set(sess_uid, key, places[i].id, 1) ? " (not recorded: for this run only)" : "");
		}
		return 0;
	}
	return -1;
}

/* The user said no when this client's Mac looked into the place NAME:
 * the desktop keeps that, since the Mac's own list of what it asked about
 * is in memory that Mac code can write (file_ask). */
void plat_file_deny(void *cookie, const char *name)
{
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i] && clients[i] == cookie) {
			place_ask_refused(&clients[i]->asks, name);
			LOG("places: the user did not allow %s (pid %d) to use \"%s\"; it is not asked about again "
			    "until that Mac restarts", clients[i]->name, clients[i]->pid, name);
		}
}

/* In the child that reads a folder for the dialog */
int plat_file_user(void)
{
	if (!sess_uid)
		return 0;	/* the session is root's */
	gid_t groups[16];
	int ng = user_groups(groups, 16);
	return setgroups(ng, groups) < 0 || setresgid(sess_gid, sess_gid, sess_gid) < 0 ||
	       setresuid(sess_uid, sess_uid, sess_uid) < 0 || getuid() != sess_uid;
}

/* A Mac application calls Standard File (docs/native-file-dialogs.md).
 * Refused, the Mac shows its own dialog: so refuse whenever in doubt. */
static void file_ask(Client *c, const struct desk_file_ask *m, ssize_t n)
{
	Win *w = n == sizeof *m ? client_win(c, m->h.win) : NULL;
	char root[DESK_FILE_REL];
	const char *why = NULL;
	if (!w)
		why = "malformed";
	else if (!(w->flags & DESK_WF_RAW) || !c->mac)
		why = "not a Mac";
	else if (!client_front(c))
		why = "its window is not in front";
	else if (wm_fullscreen(w) || w->exclusive)
		why = "its window is full screen";
	else if (mac_share_root(c, root, sizeof root) < 0)
		why = "no shared folder record";
	else if (fdlg_for_owner(w))
		why = "busy";
	else if (m->kind == DESK_FILE_PLACE) {
		/* The Mac looked into a place it does not have, which any
		 * program in it can do at any time and as often as it likes
		 * (macbox's own "asked once" list is the Mac's to change). A
		 * place the user said no to is not asked about again, and no
		 * more than PLACE_ASK_N requests in PLACE_ASK_MS are looked
		 * at. Checked before anything is mounted or drawn. */
		int no = memchr(m->name, 0, sizeof m->name) ? place_ask_check(&c->asks, m->name, now_ms()) : EINVAL;
		if (no == EPERM) {
			/* (it can ask as fast as the socket takes it: a line
			 * for the 1st, 2nd, 4th... time, like the two below) */
			if (place_log_due(&c->asks.again))
				VLOG("places: %s (pid %d) looks into \"%s\" again: the user said no (%u times)",
				     c->name, c->pid, m->name, c->asks.again);
			file_answer_to(c, m->id, DESK_FILE_CANCELLED, 0, 0, "");
			return;
		}
		if (no == EBUSY) {
			if (!(c->asks.limited & (c->asks.limited - 1)))		/* the 1st, 2nd, 4th, 8th... */
				LOG("places: %s (pid %d) asks too often (over %d requests in %d s, %u refused); "
				    "no question", c->name, c->pid, PLACE_ASK_N, PLACE_ASK_MS / 1000, c->asks.limited);
			file_answer_to(c, m->id, DESK_FILE_REFUSED, 0, 0, "");
			return;
		}
		if (no)
			why = "malformed";
	}
	FilePlace places[FDLG_PLACES];
	char who[PLACE_WHO] = "";
	int nplaces = why ? 0 : file_places(c, places, who);
	int err = why ? 0 : fdlg_open(m, root, w, c, places, nplaces, who);
	/* Offering the Mac the places that are new takes a child of root's
	 * for each (grants_offer), and desk waits for it: only for a dialog
	 * that was opened, and not more often than PLACE_OFFER_MS, or a Mac
	 * could hold the desktop up with requests. Not for the question by
	 * itself: the place it is about was offered. */
	if (!why && !err && m->kind != DESK_FILE_PLACE && c->verified_mac && place_offer_due(&c->asks, now_ms()))
		mount_granted_places(c);
	if (!why && !err && m->kind == DESK_FILE_PLACE)
		LOG("places: %s (pid %d) looks into \"%.31s\", request %u", c->name, c->pid, m->name, m->id);
	else if (!why && !err) {
		LOG("native %s dialog for %s (pid %d), request %u", m->kind == DESK_FILE_SAVE ? "Save" : "Open",
		    c->name, c->pid, m->id);
		plat_file_hit(c, m->id, 0, 0, "");	/* open: a customised dialog's hook may run now */
	}
	if (err)
		why = err == EBUSY ? "busy" : err == ENOENT ? "the shared folder cannot be read" : "malformed";
	if (why) {
		if (place_log_due(&c->file_refused))
			LOG("native file dialog for %s (pid %d) refused: %s; the Mac shows its own (%u refused so far)",
			    c->name, c->pid, why, c->file_refused);
		if (n == sizeof *m)
			file_answer_to(c, m->id, DESK_FILE_REFUSED, 0, 0, "");
	}
}

static void client_message(int slot)
{
	Client *c = clients[slot];
	/* static: one client at a time, and a clipboard message is 64 KB */
	static union {
		struct desk_hdr h;
		struct desk_hello hello;
		struct desk_new_window nw;
		struct desk_shape shape;
		struct desk_damage dmg;
		struct desk_context context;
		struct desk_drag_image drag;
		struct desk_edit_state edit;
		struct desk_menu menu;
		struct desk_title title;
		struct desk_palette pal;
		struct desk_clip clip;
		struct desk_open open;
		struct desk_box_settings box;
		struct desk_pcm pcm;
		struct desk_apple_item apple;
		struct desk_dock_item dock;
		struct desk_recent_item recent;
		struct desk_file_ask file;
		struct desk_file_layout layout;
		struct desk_busy busy;
		struct desk_direct direct;
		struct desk_launch launch;
		char raw[DESK_CLIP_MSG_MAX + 4];
	} m;
	ssize_t n = recv(c->fd, &m, sizeof m, MSG_DONTWAIT);
	if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
		client_gone(slot);
		return;
	}
	if (n < (ssize_t)sizeof m.h || m.h.len != n)
		return;
	/* Before anything of the message is looked at: this process is root. */
	if (c->restricted && !desk_restrict_may(m.h.type)) {
		restrict_refuse(c, m.h.type, "not a message it may send");
		restrict_spent(slot);
		return;
	}
	Win *w;
	switch (m.h.type) {
	case DESK_RESTRICT:
		if (n == sizeof m.h && !c->restricted) {
			c->restricted = c->clip.confined = 1;
			c->clip.want = 0;
			LOG("client %s (pid %d) restricted its connection", c->name, (int)c->pid);
		}
		break;
	case DESK_HELLO:
		if (n < (ssize_t)sizeof m.hello)
			break;
		m.hello.name[sizeof m.hello.name - 1] = 0;
		/* The name is taken once, before the client's first window, and
		 * without control characters: it is written to the log, and
		 * a private MacBox is named by it in the question that grants
		 * a place. Mac code shares macbox's socket and could send
		 * another DESK_HELLO. */
		if (!c->named && !c->nwins) {
			int k = 0;
			for (const char *s = m.hello.name; *s && k < (int)sizeof c->name - 1; s++)
				if ((unsigned char)*s >= 0x20 && *s != 0x7f)
					c->name[k++] = *s;
			c->name[k] = 0;
			if (!k)
				strcpy(c->name, "?");
		}
		c->named = 1;
		{
			struct desk_welcome r;
			memset(&r, 0, sizeof r);
			r.h.type = DESK_WELCOME;
			r.h.len = sizeof r;
			r.version = DESK_PROTO_VERSION;
			r.screen_w = screen.w;
			r.screen_h = screen.h;
			r.depth = mac_depth;
			r.screen_bits = fb_bpp;
			r.screen_gray = display.gray;
			r.no_sound_out = sound_no_output();
			r.menubar_h = MENUBAR_H;
			send_msg(c, &r, sizeof r, -1);
			if (desk_prefs.h.type) {
				struct desk_prefs p = desk_prefs;
				p.changed = 0xffff;
				send_msg(c, &p, sizeof p, -1);
			}
		}
		VLOG("client %s (pid %d) connected", c->name, c->pid);
		break;
	case DESK_NEW_WINDOW:
		if (n >= (ssize_t)sizeof m.nw)
			new_window(c, &m.nw);
		/* (a window it may not have counts as well) */
		if (restrict_spent(slot))
			return;
		break;
	case DESK_CONTEXT:
		if (n == sizeof m.context && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_FINDER))
			wm_context(w, &m.context);
		break;
	case DESK_DRAG_IMAGE:
		if (n == sizeof m.drag && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_FINDER))
			wm_drag_image(w, &m.drag);
		break;
	case DESK_EDIT:
		if (n == sizeof m.edit && !c->mac && (w = client_win(c, m.h.win)) &&
		    !(w->flags & (DESK_WF_FINDER | DESK_WF_RAW)))
			w->edit_mask = m.edit.mask;
		break;
	case DESK_MENU:
		if (n == sizeof m.menu && !c->mac && (w = client_win(c, m.h.win)))
			wm_set_menu(w, &m.menu);
		break;
	case DESK_DIRECT_STATE:
		if (n == sizeof m.direct && c->mac && (w = client_win(c, m.h.win))) {
			if (!m.direct.on && m.direct.reason != DESK_DIRECT_CHANGED)
				LOG("direct drawing: %s (pid %d) declined (%s)", c->name, (int)c->pid,
				    m.direct.reason == DESK_DIRECT_FORMAT ? "its screen has another format" : "failed");
			/* The Mac now draws its own indices: show them in its own
			 * colours, as a real Mac would (8-bit, translated palette). */
			if (m.direct.on && w->direct && fb_bpp == 8 && !w->lut_identity && !w->direct_clut)
				w->direct_clut = put_cmap(w->guest_rgb);
			wm_direct_state(w, m.direct.on, m.direct.reason);
		}
		break;
	case DESK_DAMAGE:
		if (n >= (ssize_t)sizeof m.dmg && (w = client_win(c, m.h.win)))
			wm_damage(w, rect_make(m.dmg.x, m.dmg.y, m.dmg.w, m.dmg.h_));
		break;
	case DESK_TITLE:
		if (n >= (ssize_t)sizeof m.title && !c->mac && (w = client_win(c, m.h.win))) {
			m.title.title[DESK_TITLE_LEN - 1] = 0;
			wm_set_title(w, m.title.title);
		}
		break;
	case DESK_DESTROY:
		if ((w = client_win(c, m.h.win))) {
			clip_quiet = 1;
			destroy_client_window(w);
			clip_quiet = 0;
		}
		break;
	case DESK_PALETTE:
		if (n >= (ssize_t)(sizeof m.pal - sizeof m.pal.rgb) && (w = client_win(c, m.h.win)) &&
		    m.pal.count <= 256 && n >= (ssize_t)(sizeof m.pal - sizeof m.pal.rgb + 3 * m.pal.count))
			wm_set_palette(w, m.pal.first, m.pal.count, m.pal.rgb);
		break;
	case DESK_SELECT:
		if (!c->mac && (w = client_win(c, m.h.win))) {
			clip_quiet = 1;	/* not the user's choice: no clipboard */
			wm_select(w);
			clip_quiet = 0;
		}
		break;
	case DESK_CLIP_SET:
		clip_message_in(c, &m, n);
		break;
	case DESK_CLIP_GET:
		if (c->clip.confined && !clip_may_read(&c->clip, client_front(c))) {
			if (desk_restrict_logs(++c->clip.refused))
				LOG("refused to show the clipboard to %s (pid %d), which restricted its connection: its "
				    "window is not in front, or the user has not used it (%u refused)", c->name, c->pid,
				    c->clip.refused);
			send_error(c, EPERM, "the clipboard is read from the front window");
		} else if (!clip_may_read(&c->clip, client_front(c))) {
			LOG("refused to show the clipboard to %s (pid %d): a Mac reads it only when "
			    "its window comes to the front", c->name, c->pid);
			send_error(c, EPERM, "a Mac may not read the clipboard");
		} else {
			size_t len;
			const struct desk_clip *cm = clip_message(&len);
			send_msg(c, (void *)cm, len, -1);
		}
		break;
	case DESK_SYNC_WANT:
		if (n == sizeof m.h && c->mac && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_APP))
			sync_page(c, w);
		break;
	case DESK_CLIP_WANT:
		c->clip.want = 1;
		break;
	case DESK_PREVIEW:
	case DESK_SHAPE:
		if (n == sizeof(struct desk_shape) && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_APP)) {
			const struct desk_shape *shape = &m.shape;
			w->shape_serial = shape->serial;	/* (also one not used: no hold for it) */
			if (shape->count > DESK_RECTS || w->phase == WM_CLOSING || w->phase == WM_PRELOADING) break;
			clip_quiet = 1;
			wm_shape(w, shape);
			clip_quiet = 0;
			VLOG("app %s: %d surfaces%s", w->title, w->nrects, shape->closing ? " closing" : "");
		}
		break;
	case DESK_PCM:
		if (n == sizeof m.pcm && c->mac && !c->uid && m.pcm.frames <= DESK_FRAMES)
			sound_packet(c, &m.pcm);
		break;
	case DESK_BOX_SETTINGS:
	case DESK_BOX_ROUTE:
		if (n != sizeof m.box || c->mac) break;
		m.box.key[sizeof m.box.key - 1] = 0;
		m.box.name[sizeof m.box.name - 1] = 0;
		if (m.h.type == DESK_BOX_SETTINGS)
			box_open(sess_uid, &m.box, 0);
		else {
			int shared = m.box.shareable == BOX_ROUTE_BLUEBOX ? 1
			           : m.box.shareable == BOX_ROUTE_PRIVATE ? 0
			           : box_shared(sess_uid, m.box.key, m.box.shareable == BOX_ROUTE_SAVED_ONLY);
			struct desk_hdr answer = {DESK_BOX_ROUTE, sizeof answer, shared};
			if (shared) plat_command(CMD_MACOS);
			else if (!strncmp(m.box.key, "p-", 2) && route_app_ok(m.box.key + 2) &&
			         access("/etc/macbox/allow-duplicates", F_OK)) {
				/* A desk-app request can reuse a running profile. */
				for (int i = 0; i < wm_nwins; i++) {
					Win *w = wm_wins[i];
					const char *title = w->title;
					if (!w->phase && (w->flags & DESK_WF_RAW) &&
					    !(w->flags & DESK_WF_NOCLOSE) && route_target(m.box.key + 2, &title, 1)) {
						wm_select(w);
						break;
					}
				}
			}
			send_msg(c, &answer, sizeof answer, -1);
		}
		break;
	case DESK_DOCK_PIN:
	case DESK_DOCK_ITEM:
		if (n == sizeof m.dock && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_DESKTOP)) {
			m.dock.name[DESK_TITLE_LEN-1] = 0;
			wm_pin(&m.dock);
		}
		break;
	case DESK_RECENT_ITEM:
		if (n == sizeof m.recent && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_DESKTOP)) {
			m.recent.name[DESK_TITLE_LEN-1] = 0;
			wm_recent_item(&m.recent);
		}
		break;
	case DESK_PANEL_OPEN:
	case DESK_PANEL_ITEM:
		if (n == sizeof m.apple && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_DESKTOP)) {
			m.apple.name[31] = 0;
			if (*m.apple.name && !strpbrk(m.apple.name, "/:\r\n")) {
				if (m.h.type != DESK_PANEL_OPEN)
					wm_panel_item(&m.apple);
				else if (client_front(c) && c->clip.used)
					wm_open_panel(m.apple.name);
			}
		}
		break;
	case DESK_OPEN:
		open_message_in(c, &m, n);
		break;
	case DESK_FILE_ASK:
		file_ask(c, &m.file, n);
		break;
	case DESK_FILE_CANCEL:
		if (n == sizeof m.file)
			fdlg_cancel(c, m.file.id);
		break;
	case DESK_FILE_LAYOUT:
		if (n == sizeof m.layout && c->mac)
			fdlg_layout(c, &m.layout);
		break;
	case DESK_LAUNCH:
		/* The Opening dialog (launch_progress.h): the session's own
		 * processes and root's launch helpers only */
		if ((n != sizeof m.launch && n != DESK_LAUNCH_SHORT) || (c->uid && c->uid != sess_uid))
			break;
		m.launch.title[DESK_TITLE_LEN - 1] = 0;
		m.launch.text[DESK_LAUNCH_TEXT - 1] = 0;
		w = m.h.win ? client_win(c, m.h.win) : NULL;
		if (c->mac) {
			/* a Mac speaks for its own starting window only; the
			 * Bluebox's (no close box, not an app Mac) for the login
			 * screen's steps (bluebox_login.h) */
			if (w && (w->flags & DESK_WF_APP) && !m.launch.token && m.launch.stage != DESK_LS_BEGIN)
				wm_launch(&m.launch, 0, w, 0);
			else if (w && !(w->flags & DESK_WF_APP) && !m.launch.token &&
			         (w->flags & (DESK_WF_RAW | DESK_WF_NOCLOSE)) == (DESK_WF_RAW | DESK_WF_NOCLOSE))
				wm_bluebox_launch(w, &m.launch);
		} else if (w && (w->flags & DESK_WF_DESKTOP))
			wm_launch(&m.launch, n == sizeof m.launch, NULL, 1);
		else if (!w && m.launch.token && m.launch.stage != DESK_LS_BEGIN) {
			int shown = wm_launch(&m.launch, 0, NULL, 0);
			/* A failure is answered: whether the dialog says it, or
			 * the helper must (its launch has no dialog any more). */
			if (m.launch.stage == DESK_LS_FAIL) {
				struct desk_hdr answer = {DESK_LAUNCH, sizeof answer, shown && m.launch.text[0]};
				send_msg(c, &answer, sizeof answer, -1);
			}
		}
		break;
	case DESK_BUSY:
		if (n == sizeof m.busy && c->mac && (w = client_win(c, m.h.win)) && (w->flags & DESK_WF_POLL)) {
			static uint32_t checked;
			uint32_t now = now_ms();
			if (m.busy.busy && now - checked >= 1000) {
				wm_quiet_front = quiet_front_switch();
				display_switches();
				checked = now;
			}
			wm_mac_busy(w, m.busy.busy != 0, now);
			VLOG("mac %s: %s", w->title, m.busy.busy ? "busy" : "idle again");
		}
		break;
	}
}

static int listen_init(void)
{
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	char dir[sizeof sa.sun_path];
	snprintf(dir, sizeof dir, "%s", sock_path);
	char *slash = strrchr(dir, '/');
	if (slash && slash != dir) {
		*slash = 0;
		/* root's directory; only the socket in it belongs to the session's
		 * user (connecting needs write permission on the socket) */
		mkdir(dir, 0755);
		struct stat st;
		if (lstat(dir, &st) < 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) {
			LOG("socket directory %s is not ours", dir);
			return -1;
		}
		chmod(dir, sess_uid ? 0755 : 0700);
	}
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", sock_path);
	unlink(sock_path);
	listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	mode_t old = umask(077);
	int r = listen_fd < 0 ? -1 : bind(listen_fd, (struct sockaddr *)&sa, sizeof sa);
	umask(old);
	if (r < 0 || listen(listen_fd, 8) < 0) {
		LOG("socket %s: %s", sock_path, strerror(errno));
		return -1;
	}
	chmod(sock_path, 0600);
	if (sess_uid && lchown(sock_path, sess_uid, sess_gid) < 0) {
		LOG("socket %s: chown: %s", sock_path, strerror(errno));
		return -1;
	}
	return 0;
}

/* /etc/passwd lookup without NSS (a static glibc binary cannot load it) */
static int lookup_user(const char *name)
{
	FILE *f = fopen("/etc/passwd", "re");
	char line[512];
	int found = 0;
	if (!f)
		return 0;
	while (!found && fgets(line, sizeof line, f)) {
		char *fld[7], *p = line, *end;
		int n;
		line[strcspn(line, "\n")] = 0;
		for (n = 0; n < 7 && p; n++) {
			fld[n] = p;
			p = strchr(p, ':');
			if (p) *p++ = 0;
		}
		if (n != 7 || strcmp(fld[0], name))
			continue;
		unsigned long uid = strtoul(fld[2], &end, 10);
		if (!*fld[2] || *end) break;
		unsigned long gid = strtoul(fld[3], &end, 10);
		if (!*fld[3] || *end) break;
		sess_uid = uid;
		sess_gid = gid;
		snprintf(sess_name, sizeof sess_name, "%s", fld[0]);
		snprintf(sess_home, sizeof sess_home, "%s", fld[5]);
		found = 1;
	}
	fclose(f);
	return found;
}

/* The session user's groups from /etc/group (no NSS in a static binary) */
static int user_groups(gid_t *g, int max)
{
	int n = 0;
	g[n++] = sess_gid;
	FILE *f = fopen("/etc/group", "re");
	char line[512];
	if (!f)
		return n;
	while (n < max && fgets(line, sizeof line, f)) {
		char *fld[4], *p = line, *end;
		int k;
		line[strcspn(line, "\n")] = 0;
		for (k = 0; k < 4 && p; k++) {
			fld[k] = p;
			p = strchr(p, ':');
			if (p) *p++ = 0;
		}
		if (k != 4)
			continue;
		unsigned long gid = strtoul(fld[2], &end, 10);
		if (!*fld[2] || *end || gid == sess_gid)
			continue;
		for (char *m = strtok(fld[3], ","); m; m = strtok(NULL, ","))
			if (!strcmp(m, sess_name)) {
				g[n++] = gid;
				break;
			}
	}
	fclose(f);
	return n;
}

/* -------------------------------------------------------- session, menus */

/* Run arguments from a Mac directly, never through the shell. */
static pid_t spawn_argv(char *const argv[])
{
	pid_t pid = fork();
	if (pid == 0) {
		setsid();
		setenv("DESK_SOCKET", sock_path, 1);
		sigset_t none;
		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
		/* No log or console file for the programs: an inherited fd on
		 * the root filesystem would keep a disk root from being remounted
		 * read-only at shutdown */
		int nul = open("/dev/null", O_RDWR);
		if (nul >= 0) {
			dup2(nul, 0);
			dup2(nul, 1);
			dup2(nul, 2);
			if (nul > 2)
				close(nul);
		}
		if (sess_uid) {
			/* the session's user, for good (docs/accounts.md) */
			gid_t groups[16];
			int ng = user_groups(groups, 16);
			if (setgroups(ng, groups) < 0 || setresgid(sess_gid, sess_gid, sess_gid) < 0 ||
			    setresuid(sess_uid, sess_uid, sess_uid) < 0 || getuid() != sess_uid)
				_exit(126);
			setenv("HOME", sess_home, 1);
			setenv("USER", sess_name, 1);
			setenv("LOGNAME", sess_name, 1);
			setenv("PATH", "/usr/sbin:/usr/bin:/sbin:/bin", 1);
			if (chdir(sess_home) < 0 && chdir("/") < 0)
				_exit(126);
		}
		execv(argv[0], argv);
		_exit(127);
	}
	return pid;
}

/* The Apple menu's registered applications, as it last listed them. */
static char native_apps[APPREG_MAX][APPREG_NAME];
static int native_count;

int plat_apps(char names[][32], int max)
{
	native_count = appreg_list(native_apps, APPREG_MAX, 1);
	int n = native_count < max ? native_count : max;
	memcpy(names, native_apps, n * sizeof native_apps[0]);
	return n;
}

static pid_t spawn(const char *cmd)
{
	char *argv[] = { "/bin/sh", "-c", (char *)cmd, NULL };
	pid_t pid = spawn_argv(argv);
	VLOG("started \"%s\" (pid %d)", cmd, (int)pid);
	return pid;
}

/* ------------------------------------------------ the Bluebox at login */

/* desk-macos (macbox-start's supervisor) started with the session; until
 * then, while the last session's supervisor is still shutting its Bluebox
 * down, the time to give up (bluebox_login.h, docs/desktop.md "The
 * Bluebox at login"). */
static pid_t bluebox_pid;
static uint32_t bluebox_old_until;
enum { BLUEBOX_OLD_MS = 30000 };

/* A Bluebox supervisor runs (macbox-supervise's pid file in root's
 * /run/macbox): the last session's, or a console login's full-screen Mac */
static int bluebox_supervisor_running(void)
{
	char buf[64], path[64];
	FILE *f = fopen("/run/macbox/supervisor.pid", "re");
	if (!f) return 0;
	int pid = fgets(buf, sizeof buf, f) ? atoi(buf) : 0;
	fclose(f);
	if (pid <= 1) return 0;
	snprintf(path, sizeof path, "/proc/%d/cmdline", pid);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return 0;
	char cmd[256];
	ssize_t n = read(fd, cmd, sizeof cmd - 1);
	close(fd);
	if (n <= 0) return 0;
	for (ssize_t i = 0; i < n; i++)
		if (!cmd[i]) cmd[i] = ' ';
	cmd[n] = 0;
	return strstr(cmd, "macbox-supervise") != NULL;
}

/* How long the login waits for a step: a cold Bluebox boot on a 16 MHz
 * 68030 takes minutes (the IIcx: 106 s from the menu to its window), and
 * a 68020 is slower still. Only a 68040 (S05machine's COPLAND_CPU=040)
 * gets the short limit; an unknown CPU gets the long one. */
static uint32_t bluebox_stall_ms(void)
{
	FILE *f = fopen(MACBOX_ENV, "re");
	char line[64];
	int fast = 0;
	while (f && fgets(line, sizeof line, f))
		if (!strcmp(line, "COPLAND_CPU=040\n")) fast = 1;
	if (f) fclose(f);
	return fast ? 120000 : 240000;
}

/* Whether the client with this pid descends from the supervisor desk
 * started at login (desk-macos, doas, macbox-start, macbox-supervise,
 * macbox): only that Mac's window is the one the login waits for. */
static int bluebox_descendant(pid_t pid)
{
	for (int depth = 0; bluebox_pid > 0 && pid > 1 && depth < 16; depth++) {
		if (pid == bluebox_pid) return 1;
		char path[64], buf[512];
		snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0) return 0;
		ssize_t n = read(fd, buf, sizeof buf - 1);
		close(fd);
		if (n <= 0) return 0;
		buf[n] = 0;
		/* "pid (comm) state ppid ...": comm may hold spaces and ')' */
		char *p = strrchr(buf, ')');
		if (!p || sscanf(p + 1, " %*c %d", &pid) != 1) return 0;
	}
	return 0;
}

static void bluebox_spawn(uint32_t now)
{
	bluebox_old_until = 0;
	bluebox_pid = spawn("desk-macos");
	if (bluebox_pid < 0) {
		bluebox_pid = 0;
		wm_bluebox_exited(1, 1, 0);
		return;
	}
	wm_bluebox_spawned(now);
}

/* Whether this session starts the Bluebox at login (bluebox_pref.h):
 * asked before the screen is set up, so that a session without the boot
 * splash (Log In and Switch User from the login window, a "nosplash"
 * boot) gets the startup picture to hold too. */
static int bluebox_at_login(void)
{
	const char *why = "";
	if (!bluebox_login_wanted(&why)) {
		LOG("bluebox: not started at login: %s", why);
		return 0;
	}
	if (access("/usr/bin/macbox", X_OK) || access("/etc/macbox/ROM", R_OK)) {
		LOG("bluebox: not started at login: %s", access("/usr/bin/macbox", X_OK) ?
		    "macbox is not installed" : "no ROM in /etc/macbox/ROM");
		return 0;
	}
	LOG("bluebox: starting it at login (%s)", why);
	return 1;
}

/* After the session's programs: start the Bluebox and hold the startup
 * picture until it is ready */
static void bluebox_login(uint32_t now)
{
	/* hidden unless the command line says showmac (S49desktop sets this
	 * for "macbox"; also for /etc/desk/bluebox-login) */
	{
		char cmdline[1024] = "";
		FILE *f = fopen("/proc/cmdline", "re");
		if (f) {
			if (!fgets(cmdline, sizeof cmdline, f)) cmdline[0] = 0;
			fclose(f);
		}
		if (!bluebox_word(cmdline, "showmac")) hide_boot_mac = 1;
	}
	int old = bluebox_supervisor_running();
	wm_bluebox_begin(now, bluebox_stall_ms(), old);
	if (old) {
		LOG("bluebox: the last Bluebox's supervisor still runs; waiting for it");
		bluebox_old_until = now + BLUEBOX_OLD_MS;
	} else
		bluebox_spawn(now);
}

/* Once a second while waiting for the last session's supervisor */
static void bluebox_login_tick(uint32_t now)
{
	static uint32_t checked;
	if (!bluebox_old_until || now - checked < 1000) return;
	checked = now;
	if (!bluebox_supervisor_running()) bluebox_spawn(now);
	else if ((int)(now - bluebox_old_until) >= 0) {
		bluebox_old_until = 0;
		LOG("bluebox: another Bluebox supervisor still runs; not starting one at login");
		wm_bluebox_cancel();
	}
}

static void run_session(const char *path)
{
	FILE *f = fopen(path, "re");
	char line[256];
	if (!f)
		return;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\n")] = 0;
		char *p = line;
		while (*p == ' ' || *p == '\t') p++;
		if (*p && *p != '#')
			spawn(p);
	}
	fclose(f);
}

static long rss_kb(pid_t pid)
{
	char path[64], line[128];
	long kb = -1;
	snprintf(path, sizeof path, "/proc/%d/status", (int)pid);
	FILE *f = fopen(path, "re");
	if (!f)
		return -1;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "VmRSS:", 6)) {
			kb = strtol(line + 6, NULL, 10);
			break;
		}
	fclose(f);
	return kb;
}

static long meminfo_kb(const char *key)
{
	char line[128];
	long kb = -1;
	size_t n = strlen(key);
	FILE *f = fopen("/proc/meminfo", "re");
	if (!f)
		return -1;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, key, n) && line[n] == ':') {
			kb = strtol(line + n + 1, NULL, 10);
			break;
		}
	fclose(f);
	return kb;
}

static void cpu_name(char *out, size_t len)
{
	char line[128];
	snprintf(out, len, "m68k");
	FILE *f = fopen("/proc/cpuinfo", "re");
	if (!f)
		return;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "CPU:", 4)) {
			char *p = line + 4;
			while (*p == ' ' || *p == '\t') p++;
			p[strcspn(p, "\n")] = 0;
			snprintf(out, len, "%.40s", p);
			break;
		}
	fclose(f);
}

/* /proc/PID/WHAT into BUF (NUL-terminated), at most LEN - 1 bytes;
 * the length read, -1 on failure. */
static int read_proc(pid_t pid, const char *what, char *buf, size_t len)
{
	char path[64];
	snprintf(path, sizeof path, "/proc/%d/%s", (int)pid, what);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	ssize_t got = 0, r;
	while (got < (ssize_t)len - 1 && (r = read(fd, buf + got, len - 1 - got)) != 0) {
		if (r < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		got += r;
	}
	close(fd);
	buf[got] = 0;
	return got ? (int)got : -1;
}

/* A program's memory for About: resident and swapped out (about_mem.h). */
static void about_proc_mem(pid_t pid, AboutRow *r)
{
	char st[2048];
	r->kb = r->swap_kb = -1;
	if (read_proc(pid, "status", st, sizeof st) > 0) {
		r->kb = about_status_kb(st, "VmRSS");
		r->swap_kb = about_status_kb(st, "VmSwap");
	}
}

/* A Mac's RAM in MB from macbox's command line: --ramsize, else the
 * "ramsize" of its --config file (about_mem.h); 0 unknown. */
static int mac_ram_mb(const char *cmd, int len)
{
	int mb = about_ramsize_mb(cmd, len);
	const char *conf = mb ? NULL : about_cmdline_value(cmd, len, "--config");
	if (conf && about_config_ok(conf)) {
		char text[4096];
		int fd = open(conf, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
		struct stat st;
		if (fd >= 0) {
			ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid ? read(fd, text, sizeof text - 1) : -1;
			close(fd);
			if (n >= 0) {
				text[n] = 0;
				mb = about_prefs_ramsize_mb(text);
			}
		}
	}
	return mb;
}

/* The client runs the Bluebox: its Mac window has no close box (as
 * CMD_MACOS finds it; macbox-run's Macs have one). */
static int client_is_bluebox(const Client *c)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->cl == c && (wm_wins[i]->flags & (DESK_WF_RAW | DESK_WF_NOCLOSE)) ==
						   (DESK_WF_RAW | DESK_WF_NOCLOSE))
			return 1;
	return 0;
}

/* The Bluebox's Mac process under macbox-supervise, connected or not:
 * macbox.pid (root's file) is the outer macbox, and about_bluebox_mac
 * walks down to the Mac (through "macbox-ns" and "macbox-init" when it
 * has namespaces). Returns 0 when no Bluebox runs; *MAC is 0 while its Mac
 * process is not found yet. The pid found is kept between refreshes. */
#define BLUEBOX_PID_FILE "/run/macbox/macbox.pid"
static int bluebox_proc(pid_t *mac)
{
	static pid_t kept_outer, kept_mac;
	FILE *f = fopen(BLUEBOX_PID_FILE, "re");
	long outer = 0;
	*mac = 0;
	if (!f)
		return 0;
	if (fscanf(f, "%ld", &outer) != 1 || outer <= 1 || outer > INT_MAX - ABOUT_CHILD_PIDS - 1)
		outer = 0;
	fclose(f);
	if (outer != kept_outer)
		kept_mac = 0;
	kept_outer = (pid_t)outer;
	if (!outer || !about_bluebox_mac(kept_outer, read_proc, &kept_mac))
		return 0;
	*mac = kept_mac;
	return 1;
}

/* The Bluebox before it has a window (a 68030 boots it for a minute or
 * more, and macbox-supervise restarts it after a crash): its Mac's memory
 * and RAM size, or "starting" with no figure while the Mac process is not
 * found. */
static void bluebox_starting(AboutRow *r, pid_t mac)
{
	memset(r, 0, sizeof *r);
	snprintf(r->name, sizeof r->name, "Bluebox");
	r->mac = ABOUT_BLUEBOX;
	r->starting = 1;
	r->kb = r->swap_kb = -1;
	if (!mac)
		return;
	char buf[2048];
	int len = read_proc(mac, "cmdline", buf, sizeof buf);
	r->mac_mb = len > 0 ? mac_ram_mb(buf, len) : 0;
	about_proc_mem(mac, r);
}

#define ABOUT_W 380
#define ABOUT_H 240
/* About This Computer refreshes its figures while it is open. Drawing it
 * whole each time (the emblem is about 4,200 one-pixel fills) and sending
 * all 380x240 pixels to the screen took about 500 ms of a 16 MHz 68030
 * every 2 s, a quarter of the machine with nothing else happening (out/
 * iicx-ux/measure). The fixed part is drawn once; then each line that can
 * change is kept with everything it showed (for a program's row,
 * about_row_key: its memory, and for a Mac its RAM size, what is swapped
 * out and "Starting"), and only a line that changed is drawn again and
 * sent. When the lines move (a program starts or ends, a note comes or
 * goes) everything below the rule is drawn again. */
#define ABOUT_FRONT_MS 2000	/* refresh while About is in front */
#define ABOUT_BACK_MS 6000	/* and while another window is */
#define ABOUT_LINES 24
#define ABOUT_ROWS_BOTTOM (ABOUT_H - 8)
enum { ABOUT_AVAIL, ABOUT_ROW, ABOUT_POLL };
typedef struct {
	int kind, y;		/* y: the text's baseline */
	int next;		/* ABOUT_ROW: the next row's baseline (about_row_next) */
	AboutRow row;		/* ABOUT_ROW */
	char text[96];		/* ABOUT_AVAIL, ABOUT_POLL */
	char key[192];		/* everything the line shows */
} AboutLine;
static AboutLine about_line[ABOUT_LINES];
static int about_nlines = -1;	/* -1: draw the whole window next time */
static long about_total;

static Rect about_line_rect(const AboutLine *l)
{
	if (l->kind == ABOUT_AVAIL) return (Rect){ 90, l->y - 11, ABOUT_W - 4, l->y + 5 };
	if (l->kind == ABOUT_ROW) return (Rect){ 4, l->y - 11, ABOUT_W - 4, l->next - 11 };	/* with its note */
	return (Rect){ 4, l->y - 11, ABOUT_W - 4, l->y + 3 };	/* poll lines are 14 apart */
}

static void about_line_draw(Surface *s, const AboutLine *l)
{
	gfx_fill(s, about_line_rect(l), C_WHITE);
	if (l->kind == ABOUT_ROW)
		about_row_draw(s, &l->row, about_total, l->y, ABOUT_W, ABOUT_ROWS_BOTTOM);
	else
		gfx_text(s, l->kind == ABOUT_AVAIL ? 90 : 12, l->y, l->text, l->kind == ABOUT_AVAIL ? C_BLACK : C_GRAY5, 0);
}

/* One row per program, as "About This Macintosh" lists applications: the
 * desktop, then the Macs (so the bottom cuts off other programs first;
 * four Macs fit), then the rest (about_mem.h says what a Mac's row
 * counts). Returns how many. */
static int about_rows(AboutRow *rows)
{
	int n = 0, bluebox = 0;
	pid_t bb_mac;
	int bb_runs = bluebox_proc(&bb_mac);
	memset(rows, 0, (MAX_CLIENTS + 2) * sizeof rows[0]);
	snprintf(rows[n].name, sizeof rows[n].name, "Desktop");
	about_proc_mem(getpid(), &rows[n++]);
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < MAX_CLIENTS && n < MAX_CLIENTS + 1; i++) {
			Client *c = clients[i];
			int mac = c && (c->mac || c->clip.is_mac);
			if (!c || mac != !pass)
				continue;
			AboutRow *r = &rows[n++];
			snprintf(r->name, sizeof r->name, "%s", c->name);
			about_proc_mem(c->pid, r);
			if (!mac)
				continue;
			/* the Bluebox: by its window, or (connected, no window
			 * yet) by its process */
			int win = client_is_bluebox(c);
			r->mac = win || (bb_mac && c->pid == bb_mac) ? ABOUT_BLUEBOX : ABOUT_APP_MAC;
			if (r->mac == ABOUT_BLUEBOX) {
				snprintf(r->name, sizeof r->name, "Bluebox");
				r->starting = !win;
				bluebox = 1;
			}
			if (!c->ram_mb) {
				char cmd[2048];
				int len = read_proc(c->pid, "cmdline", cmd, sizeof cmd);
				c->ram_mb = len > 0 ? mac_ram_mb(cmd, len) : 0;
				if (!c->ram_mb)
					c->ram_mb = -1;
			}
			r->mac_mb = c->ram_mb > 0 ? c->ram_mb : 0;
		}
	/* the Bluebox before it connects: macbox-supervise's Mac, which on a
	 * 68030 boots for a minute or more before its window opens */
	if (!bluebox && bb_runs) {
		AboutRow boot;
		bluebox_starting(&boot, bb_mac);
		/* after the desktop, with the other Macs */
		memmove(&rows[2], &rows[1], (n - 1) * sizeof rows[0]);
		rows[1] = boot;
		n++;
	}
	return n;
}

/* The lines that can change, as they read now. Returns how many. */
static int about_lines(AboutLine *out)
{
	int n = 0;
	AboutLine *l = &out[n++];
	memset(out, 0, ABOUT_LINES * sizeof out[0]);
	l->kind = ABOUT_AVAIL, l->y = 72;
	snprintf(l->text, sizeof l->text, "Available: %ld K", meminfo_kb("MemAvailable"));
	AboutRow rows[MAX_CLIENTS + 2];
	int nrows = about_rows(rows), y = 100;
	for (int i = 0; i < nrows && n < ABOUT_LINES && y < ABOUT_ROWS_BOTTOM; i++) {
		l = &out[n++];
		l->kind = ABOUT_ROW, l->y = y;
		l->row = rows[i];
		y = l->next = about_row_next(&rows[i], y, ABOUT_ROWS_BOTTOM);
	}
	/* polling cost of Mac windows, the main CPU cost of the desktop */
	for (int i = 0; i < wm_nwins && n < ABOUT_LINES; i++) {
		Win *w = wm_wins[i];
		if (!(w->flags & DESK_WF_POLL) || !w->polls || y >= ABOUT_H - 4)
			continue;
		l = &out[n++];
		l->kind = ABOUT_POLL, l->y = y + 4;
		snprintf(l->text, sizeof l->text, "%s window: %u polls, %u us avg", w->title, w->polls, w->poll_us / w->polls);
		y += 14;
	}
	for (int i = 0; i < n; i++) {
		char row[160] = "";
		if (out[i].kind == ABOUT_ROW)
			about_row_key(&out[i].row, row, sizeof row);
		snprintf(out[i].key, sizeof out[i].key, "%d %d %d %s%s", out[i].kind, out[i].y, out[i].next,
		         row, out[i].kind == ABOUT_ROW ? "" : out[i].text);
	}
	return n;
}

static void about_draw(void)
{
	Surface s;
	surface_init(&s, about_win->buf, ABOUT_W, ABOUT_H, ABOUT_W);
	AboutLine now[ABOUT_LINES];
	int full = about_nlines < 0;
	if (full) {
		gfx_fill(&s, rect_make(0, 0, ABOUT_W, ABOUT_H), C_WHITE);
		struct utsname u;
		uname(&u);
		char cpu[48], line[96];
		cpu_name(cpu, sizeof cpu);
		about_total = meminfo_kb("MemTotal");
		about_emblem(&s, 12, 10);
		gfx_text(&s, 90, 21, "Copland OS", C_BLACK, 1);
		gfx_text(&s, ABOUT_W - 12 - gfx_text_width(COPLAND_CREDIT, 0), 21, COPLAND_CREDIT, C_BLACK, 0);
		snprintf(line, sizeof line, "Linux %.32s, %.40s", u.release, cpu);
		gfx_text(&s, 90, 37, line, C_BLACK, 0);
		snprintf(line, sizeof line, "Built-in Memory: %ld K", about_total);
		gfx_text(&s, 90, 56, line, C_BLACK, 0);
		gfx_hline(&s, 8, ABOUT_W - 8, 84, C_GRAY3);
	}
	int n = about_lines(now);
	/* Lines that moved, came or went, or a row whose note came or went:
	 * draw everything below the rule. */
	int moved = !full && n != about_nlines;
	for (int i = 1; i < n && !moved; i++)
		moved = now[i].kind != about_line[i].kind || now[i].y != about_line[i].y ||
			now[i].next != about_line[i].next;
	if (moved) gfx_fill(&s, (Rect){ 0, 86, ABOUT_W, ABOUT_H }, C_WHITE);
	Rect dirty = { 0, 0, 0, 0 };
	int any = 0;
	for (int i = 0; i < n; i++) {
		if (!full && !moved && !strcmp(now[i].key, about_line[i].key)) continue;
		about_line_draw(&s, &now[i]);
		Rect r = about_line_rect(&now[i]);
		dirty = any ? rect_union(dirty, r) : r;
		any = 1;
	}
	memcpy(about_line, now, n * sizeof now[0]);
	about_nlines = n;
	if (full) wm_damage(about_win, rect_make(0, 0, ABOUT_W, ABOUT_H));
	else if (moved) wm_damage(about_win, (Rect){ 0, about_line_rect(&now[0]).y0, ABOUT_W, ABOUT_H });
	else if (any) wm_damage(about_win, dirty);
}

/* When About is next due, from NOW. Nothing while the screen is off: the
 * first refresh after it comes back on is due at once. */
static int about_timeout(uint32_t now, int timeout)
{
	if (!about_win || wm_energy_level() == 2) return timeout;
	/* brought to the front by a click while due in 6 s: refresh now */
	if (wm_front() == about_win && (int)(about_next - now) > ABOUT_FRONT_MS)
		about_next = now;
	int t = (int)(about_next - now);
	if (t < 0) t = 0;
	return timeout < 0 || t < timeout ? t : timeout;
}

static void about_tick(uint32_t now)
{
	if (!about_win || wm_energy_level() == 2 || (int)(now - about_next) < 0) return;
	about_draw();
	about_next = now + (wm_front() == about_win ? ABOUT_FRONT_MS : ABOUT_BACK_MS);
}

static void about_open(void)
{
	if (about_win) {
		wm_select(about_win);
		about_next = now_ms();	/* in front now: the figures of now */
		return;
	}
	uint8_t *buf = calloc(ABOUT_W, ABOUT_H);
	if (!buf)
		return;
	about_win = wm_create(ABOUT_W, ABOUT_H, (screen.w - ABOUT_W) / 2, MENUBAR_H + TITLE_H + 40,
			      "About This Computer", 0, buf, ABOUT_W, NULL, WK_ABOUT);
	if (!about_win) {
		free(buf);
		return;
	}
	about_nlines = -1;
	about_draw();
	about_next = now_ms() + ABOUT_FRONT_MS;
}

/* The Macs among the windows: raw-input windows are macbox's (one per Mac).
 * Their titles go into NAMES (comma separated). */
static int count_macs(char *names, size_t len)
{
	int n = 0;
	if (len) names[0] = 0;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (!w->cl || !(w->flags & DESK_WF_RAW) || w->phase == WM_PRELOADING)
			continue;
		size_t k = strlen(names);
		if (k + 4 < len)
			snprintf(names + k, len - k, "%s\"%s\"", n ? ", " : "", w->title);
		n++;
	}
	return n;
}

static void power_start(int cmd);
static void power(int cmd)
{
	char names[200], text[400];
	int n = count_macs(names, sizeof names);
	if (n) {
		for (int i = 0; i < wm_nwins; i++)
			if (wm_wins[i]->phase == WM_HIDDEN) {
				wm_select(wm_wins[i]);
				break;
			}
		snprintf(text, sizeof text, "%s still running: %s. Shut %s down first (Special > Shut "
			 "Down in Mac OS), so that %s disk is closed cleanly, then try again.",
			 n == 1 ? "A Mac is" : "Macs are", names, n == 1 ? "it" : "them", n == 1 ? "its" : "their");
		wm_note(n == 1 ? "A Mac Is Running" : "Macs Are Running", text, 320, 96, -1, -1);
		LOG("%s refused: %d Mac%s running (%s)", cmd == CMD_SHUTDOWN ? "shut down" : "restart", n,
		    n == 1 ? "" : "s", names);
		return;
	}
	LOG("%s", cmd == CMD_SHUTDOWN ? "shutting down" : "restarting");
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->cl) {
			struct desk_event ev;
			memset(&ev, 0, sizeof ev);
			ev.kind = DESK_EV_CLOSE;
			plat_event(wm_wins[i], &ev);
		}
	/* Stay in graphics mode until init stops us. Replacing the server
	 * here would make the session launcher restore the text console. */
	power_start(cmd);
}

/* Edit > Show Clipboard: the clipboard's text in a note window, as the
 * Finder's Show Clipboard does; redrawn when the clipboard changes. The
 * desktop's font is ASCII: other MacRoman characters show as '?'. */
static const char *clip_window_text(void)
{
	static char text[1200];
	size_t n = 0, len = 0, pl = 0;
	const uint8_t *t = clip_flavor(DESK_CLIP_TEXT, &len);
	const char *more = clip_flavor(DESK_CLIP_PICT, &pl) ? " and a picture" : "";
	if (!clip_generation() || !clip_message(&pl)->count)
		snprintf(text, sizeof text, "The clipboard is empty.");
	else if (!t)
		snprintf(text, sizeof text, "The clipboard holds a picture (%u bytes).",
			 (unsigned)clip_bytes());
	else {
		n = snprintf(text, sizeof text, "Text, %u characters%s:\n\n", (unsigned)len, more);
		for (size_t i = 0; i < len && n < sizeof text - 4; i++) {
			uint8_t ch = t[i];
			text[n++] = ch == '\r' ? '\n' : ch == '\t' ? ' ' :
				    (ch >= 32 && ch < 127) ? ch : (ch == 0xd2 || ch == 0xd3) ? '"' :
				    (ch == 0xd4 || ch == 0xd5) ? '\'' : '?';
		}
		if (n >= sizeof text - 4)
			strcpy(text + n, "...");
		else
			text[n] = 0;
	}
	return text;
}

static void clip_window_update(void)
{
	if (clip_win)
		wm_note_set_text(clip_win, clip_window_text());
}

static int session_admin(void)
{
	gid_t groups[16];
	int ng = user_groups(groups, 16);
	for (int k = 0; k < ng; k++)
		if (groups[k] == 80) return 1;
	return !sess_uid;
}

#include "power_screen.h"
#include "users.h"
static int users_active(void) { return users.page != 0; }

/* Date & Time (administrators): the Linux clock, then the RTC in UTC. */
static int set_clock(time_t when)
{
	struct timeval tv = {when, 0};
	if (settimeofday(&tv, NULL)) return -1;
	wm_clock_set();	/* the menu bar's next minute moved */
	int fd = open("/dev/rtc0", O_WRONLY | O_CLOEXEC);
	if (fd < 0) fd = open("/dev/rtc", O_WRONLY | O_CLOEXEC);
	if (fd >= 0) {
		struct tm tm;
		struct rtc_time rt = {0};
		if (gmtime_r(&when, &tm)) {
			rt.tm_sec = tm.tm_sec; rt.tm_min = tm.tm_min; rt.tm_hour = tm.tm_hour;
			rt.tm_mday = tm.tm_mday; rt.tm_mon = tm.tm_mon; rt.tm_year = tm.tm_year;
			if (ioctl(fd, RTC_SET_TIME, &rt)) LOG("warning: cannot set the RTC");
		}
		close(fd);
	}
	LOG("clock set by uid %u", sess_uid);
	return 0;
}

/* ------------------------------------------- Sharing and Printers hooks
 * The panels validate, and these check again: the computer name and
 * printers.conf change only for an administrator and only to text that
 * parses. Work in the user's home runs in a child with the user's
 * credentials, so links there cannot point the server elsewhere. */
static int as_user(int (*fn)(void *), void *arg)
{
	if (!sess_uid) return fn(arg) ? 1 : 0;
	gid_t groups[16];
	int ng = user_groups(groups, 16);
	pid_t pid = fork();
	if (pid < 0) return -1;
	if (!pid) {
		if (setgroups(ng, groups) || setresgid(sess_gid, sess_gid, sess_gid) ||
		    setresuid(sess_uid, sess_uid, sess_uid) || getuid() != sess_uid)
			_exit(126);
		_exit(fn(arg) ? 1 : 0);
	}
	int status;
	pid_t r;
	do r = waitpid(pid, &status, 0); while (r < 0 && errno == EINTR);
	return r == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Replace path with text: a new file beside it, then rename. */
static int replace_file(int dir, const char *name, const char *text, size_t len, mode_t mode)
{
	char tmp[80];
	snprintf(tmp, sizeof tmp, ".%s.new", name);
	int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
	int ok = fd >= 0 && !fchmod(fd, mode) && write(fd, text, len) == (ssize_t)len && !fsync(fd);
	if (fd >= 0 && close(fd)) ok = 0;
	if (ok) ok = !renameat(dir, tmp, dir, name);
	if (!ok) unlinkat(dir, tmp, 0);
	return ok ? 0 : -1;
}

static int set_hostname(const char *name)
{
	if (!session_admin() || !panels_hostname_ok(name)) return -1;
	if (sethostname(name, strlen(name))) return -1;
	char text[72];
	int n = snprintf(text, sizeof text, "%s\n", name);
	int dir = open("/etc", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	int rc = dir >= 0 ? replace_file(dir, "hostname", text, n, 0644) : -1;
	if (dir >= 0) close(dir);
	LOG("computer name set to %s by uid %u%s", name, sess_uid, rc ? " (not saved in /etc/hostname)" : "");
	return 0;
}

static int write_printers(const char *text)
{
	PrintConf c;
	static char canonical[8192];
	if (!session_admin() || printconf_parse(&c, text) || printconf_format(&c, canonical, sizeof canonical) < 0)
		return -1;
	if (mkdir("/etc/macprint", 0755) && errno != EEXIST) return -1;
	int dir = open("/etc/macprint", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (dir < 0 || fstat(dir, &st) || st.st_uid != 0 || (st.st_mode & 022)) {
		if (dir >= 0) close(dir);
		return -1;
	}
	int rc = replace_file(dir, "printers.conf", canonical, strlen(canonical), 0644);
	close(dir);
	LOG("printers.conf %s by uid %u", rc ? "could not be written" : "written", sess_uid);
	return rc;
}

static struct { const char *name; char *text; int size, write, pipe; } user_io;
static int user_file_child(void *arg)
{
	(void)arg;
	int home = open(sess_home, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (home < 0) return 1;
	if (user_io.write) return replace_file(home, user_io.name, user_io.text, user_io.size, 0600);
	int fd = openat(home, user_io.name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return 1;
	ssize_t n = read(fd, user_io.text, user_io.size);
	close(fd);
	return n < 0 || (user_io.pipe >= 0 && write(user_io.pipe, user_io.text, n) != n);
}
static int user_file(const char *name, char *text, int size, int write)
{
	if (!*sess_home || strchr(name, '/')) return -1;
	user_io = (typeof(user_io)){name, text, size, write, -1};
	if (write) return as_user(user_file_child, NULL) ? -1 : 0;
	int p[2];
	if (size > 4096 || pipe2(p, O_CLOEXEC)) return -1;
	user_io.pipe = p[1];
	int rc = as_user(user_file_child, NULL), n = -1;
	close(p[1]);
	if (!rc) {
		/* Small enough to sit whole in the pipe. */
		fcntl(p[0], F_SETFL, O_NONBLOCK);
		n = read(p[0], text, size);
	}
	close(p[0]);
	return n < 0 ? -1 : n;
}

static int mkdir_child(void *path)
{
	char p[PC_PATH];
	snprintf(p, sizeof p, "%s", (const char *)path);
	for (char *c = p + 1; ; c++)
		if (*c == '/' || !*c) {
			char end = *c;
			*c = 0;
			if (mkdir(p, 0700) && errno != EEXIST) return 1;
			if (!end) return 0;
			*c = '/';
		}
}
static int user_mkdir(const char *path)
{
	return printconf_folder_ok(path) && !as_user(mkdir_child, (void *)path) ? 0 : -1;
}

/* macprintd reads the peer's uid from SO_PEERCRED, which records the
 * credentials of the task that connects. The server makes the socket and
 * a child with the user's credentials connects it. */
static struct sockaddr_un print_addr = {.sun_family = AF_UNIX, .sun_path = MACPRINT_SOCKET};
static int print_fd;
static int connect_child(void *arg)
{
	(void)arg;
	return connect(print_fd, (struct sockaddr *)&print_addr, sizeof print_addr) != 0;
}
static int print_connect(void)
{
	if (access(MACPRINT_SOCKET, F_OK)) return -1;
	print_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (print_fd < 0) return -1;
	struct timeval tv = {1, 0};
	setsockopt(print_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	setsockopt(print_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	if (as_user(connect_child, NULL)) {
		close(print_fd);
		return -1;
	}
	return print_fd;
}

static unsigned sharing_status(void)
{
	return (remote_available ? SHARE_REMOTE_INSTALLED : 0) | (remote_mode & (SSH_ON | SHARE_ON | INPUT_ON));
}

/* Energy Saver. Dimming uses a darker colour table; off uses a black
 * table, FBIOBLANK or black pixels, and no presents until it ends. A
 * screen whose colour table Linux cannot set (STATIC_PSEUDOCOLOR, macfb
 * without a palette writer, or a true-colour one) and macfb, which has no
 * FBIOBLANK, get black pixels. energy_blank: 1 FBIOBLANK, 2 black pixels
 * over an 8-bit screen the desktop draws on directly, repainted at wake. */
static int energy_blank;
static int energy_palette(int num, int den)
{
	if (fb_fix.visual != FB_VISUAL_PSEUDOCOLOR || display.console || wm_truecolor) return 0;
	uint16_t r[256], g[256], b[256];
	int count = fb_bpp <= 8 ? 1 << fb_bpp : 256;
	for (int i = 0; i < count; i++) {
		const uint8_t *rgb = display.rgb[i];
		r[i] = rgb[0] * num / den * 0x0101;
		g[i] = rgb[1] * num / den * 0x0101;
		b[i] = rgb[2] * num / den * 0x0101;
	}
	struct fb_cmap cmap = {0, count, r, g, b, NULL};
	return !ioctl(fb_fd, FBIOPUTCMAP, &cmap);
}
void plat_energy(int level)
{
	/* The screen in memory: no monitor to dim or blank (the desktop still
	 * stops painting while it is "off") */
	if (fb_fd < 0) {
		energy_level = level;
		LOG("energy saver: screen in memory %s", level == 2 ? "off" : level ? "dimmed" : "on");
		return;
	}
	if (level == 1) energy_palette(2, 5);
	else if (level == 2) {
		if (energy_palette(0, 1)) energy_blank = 0;
		else if (!ioctl(fb_fd, FBIOBLANK, FB_BLANK_NORMAL)) energy_blank = 1;
		else {
			energy_blank = 0;
			uint8_t *pix = fb_pixels();
			if (wm_truecolor) gfx_memset(pix, 0, (size_t)fb_fix.line_length * screen.h);
			else if (!shadow) {
				/* No copy of the screen to present from: black, the
				 * desktop's own index for it, which is the Mac
				 * palette's on a card Linux cannot reprogram */
				for (int y = 0; y < screen.h; y++)
					gfx_memset(pix + (size_t)y * fb_fix.line_length, C_BLACK, screen.w);
				energy_blank = 2;
			} else {
				/* One black row, read for every row of the screen. */
				uint8_t *row = malloc(screen.w);
				if (row) {
					memset(row, C_BLACK, screen.w);
					Surface black = screen;
					black.pix = row;
					black.stride = 0;
					display_present(&display, &black, pix, fb_fix.line_length, rect_make(0, 0, screen.w, screen.h));
					free(row);
				}
			}
		}
	} else {
		if (energy_blank == 1) ioctl(fb_fd, FBIOBLANK, FB_BLANK_UNBLANK);
		if (energy_level) set_palette(NULL);
		/* (energy_set presents from the shadow; without one, repaint) */
		if (energy_blank == 2) wm_redraw_all();
		energy_blank = 0;
	}
	energy_level = level;
	LOG("energy saver: screen %s", level == 2 ? "off" : level ? "dimmed" : "on");
}

/* Apply what the server owns, then tell every client to repaint. */
static void prefs_changed(unsigned groups)
{
	/* About: its colours may have changed; draw it whole now */
	about_nlines = -1;
	about_next = now_ms();
	if (groups & DESK_PREFS_KEYBOARD) {
		int delay = prefs_delay_ms[desk_prefs.v[P_REPEAT_DELAY]];
		unsigned rep[2] = {delay ? delay : 250, prefs_repeat_ms[desk_prefs.v[P_REPEAT_RATE]]};
		for (int i = 0; i < ninputs; i++) ioctl(inputs[i].fd, EVIOCSREP, rep);
	}
	if (groups & DESK_PREFS_CLOCK) {
		static char *system_tz;
		static int saved;
		if (!saved) {
			const char *tz = getenv("TZ");
			system_tz = tz ? strdup(tz) : NULL;
			saved = 1;
		}
		const char *tz = prefs_zone_tz[desk_prefs.v[P_ZONE]];
		if (!tz) tz = system_tz;
		if (tz) setenv("TZ", tz, 1);
		else unsetenv("TZ");
		tzset();
		/* wm_prefs_changed read the clock under the old zone: again */
		wm_clock_set();
	}
	struct desk_prefs p = desk_prefs;
	p.changed = groups;
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i]) send_msg(clients[i], &p, sizeof p, -1);
}

void plat_command(int cmd)
{
	VLOG("menu command %d", cmd);
	switch (cmd) {
	case CMD_USERS: case CMD_LOCK: case CMD_LOGOUT: case CMD_SWITCH_USER:
		users_open(cmd);
		break;
	case CMD_SHOWCLIP:
		if (clip_win)
			wm_select(clip_win);
		else
			clip_win = wm_note("Clipboard", clip_window_text(), 300, 160, -1, -1);
		break;
	case CMD_DISPLAY: display_open(); break;
	case CMD_MISSION: mission_open(); break;
	case CMD_DOCK: dock_prefs_open(); break;
	case CMD_PREFS ... CMD_PREFS + PANEL_COUNT - 1: panels_open(cmd - CMD_PREFS); break;
	case CMD_AUDIO: sound_open(); break;
	case CMD_SNAPSHOTS: spawn("desk snapshots"); break;
	case CMD_STARTUP_DISK: spawn("desk startup-disk"); break;
	case CMD_BOX: box_open(sess_uid, NULL, session_admin()); break;
	case CMD_REMOTE: remote_open(); break;
	case CMD_TCPIP: {
		tcp_open(session_admin());
		break;
	}
	case CMD_ABOUT:
		about_open();
		break;
	case CMD_PROFILER:
		spawn("system-profiler");
		break;
	case CMD_TERMINAL:
		spawn("deskterm");
		break;
	case CMD_BROWSER:
		spawn("deskweb");
		break;
	case CMD_CLOCK:
		spawn("deskclock");
		break;
	case CMD_README:
		spawn("desktext -t 'Read Me' /usr/share/desk/readme.txt");
		break;
	case CMD_NATIVE ... CMD_NATIVE + APPREG_MAX - 1: {
		/* Check the entry again: it may have changed since the menu opened. */
		AppEntry a;
		const char *name = native_apps[cmd - CMD_NATIVE];
		if (cmd - CMD_NATIVE >= native_count || appreg_get(name, &a)) {
			wm_note("Applications", "This application is no longer installed.", 260, 62, -1, -1);
			break;
		}
		char *argv[] = { a.exec, NULL };
		spawn_argv(argv);
		VLOG("started \"%s\" (%s)", a.name, a.exec);
		break;
	}
	case CMD_MACOS: {
		hide_boot_mac = 0; /* explicit request during boot */
		/* the Bluebox (macbox-start): the Mac window without a close
		 * box (macbox-run's Macs have one, and any title they like) */
		Win *mac = NULL;
		for (int i = 0; i < wm_nwins && !mac; i++)
			if (wm_wins[i]->cl && (wm_wins[i]->flags & DESK_WF_RAW) && (wm_wins[i]->flags & DESK_WF_NOCLOSE))
				mac = wm_wins[i];
		if (mac) {
			wm_select(mac);
		} else if (access("/usr/bin/macbox", X_OK)) {
			wm_note("Bluebox", "The Bluebox cannot start: macbox is not installed.", 280, 60, -1, -1);
		} else if (access("/etc/macbox/ROM", R_OK)) {
			char st[256] = "";
			FILE *f = fopen(ROM_NOTE_STATUS, "re");
			if (f) {
				size_t n = fread(st, 1, sizeof st - 1, f);
				st[n] = 0;
				fclose(f);
			}
			wm_note("Bluebox", rom_note_text(st), 360, 112, -1, -1);
		} else
			spawn("desk-macos");
		break;
	}
	case CMD_RESTART:
	case CMD_SHUTDOWN:
		power(cmd);
		break;
	}
}

/* Installed app Mac profiles eligible for background preloading. */
#define APPS_DIR "/etc/macbox/apps"

static int name_cmp(const void *a, const void *b) { return strcmp(a, b); }

void plat_panel_open(const char *name)
{
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if ((w->flags & (DESK_WF_RAW | DESK_WF_NOCLOSE)) != (DESK_WF_RAW | DESK_WF_NOCLOSE)) continue;
		wm_select(w);
		char *argv[] = { "/usr/bin/mactool", "panel", "--mac", (char *)name, NULL };
		spawn_argv(argv);
		return;
	}
	wm_note("Control Panels", "Start the Bluebox to open this panel.", 260, 62, -1, -1);
}

static int preload_profiles(char names[][DESK_TITLE_LEN], int max)
{
	DIR *d = opendir(APPS_DIR);
	int n = 0;
	struct dirent *e;
	while (d && n < max && (e = readdir(d)) != NULL) {
		char path[300];
		struct stat st;
		snprintf(path, sizeof path, APPS_DIR "/%s", e->d_name);
		/* as macbox-app takes them: a regular file (not a link), root's,
		 * that only root can write */
		if (!route_app_ok(e->d_name) || lstat(path, &st) < 0 || !S_ISREG(st.st_mode) ||
		    st.st_uid != 0 || (st.st_mode & (S_IWGRP | S_IWOTH)))
			continue;
		memcpy(names[n++], e->d_name, strlen(e->d_name) + 1);	/* (at most 15 characters) */
	}
	if (d)
		closedir(d);
	qsort(names, n, DESK_TITLE_LEN, name_cmp);
	return n;
}

/* Queue each installed profile at most once per desktop session. User
 * preference and resource checks run outside the compositor. Reset the
 * idle deadline on real input, including between jobs. */
static struct {
	char apps[32][DESK_TITLE_LEN];
	int next, count, retry;
	pid_t child;
	uint32_t idle;
} preload;

static void dispatch_input(const struct pollfd *pf)
{
	for (int i = 0; i < ninputs; i++)
		if (pf[i].revents & POLLIN) {
			preload.idle = now_ms() + 30000;
			handle_input(&inputs[i]);
		}
}

/* Bound the work ahead of a newly arrived report without calling the
 * window manager recursively. Keep keyboard modifiers in device order. */
static uint32_t input_checkpoint(struct pollfd *pf, uint32_t *last)
{
	uint32_t now = now_ms();
	if (!nmice || now - *last < 4) return now;
	*last = now;
	if (poll(pf, ninputs, 0) > 0) {
		dispatch_input(pf);
		return now_ms();
	}
	return now;
}

static void preload_tick(uint32_t now)
{
	if (preload.child || preload.next >= preload.count || users.page ||
	    (int)(now - preload.idle) < 0) return;
	preload.idle = now + 30000;
	char *app = preload.apps[preload.next++];
	char key[DESK_APP_LEN+2];
	snprintf(key, sizeof key, "p-%.15s", app);
	if (box_shared(sess_uid, key, 0)) { preload.retry = 0; return; }
	char *args[] = {"/usr/bin/desk", "snapshots", "--auto", app, NULL};
	pid_t pid = spawn_argv(args);
	if (pid > 0) preload.child = pid;
}

/* preload_tick's next turn, which the loop used to reach through the
 * menu-bar clock's wakeup each second. */
static int preload_timeout(uint32_t now, int timeout)
{
	if (preload.child || preload.next >= preload.count || users.page) return timeout;
	int t = (int)(preload.idle - now);
	if (t < 0) t = 0;
	return timeout < 0 || t < timeout ? t : timeout;
}

static void dump_stats(void)
{
	LOG("stats: %d windows, pointer %d,%d, rss %ld K", wm_nwins, wm_ptr_x, wm_ptr_y, rss_kb(getpid()));
	log_mouse_queue();
	if (input_hint_on > 0) LOG("  input hint: %u bursts%s", input_hint_bursts, input_hint.shown ? ", shown" : "");
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		LOG("  window %d \"%s\" at %d,%d %dx%d%s%s polls %u avg %u us rows %u keys %u buttons %u moves %u"
		    " pages %u clean %u direct %u delay %u ms%s%s",
		    w->id, w->title, w->content.x0, w->content.y0, w->bw, w->bh, w == wm_front() ? " front" : "",
		    (w->flags & DESK_WF_POLL) ? " poll" : "", w->polls, w->polls ? w->poll_us / w->polls : 0,
		    w->poll_rows, w->ev_keys, w->ev_buttons, w->ev_moves, w->page_polls, w->clean_polls,
		    w->direct_rows, w->poll_delay, w->dirty_pages ? " PMMU" : "", wm_fullscreen(w) ? " fullscreen" : "");
	}
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i])
			LOG("  client %s pid %d rss %ld K dropped %u", clients[i]->name, clients[i]->pid,
			    rss_kb(clients[i]->pid), clients[i]->dropped);
	LOG("  sound: %s, %u guest blocks mixed, %u dropped (queue full), %u gaps, %u late ticks"
	    " (max %u ms), %u resyncs, device %u written %u refused",
	    quadra_pcm >= 0 ? "Quadra speaker" : sound.fd >= 0 ? "QEMU bridge" : "no output",
	    sound.st.mixed, sound.st.full, sound.st.gaps, sound.st.late, sound.st.max_late,
	    sound.st.resync, sound.st.written, sound.st.refused);
	errno = 0;
	int held = getpriority(PRIO_PROCESS, 0);
	LOG("  sound priority: %s, desk nice %d (at start %d, now %d), %u raised, %u dropped,"
	    " %u without a tick thread",
	    sound_priority_enabled(now_ms()) && desk_held_nice <= DESK_NICE ? "on" : "off",
	    desktop_nice, desk_held_nice, held == -1 && errno ? 0 : held, sound_rungs.raised,
	    sound_rungs.dropped, sound_rungs.no_tick);
	LOG("  launch boosts: %u started, %u shown, %u timed out, %u closed unshown, %u switched off",
	    launch_boosts.started, launch_boosts.shown, launch_boosts.timeout, launch_boosts.gone, launch_boosts.off);
}

/* ---------------------------------------------------------------- main */

/* A crash must not leave the console in graphics mode with a frozen
 * picture (keys would then go to tty1 unseen) */
static void on_fatal(int sig)
{
	if (tty_fd >= 0)
		ioctl(tty_fd, KDSETMODE, KD_TEXT);
	signal(sig, SIG_DFL);
	raise(sig);
}

/* Only the kernel can say when the disks and hardware have stopped.
 * A Shut Down or Restart chosen here put the screen up already
 * (power_start): leave it as it is, so it does not flicker. A shutdown
 * from elsewhere (a shell) draws it now, without the pole. */
static void shutdown_screen(void)
{
	if (power_shown.on) return;
	Rect full = rect_make(0, 0, screen.w, screen.h);
	set_palette(NULL);
	gfx_set_clip(&screen, full);
	power_draw(&screen, 0, -1);
	plat_present(full);
}

/* The handler sets a flag and writes a byte here, so a signal that comes
 * while desk is busy outside poll() still ends the next poll at once. The
 * loop can sleep up to a minute on a quiet desktop, so without this a
 * child's exit or a SIGTERM could wait that long. */
static int signal_pipe[2] = { -1, -1 };

static void on_signal(int sig)
{
	int saved = errno;
	if (sig == SIGUSR1) dump_flag = 1;
	else if (sig == SIGCHLD) child_flag = 1;
	else quit_flag = 1;
	if (signal_pipe[1] >= 0) (void)!write(signal_pipe[1], "", 1);
	errno = saved;
}

static void signal_pipe_drain(void)
{
	char buf[64];
	while (read(signal_pipe[0], buf, sizeof buf) > 0)
		;
}

/* A timer on the wall clock that the kernel cancels when the clock is set
 * (Date & Time, set-clock's NTP step at boot, anything calling
 * settimeofday): the menu-bar clock then reads the time again at once,
 * instead of at the minute it worked out from the old time. */
#ifndef TFD_TIMER_CANCEL_ON_SET
#define TFD_TIMER_CANCEL_ON_SET (1 << 1)
#endif
static int clock_step_fd = -1;

static void clock_step_arm(void)
{
	struct timespec wall;
	if (clock_step_fd < 0 || clock_gettime(CLOCK_REALTIME, &wall)) return;
	struct itimerspec its = { .it_value = { wall.tv_sec + 365L * 86400, 0 } };
	if (timerfd_settime(clock_step_fd, TFD_TIMER_ABSTIME | TFD_TIMER_CANCEL_ON_SET, &its, NULL)) {
		close(clock_step_fd);
		clock_step_fd = -1;
	}
}

static void clock_step_service(void)
{
	uint64_t ticks;
	if (read(clock_step_fd, &ticks, sizeof ticks) < 0 && errno == EAGAIN) return;
	/* ECANCELED: the clock was set; a value: a year went by. Either way. */
	wm_clock_set();
	clock_step_arm();
}

int desk_server_main(int argc, char **argv)
{
	hide_boot_mac = getenv("DESK_HIDE_BOOT_MAC") != NULL;
	desk_argv = argv;
	const char *fbdev = "/dev/fb0", *session = NULL;
	int opt, boot = 0, login = 0;
	while ((opt = getopt(argc, argv, "BbvRLu:s:S:f:")) != -1)
		switch (opt) {
		case 'L': login = 1; break;
		case 'B': boot = 2; break;
		case 'b': boot = 1; break;
		case 'R':
			console_graphics(0);
			return 0;
		case 'u':
			if (!lookup_user(optarg) || sess_uid == 0) {
				fprintf(stderr, "desk: -u %s: no such user (or root)\n", optarg);
				return 2;
			}
			if (argv[optind-1] == optarg) desk_user = &argv[optind-1];
			break;
		case 'v': verbose = 1; break;
		case 's': session = optarg; break;
		case 'S': sock_path = optarg; break;
		case 'f': fbdev = optarg; break;
		default:
			fprintf(stderr, "usage: desk [-b] [-v] [-u user] [-s session] [-S socket] [-f fbdev] | desk -B | desk -R\n");
			return 2;
		}
	setvbuf(stderr, NULL, _IOLBF, 0);
	palette_init();
	/* No monitor (fb_absent): a screen in memory for Remote Access
	 * (fb_memory), not for the boot splash. DESK_HEADLESS=0 keeps the old exit and
	 * takes any screen; DESK_HEADLESS=1 or -f none skips the device. */
	const char *headless = getenv("DESK_HEADLESS");
	int fallback = !headless || strcmp(headless, "0");
	if ((headless && !strcmp(headless, "1")) || !strcmp(fbdev, "none")) {
		if (fb_memory(!strcmp(fbdev, "none") ? "-f none" : "DESK_HEADLESS=1") < 0)
			return 1;
	} else if (fb_init(fbdev, fallback) < 0 &&
	           (!fallback || !fb_absent || boot == 2 || fb_memory(fb_why) < 0)) {
		fb_release();
		return 1;
	}
	if (login && (session || sess_uid || boot || strcmp(sock_path, DESK_SOCKET_DEFAULT) ||
	              screen.w < UW || screen.h < UH)) return 2;
	/* No program runs as a user whose password is empty: the first-
	 * password step comes first (users.h, docs/accounts.md). Until then
	 * no socket (no client, no macbox-start or macbox-boot for this
	 * user), no session file, no preloading, no Remote Access. */
	int first = boot != 2 && sess_uid && no_password(sess_name);
	if (first) {
		LOG("first password: %s has no password; asking for one before the session", sess_name);
		if (screen.w < UW || screen.h < UH) {
			LOG("first password: the screen is too small for the step; not starting the session");
			return 2;
		}
	}
	if (!login && !first && boot != 2 && listen_init() < 0)
		return 1;
	/* (a session's desk: the console login may go on, it finds the socket) */
	if (!login && !first && boot != 2 && session && !strcmp(sock_path, DESK_SOCKET_DEFAULT))
		unlink(FIRST_MARK);
	struct sigaction sa = { 0 };
	sa.sa_handler = on_signal;
	sa.sa_flags = SA_NOCLDSTOP;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGHUP, &sa, NULL);
	sigaction(SIGUSR1, &sa, NULL);
	if (pipe2(signal_pipe, O_CLOEXEC | O_NONBLOCK)) signal_pipe[0] = signal_pipe[1] = -1;
	clock_step_fd = timerfd_create(CLOCK_REALTIME, TFD_CLOEXEC | TFD_NONBLOCK);
	clock_step_arm();
	sigaction(SIGCHLD, &sa, NULL);
	child_flag = 1; /* reap clients that exited during a desktop exec */
	signal(SIGPIPE, SIG_IGN);
	/* (no monitor: the text console has nothing to give up) */
	if (!fb_in_memory()) console_graphics(1);
	struct sigaction fa = { 0 };
	fa.sa_handler = on_fatal;
	sigaction(SIGSEGV, &fa, NULL);
	sigaction(SIGBUS, &fa, NULL);
	sigaction(SIGILL, &fa, NULL);
	sigaction(SIGFPE, &fa, NULL);
	sigaction(SIGABRT, &fa, NULL);
	/* rcS paints once before services start. Leave the VT in graphics
	 * mode for the session, without holding memory or a socket open. */
	if (boot == 2) {
		set_palette(NULL);
		startup_draw(&screen);
		plat_present(rect_make(0, 0, screen.w, screen.h));
		return 0;
	}
	input_priority_init();
	set_depth(box_depth());
	if (!boot || first || fb_bpp < 8 || display.gray) set_palette(NULL);
	input_init();
	mission_init(sess_uid);
	dock_prefs_init(sess_uid);
	{
		static PanelHooks hooks = {session_admin, set_clock, prefs_changed, set_hostname, write_printers,
					   user_file, user_mkdir, print_connect, sharing_status, sound_alert};
		hooks.home = sess_home;
		panels_init(sess_uid, &hooks);
	}
	wm_effects = !getenv("DESK_NO_EFFECTS");
	/* Keep lightweight Space and overview outlines on low-overhead images. */
	wm_space_outline = !wm_effects && !access("/etc/desk/low-overhead", F_OK) &&
	                   !getenv("DESK_NO_SPACE_OUTLINE");
	use_dirty_pages = !getenv("DESK_NO_PMMU") && access("/etc/desk/no-pmmu", F_OK) != 0;
	wm_quiet_front = quiet_front_switch();
	display_switches();
	/* The minimised start (docs/performance-030.md): each part has its
	 * own switch. */
	wm_zoom_pacing = !getenv("DESK_NO_ZOOM_PACING") && access("/etc/desk/no-zoom-pacing", F_OK) != 0;
	display_runs = !getenv("DESK_NO_PRESENT_RUNS") && access("/etc/desk/no-present-runs", F_OK) != 0;
	if (!wm_zoom_pacing || !display_runs)
		LOG("minimised start: zoom pacing %s, 1-bit runs %s", wm_zoom_pacing ? "on" : "off",
		    display_runs ? "on" : "off");
	/* Direct drawing hands a Mac the frame buffer descriptor, which desk
	 * cannot take back from a Mac that misbehaves: opt in only
	 * (docs/desktop.md "Direct drawing"). no-direct-fb still wins. */
	wm_direct_on = (getenv("DESK_DIRECT_FB") || access("/etc/desk/direct-fb", F_OK) == 0) &&
	               !getenv("DESK_NO_DIRECT_FB") && access("/etc/desk/no-direct-fb", F_OK) != 0;
	/* After the first-password step: a splash that moves, not a still one */
	int welcome = getenv("DESK_WELCOME") != NULL;
	unsetenv("DESK_WELCOME");
	if (welcome && !first) wm_welcome(sess_name);
	int bluebox_start = session && sess_uid && !first && !login && boot != 2 && bluebox_at_login();
	if ((boot || welcome || bluebox_start) && !first)
		wm_startup(&screen, now_ms(), getenv("DESK_SPLASH_PAINTED") != NULL);
	else wm_init(&screen);
	pin_hot();
	pin_trace.on = getenv("DESK_PIN_TRACE") || access("/etc/desk/pin-trace", F_OK) == 0;
	LOG("running, socket %s, rss %ld K", first ? "none (first password)" : sock_path, rss_kb(getpid()));
	if (session && !first) {
		run_session(session);
		if (bluebox_start) bluebox_login(now_ms());
	}

	if (session && sess_uid && !first && access("/etc/macbox/ROM", R_OK) == 0) {
		FILE *mounts = fopen("/proc/mounts", "re");
		char line[512];
		while (mounts && fgets(line, sizeof line, mounts))
			if (!strncmp(line, "/dev/", 5) && strstr(line, " / ") && strstr(line, " rw,")) {
				preload.count = preload_profiles(preload.apps, 32);
				preload.idle = now_ms() + 30000;
				break;
			}
		if (mounts) fclose(mounts);
	}
	if (first) first_open(1, NULL);
	else if (login) user_page(U_LOGIN);
	else sound_init();
	if (first) remote_policy(0);	/* SSH and screen sharing off until then */
	else remote_init();
	while (!quit_flag) {
		update_mac_priority();
		update_quiet_hint(0);
		update_input_hint(0);
		pin_trace_tick(0);
		struct pollfd pf[4 + MAX_INPUTS + MAX_CLIENTS];
		int slot_of[MAX_CLIENTS], n = 0;
		pf[n++] = (struct pollfd){ listen_fd, POLLIN, 0 };
		for (int i = 0; i < ninputs; i++)
			pf[n++] = (struct pollfd){ inputs[i].fd, POLLIN, 0 };
		int first_client = n;
		for (int i = 0; i < MAX_CLIENTS; i++)
			if (clients[i]) {
				slot_of[n - first_client] = i;
				pf[n++] = (struct pollfd){ clients[i]->fd, POLLIN, 0 };
			}
		uint32_t now = now_ms();
		int timeout = sound_timeout(now, tcp_timeout(now, wm_timeout(now)));
		timeout = about_timeout(now, timeout);
		timeout = preload_timeout(now, timeout);
		if (remote_starting && (timeout < 0 || timeout > 1000)) timeout = 1000;
		timeout = input_timeout(now, launch_boost_timeout(now, sound_priority_timeout(now, timeout)));
		timeout = quiet_hint_timeout(&quiet_hint, now, quiet_hold_ms, timeout);
		timeout = input_hint_timeout(&input_hint, now, input_hold_ms, timeout);
		timeout = users_timeout(now, timeout);
		if (pin_trace.pending && (timeout < 0 || timeout > 1000)) timeout = 1000;
		if (bluebox_old_until && (timeout < 0 || timeout > 1000)) timeout = 1000;
		pf[n] = remote_poll();
		pf[n + 1] = (struct pollfd){ signal_pipe[0], POLLIN, 0 };
		pf[n + 2] = (struct pollfd){ clock_step_fd, POLLIN, 0 };
		/* a flag set since the last poll: don't sleep on it */
		if (child_flag || quit_flag || dump_flag) timeout = 0;
		int r = poll(pf, n + 3, timeout);
		if (r > 0 && pf[n + 1].revents) signal_pipe_drain();
		if (r > 0 && pf[n + 2].revents) clock_step_service();
		/* Service physical events before reaping children, reading
		 * /proc, encoding remote pixels or processing client redraws. */
		uint32_t input_checked = now_ms();
		if (r > 0 && pin_trace.on)
			for (int i = 0; i < ninputs; i++)
				if (pf[1 + i].revents) {
					pin_trace_tick(1);
					break;
				}
		if (r > 0) dispatch_input(pf + 1);
		if (child_flag) {
			child_flag = 0;
			int status;
			pid_t child;
			while ((child = waitpid(-1, &status, WNOHANG)) > 0) {
				if (child == preload.child) {
					int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
					VLOG("snapshot check %s exited %d", preload.apps[preload.next-1], rc);
					preload.child = 0;
					/* Retry a transient resource shortage once after another idle period. */
					if (rc == 75 && !preload.retry) { preload.next--; preload.retry = 1; }
					else preload.retry = 0;
					preload.idle = now_ms() + 30000;
				}
				if (child == ssh_pid) {
					ssh_pid = 0;
					remote_apply(0);
					remote_wake_watch();
					/* remote-ssh-watch starts its own server while the
					 * switch is still on (the policy file says so) */
					remote_error = access("/usr/sbin/remote-ssh-watch",X_OK) ?
						"SSH stopped. Check the desktop log." :
						"SSH stopped. The backup server takes over.";
					remote_draw();
				}
				if (child == bluebox_pid) {
					bluebox_pid = 0;
					LOG("bluebox: its supervisor (started at login) exited, status %d%s",
					    WIFEXITED(status) ? WEXITSTATUS(status) : WTERMSIG(status),
					    WIFEXITED(status) ? "" : " (signal)");
					wm_bluebox_exited(WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : 0,
					                  WIFSIGNALED(status) ? WTERMSIG(status) : 0);
				}
				tcp_reaped(child, status);
				users_reaped(child, status);
			}
		}
		if (dump_flag) {
			dump_flag = 0;
			dump_stats();
		}
		if (r > 0) {
			input_checkpoint(pf + 1, &input_checked);
			if (pf[n].revents) remote_service(pf[n],now_ms());
			if (pf[0].revents & POLLIN)
				accept_client();
			for (int i = first_client; i < n; i++)
				if (pf[i].revents & (POLLIN | POLLHUP | POLLERR)) {
					input_checkpoint(pf + 1, &input_checked);
					int slot = slot_of[i - first_client];
					if (clients[slot])
						client_message(slot);
				}
		}
		/* Reuse the checkpoint's clock read unless it handled input. */
		now = input_checkpoint(pf + 1, &input_checked);
		remote_started();
		/* A block already due goes out before compositing (desk_audio.h). */
		if (sound_due(now)) sound_tick(now);
		wm_tick(now);
		now = input_checkpoint(pf + 1, &input_checked);
		users_tick(now);
		bluebox_login_tick(now);
		{	/* the login's wait is over: the Bluebox's next window
			 * (a restart) is shown again, as before the wait */
			int had;
			if (wm_bluebox_ended(&had) && had) hide_boot_mac = 0;
		}
		preload_tick(now);
		tcp_tick(now);
		sound_tick(now);
		about_tick(now);
	}
	for (int i = 0; i < wm_nwins; i++) {
		Client *c = wm_wins[i]->cl;
		if (!c || !c->manage_nice) continue;
		mac_priority(wm_wins[i], c->launch_nice);
		sound_threads_reset(c);
		if (c->boost.state == BOOST_ON) launch_boost_reset_threads(c);
	}
	remote_apply(0);
	update_quiet_hint(1);
	update_input_hint(1);
	LOG("quitting");
	for (int i = 0; i < ninputs; i++)
		ioctl(inputs[i].fd, EVIOCGRAB, 0);
	if (access("/run/desk/shutdown", F_OK) == 0)
		shutdown_screen();
	else
		console_graphics(0);
	unlink(sock_path);
	return 0;
}
