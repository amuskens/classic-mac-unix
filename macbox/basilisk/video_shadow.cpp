/*
 *  video_shadow.cpp - screen depths below the surface's own
 *  (docs/desktop.md "Lower screen depths")
 *
 *  Both video drivers hand QuickDraw the real screen: a desktop window's
 *  buffer at 8, 16 or 32 bits per pixel, or the frame buffer. That is one
 *  depth. Speedometer's 1-, 2- and 4-bit tests and old programs that insist
 *  on black and white or 16 colours need the depths a Quadra's built-in
 *  video has, so the drivers also offer the indexed depths below their own:
 *  1, 2 and 4 bpp, and 8 bpp on a 16- or 32-bit surface.
 *
 *  At one of those depths QuickDraw draws into a private "shadow" buffer and
 *  a thread here copies what changed to the real screen (shadow_expand.h).
 *  At the native depth nothing in this file runs: QuickDraw draws straight
 *  to the screen as before and the thread sleeps on a condition variable.
 *
 *  Which thread: a dedicated one. The drivers' input threads must answer
 *  the mouse within a tick and a full pass can take tens of milliseconds on
 *  a 68040, and the tick thread paces the Mac's clock. The thread limits
 *  itself instead of relying on a priority: after a pass that took time t
 *  it sleeps for at least SHADOW_REST * t, so it takes at most
 *  1 / (SHADOW_REST + 1) of the processor however much of the screen
 *  changes, and no more than SHADOW_HZ passes run per second. While the
 *  screen does not change the interval grows by half each pass up to a
 *  quarter of a second, so an idle Mac pays for four comparisons of the
 *  shadow per second; a change, a key or a mouse movement (ShadowPoke, from
 *  the input threads) brings the full rate back at once.
 *
 *  Colours. On an 8-bit surface shadow pixel values become the same index
 *  numbers and the Mac's 2, 4 or 16 colours go to the surface's palette as
 *  for the native depth (the driver's set_palette). On a 16- or 32-bit
 *  surface they are converted here, and a palette change repaints the
 *  screen.
 *
 *  Snapshots are refused in a shadow depth (ScreenSnapshotSave): the Mac's
 *  screen address would be the shadow's.
 *
 *  Part of macbox. GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <sys/mman.h>

#include "cpu_emulation.h"
#include "video_shadow.h"
#include "shadow_expand.h"

static const int SHADOW_HZ = 30;		// passes per second at most (MACBOX_SHADOW_HZ)
static const int SHADOW_REST = 9;		// sleep this many times a pass's duration
static const int64 QUIET_NS = 250000000;	// between checks of a screen that stopped changing
static const size_t SLACK = 65536;		// after the shadow: the ROM's screen fill runs past the end

static shadow_surface surf;
static video_depth native_depth;
static bool (*in_background)(void);
static uint8 *shadow_buf, *prev_buf;
static size_t shadow_len;			// pixel bytes (without the slack)
static int min_interval_ns;

// pass_lock: the thread holds it for a whole pass. The Mac thread takes it
// only to change depth, so a switch waits for a pass in progress to end and
// nothing is written to the screen after ShadowSwitch returns.
static pthread_mutex_t pass_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pass_wake;
static pthread_t thread;
static bool thread_active;
static bool cancel;				// under pass_lock
static int active_bits;				// under pass_lock; 0 = native
static volatile int active_bits_now;		// the same, for readers without the lock
static uint32 active_stride;
static bool repaint;				// under pass_lock: write every row
static bool held;				// under pass_lock: ShadowHold, the thread writes nothing
static volatile int resting;			// the thread is on a long interval: ShadowPoke wakes it
static volatile int poked;
static shadow_map map;				// the thread's (and ShadowSwitch's, under pass_lock)

// What the thread cost at the depth being left, for the log (under pass_lock)
static struct { int64 since, busy_ns; uint32 passes, drawn; uint64 rows; } stats;

// The Mac's colours for a direct-colour surface. pal_lock is held only to
// copy them, so set_palette never waits for a pass.
static pthread_mutex_t pal_lock = PTHREAD_MUTEX_INITIALIZER;
static uint8 pal_rgb[256 * 3];
static bool pal_new;

static void load_colors(const uint8 *rgb)	// pass_lock held, a shadow depth
{
	uint32 color[256];
	const int n = 1 << active_bits, bytes = surf.bpp / 8;
	for (int i = 0; i < n; i++)
		color[i] = bytes == 1 ? (uint32)i : shadow_pixel(bytes, rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2]);
	shadow_map_set(&map, active_bits, bytes, color, n);
}

// Elapsed, not CPU, time: m68k has no fine scheduler clock, so a thread that
// wakes on a timer tick and runs for less than one is charged nothing. Time
// spent waiting for the processor counts as the pass's too, which only makes
// the thread rest longer while the Mac is busy.
static int64 now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

static void log_stats(void)		// pass_lock held, leaving a shadow depth
{
	int64 total = now_ns() - stats.since;
	if (!stats.passes || total <= 0)
		return;
	printf("macbox: shadow screen at %d bpp: %u passes in %.1f s (%u found changes, %llu rows written), "
	       "%u us per pass, %.1f%% of the time\n", active_bits, (unsigned)stats.passes, total / 1e9,
	       (unsigned)stats.drawn, (unsigned long long)stats.rows,
	       (unsigned)(stats.busy_ns / stats.passes / 1000), 100.0 * stats.busy_ns / total);
}

// One pass: the Mac's new colours if there are any, then every changed row
// (pass_lock held, a shadow depth). Returns the surface rows written.
static int shadow_pass(void)
{
	if (surf.bpp != 8) {
		uint8 rgb[sizeof pal_rgb];
		pthread_mutex_lock(&pal_lock);
		bool fresh = pal_new;
		pal_new = false;
		if (fresh) memcpy(rgb, pal_rgb, sizeof rgb);
		pthread_mutex_unlock(&pal_lock);
		if (fresh) {
			load_colors(rgb);
			repaint = true;
		}
	}
	int rows = shadow_update(&map, shadow_buf, prev_buf, active_stride, surf.base, surf.stride,
	                         surf.width, surf.height, repaint);
	repaint = false;
	return rows;
}

static void *shadow_func(void *arg)
{
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, NULL);

	int64 idle_ns = 0;			// grows while nothing changes
	pthread_mutex_lock(&pass_lock);
	while (!cancel) {
		// Native depth: nothing to do until a switch. Held: the screen is
		// somebody else's until ShadowHold(false).
		if (!active_bits || held) {
			pthread_cond_wait(&pass_wake, &pass_lock);
			idle_ns = 0;
			continue;
		}
		int64 t0 = now_ns();
		int rows = shadow_pass();
		int64 ns = now_ns() - t0;
		stats.passes++;
		stats.busy_ns += ns;
		stats.rows += rows;
		if (rows) stats.drawn++;
		ns *= SHADOW_REST;
		if (ns < min_interval_ns) ns = min_interval_ns;
		if (ns > 2000000000) ns = 2000000000;
		// Input ends a long interval: the Mac is about to draw. The next
		// pass still waits out the ordinary interval, counted from here.
		if (__atomic_exchange_n(&poked, 0, __ATOMIC_SEQ_CST) || rows)
			idle_ns = 0;
		else if (in_background && in_background())
			idle_ns = QUIET_NS;
		else
			idle_ns = idle_ns ? (idle_ns * 3 / 2 < QUIET_NS ? idle_ns * 3 / 2 : QUIET_NS) : min_interval_ns;
		for (bool first = true; !cancel && active_bits; first = false) {
			int64 wait = first && idle_ns > ns ? idle_ns : ns;
			struct timespec until;
			clock_gettime(CLOCK_MONOTONIC, &until);
			wait += until.tv_nsec;
			until.tv_sec += wait / 1000000000;
			until.tv_nsec = wait % 1000000000;
			// ShadowPoke sets poked, then reads resting; here it is the
			// other way round, so one of the two sees the other.
			__atomic_store_n(&resting, first && idle_ns > ns, __ATOMIC_SEQ_CST);
			int r = 0;
			if (!first || !__atomic_load_n(&poked, __ATOMIC_SEQ_CST))
				// (a depth switch, ShadowExit or ShadowPoke ends the wait early)
				r = pthread_cond_timedwait(&pass_wake, &pass_lock, &until);
			__atomic_store_n(&resting, 0, __ATOMIC_SEQ_CST);
			if (r != 0 || !first || !__atomic_load_n(&poked, __ATOMIC_SEQ_CST))
				break;		// time for a pass (or a new depth)
			idle_ns = 0;		// poked out of a long interval: a short one, then look
			__atomic_store_n(&poked, 0, __ATOMIC_SEQ_CST);
		}
	}
	pthread_mutex_unlock(&pass_lock);
	return NULL;
}

bool ShadowInit(const shadow_surface &s, const video_mode &native, vector<video_mode> &modes,
                bool (*background)(void), unsigned page_offset)
{
	page_offset &= 4095 & ~3u;	// (long words stay aligned)
	if ((s.bpp != 8 && s.bpp != 16 && s.bpp != 32) || !s.width || !s.height || shadow_buf)
		return false;
	// 16- and 32-bit pixels are stored as whole words
	if (s.bpp != 8 && (((uintptr)s.base | s.stride) & (s.bpp / 8 - 1)))
		return false;
	const int top = s.bpp == 8 ? 4 : 8;	// deepest shadow depth
	size_t len = (size_t)shadow_stride(s.width, top) * s.height;
	size_t map_len = (len + SLACK + 4095) & ~(size_t)4095;
	// One mapping for the life of the Mac: Mac OS keeps the address
	const size_t total = 2 * map_len + 4096;	// (room for page_offset)
	uint8 *p = (uint8 *)mmap(NULL, total, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		perror("macbox: lower screen depths: no memory for the shadow screen");
		return false;
	}
	pthread_condattr_t ca;
	pthread_condattr_init(&ca);
	pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
	pthread_cond_init(&pass_wake, &ca);
	pthread_condattr_destroy(&ca);
	surf = s;
	native_depth = native.depth;
	in_background = background;
	int hz = SHADOW_HZ;
	const char *e = getenv("MACBOX_SHADOW_HZ");
	if (e && atoi(e) >= 1 && atoi(e) <= 60) hz = atoi(e);
	min_interval_ns = 1000000000 / hz;
	cancel = false;
	active_bits = active_bits_now = 0;
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	thread_active = pthread_create(&thread, &attr, shadow_func, NULL) == 0;
	pthread_attr_destroy(&attr);
	if (!thread_active) {
		munmap(p, total);
		pthread_cond_destroy(&pass_wake);
		return false;
	}
	shadow_buf = p + page_offset;
	prev_buf = p + map_len + 4096;
	shadow_len = len;

	for (int bits = 1; bits <= top; bits *= 2) {
		video_mode m = native;
		m.depth = DepthModeForPixelDepth(bits);
		m.bytes_per_row = shadow_stride(s.width, bits);
		modes.push_back(m);
	}
	printf("macbox: lower screen depths: 1 to %d bpp through a shadow screen at 0x%08x (at most %d updates/s)\n",
	       top, (unsigned)Host2MacAddr(shadow_buf), hz);
	return true;
}

uint32 ShadowSwitch(const video_mode &mode)
{
	if (!shadow_buf)
		return 0;
	pthread_mutex_lock(&pass_lock);
	const size_t surf_len = (size_t)surf.stride * surf.height;
	if (active_bits) log_stats();
	memset(&stats, 0, sizeof stats);
	stats.since = now_ns();
	if (mode.depth == native_depth) {
		// The shadow's last picture must not stay up as native pixels.
		// (Basilisk has just made the palette gray; Mac OS repaints.)
		if (active_bits) memset(surf.base, 0, surf_len);
		active_bits = 0;
	} else {
		active_bits = 1 << mode.depth;
		active_stride = mode.bytes_per_row;
		size_t n = (size_t)active_stride * surf.height;
		if (n > shadow_len) n = shadow_len;	// (cannot happen: ShadowInit made the modes)
		memset(shadow_buf, 0, n);
		memset(prev_buf, 0, n);
		// Gray until the Mac sets its colours, as Basilisk's set_gray_palette
		// does for the native depth (it ran before this switch)
		uint8 gray[sizeof pal_rgb];
		memset(gray, 127, sizeof gray);
		pthread_mutex_lock(&pal_lock);
		pal_new = false;
		pthread_mutex_unlock(&pal_lock);
		load_colors(gray);
		repaint = true;
	}
	__atomic_store_n(&active_bits_now, active_bits, __ATOMIC_RELEASE);
	pthread_cond_signal(&pass_wake);
	uint32 base = Host2MacAddr(active_bits ? shadow_buf : surf.base);
	pthread_mutex_unlock(&pass_lock);
	printf("macbox: screen depth %d bpp%s\n", 1 << mode.depth, active_bits ? " (shadow screen)" : "");
	return base;
}

bool ShadowPalette(const uint8 *pal, int num)
{
	// Only the Mac thread changes depth, and it is the caller
	if (!active_bits_now || surf.bpp == 8 || num <= 0)
		return false;
	if (num > 256) num = 256;
	pthread_mutex_lock(&pal_lock);
	memcpy(pal_rgb, pal, 3 * num);
	pal_new = true;
	pthread_mutex_unlock(&pal_lock);
	return true;
}

// Called by the input threads for every key and mouse event. At the native
// depth, and while the thread is running at its full rate, this is one load.
void ShadowPoke(void)
{
	if (!__atomic_load_n(&active_bits_now, __ATOMIC_RELAXED))
		return;
	__atomic_store_n(&poked, 1, __ATOMIC_SEQ_CST);
	if (__atomic_load_n(&resting, __ATOMIC_SEQ_CST)) {
		// (the lock is free while the thread rests; taking it makes sure
		// the thread is waiting when the signal is sent)
		pthread_mutex_lock(&pass_lock);
		pthread_cond_signal(&pass_wake);
		pthread_mutex_unlock(&pass_lock);
	}
}

// Another process draws on the real screen and puts back what was there
// (the Linux Terminal's question, sandbox_macbox.cpp); the Mac thread is the
// caller and waits meanwhile. on: bring the screen up to date, so that the
// other process saves the Mac's current picture, and stop the thread. off:
// write the whole screen again, whatever was left on it.
void ShadowHold(bool on)
{
	if (!shadow_buf)
		return;
	pthread_mutex_lock(&pass_lock);
	if (on && !held) {
		if (active_bits) shadow_pass();
		held = true;
	} else if (!on && held) {
		held = false;
		repaint = true;
		pthread_cond_signal(&pass_wake);
	}
	pthread_mutex_unlock(&pass_lock);
}

int ShadowDepth(void)
{
	return __atomic_load_n(&active_bits_now, __ATOMIC_ACQUIRE);
}

void ShadowExit(void)
{
	if (!shadow_buf)
		return;
	pthread_mutex_lock(&pass_lock);
	if (active_bits) log_stats();
	cancel = true;
	active_bits = 0;
	__atomic_store_n(&active_bits_now, 0, __ATOMIC_RELEASE);
	pthread_cond_signal(&pass_wake);
	pthread_mutex_unlock(&pass_lock);
	if (thread_active)
		pthread_join(thread, NULL);
	thread_active = false;
	// The mapping stays: Mac code may still hold the address until exit
}
