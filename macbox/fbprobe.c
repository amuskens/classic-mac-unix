// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * fbprobe - what does one longword of video memory cost through /dev/fb0?
 *
 * Copyright (C) 2026 Copland OS contributors
 *
 * On a 68040 Linux maps the frame buffer for user space cache-inhibited
 * and serialized, unless the kernel was booted with m68k_fbcache=nonser
 * or m68k_fbcache=wt (patches/kernel/0187).  fbprobe maps /dev/fb0 the
 * way desk does and times, on video memory and on ordinary RAM:
 *
 *   write       longword stores
 *   read        longword loads
 *   read-hot    longword loads of 2 KB, again and again (fits the 040's
 *               4 KB data cache: only a write-through mapping hits)
 *   sync-same   desk's comparing copy (sync_row, desktop/src/sync_row.h)
 *               where nothing changed: reads only
 *   sync-all    the same where every longword changed: read and write
 *   blind       desk's write-only copy (copy_indexed_rows)
 *   move16      16-byte MOVE16 bursts from RAM, only with -M on a 68040
 *               (a card that cannot take a burst may stop the machine)
 *
 * and prints nanoseconds per longword, the fastest of the passes.  The
 * same loop on RAM shows what the bus mode, not the loop, costs.
 *
 * Run it as root with desk and every Mac stopped, for example
 *   kill -STOP $(pidof desk macbox); fbprobe; kill -CONT $(pidof desk macbox)
 * From a text console it switches to graphics mode while it measures (so
 * fbcon does not draw),
 * saves the rows it touches and puts them back afterwards, also on
 * SIGINT, SIGTERM, SIGBUS and SIGSEGV.  QEMU ignores the 68040 cache mode, so
 * its figures say nothing about a real Quadra.
 *
 *   fbprobe [-f /dev/fb0] [-r ROWS] [-p PASSES] [-t MS] [-m MODE] [-M] [-H SECONDS]
 *
 * -t sets the shortest pass (default 50 ms, or 50 ticks of a coarser clock).
 * -m names the mode when the boot line cannot be read (dmesg cleared).
 * -H only maps the frame buffer, makes it read-only and writable again
 * with mprotect() (the kernel must keep the cache mode), reads it and
 * spins for SECONDS, so that an emulator's MMU dump (QEMU "info tlb")
 * can show the cache mode of the mapping. It writes nothing.
 *
 * The loops are portable C; the only assembly is MOVE16 (68040 only),
 * with a C reference used everywhere else, and the m68k paths of
 * sync_row.h, which carry their own C reference.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <sys/ioctl.h>
#include <sys/klog.h>
#include <sys/mman.h>

#include "../desktop/src/sync_row.h"

static volatile uint8_t *screen;	/* first touched row */
static int row_bytes, stride, rows;
static uint8_t *saved;			/* the touched rows as found */
static int tty_fd = -1, tty_mode = -1;
static volatile sig_atomic_t restoring;

/* Plain byte-order-safe stores; never memcpy, which may use MOVE16. */
static void put_rows(volatile uint8_t *dst, const uint8_t *src)
{
	for (int y = 0; y < rows; y++) {
		volatile uint32_t *d = (volatile uint32_t *)(dst + (size_t)y * stride);
		const uint32_t *s = (const uint32_t *)(src + (size_t)y * row_bytes);
		for (int i = 0; i < row_bytes / 4; i++) d[i] = s[i];
	}
}

static void get_rows(uint8_t *dst, const volatile uint8_t *src)
{
	for (int y = 0; y < rows; y++) {
		const volatile uint32_t *s = (const volatile uint32_t *)(src + (size_t)y * stride);
		uint32_t *d = (uint32_t *)(dst + (size_t)y * row_bytes);
		for (int i = 0; i < row_bytes / 4; i++) d[i] = s[i];
	}
}

static void restore(void)
{
	if (restoring++) return;
	if (screen && saved) put_rows(screen, saved);
	if (tty_fd >= 0 && tty_mode >= 0) ioctl(tty_fd, KDSETMODE, tty_mode);
}

static void on_signal(int sig)
{
	restore();
	static const char msg[] = "fbprobe: stopped by a signal; screen restored\n";
	if (write(2, msg, sizeof msg - 1) < 0) {}
	_exit(128 + sig);
}

static double now_ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e9 + t.tv_nsec;
}

static uint32_t sink;

/* ---- the loops: each covers rows x row_bytes starting at base ---- */

static void loop_write(volatile uint8_t *base, int st, uint32_t v)
{
	for (int y = 0; y < rows; y++) {
		volatile uint32_t *q = (volatile uint32_t *)(base + (size_t)y * st);
		int n = row_bytes / 4, i = 0;
		for (; i + 4 <= n; i += 4) {
			q[i] = v; q[i + 1] = v; q[i + 2] = v; q[i + 3] = v;
		}
		for (; i < n; i++) q[i] = v;
	}
}

static void loop_read(volatile uint8_t *base, int st)
{
	uint32_t x = 0;
	for (int y = 0; y < rows; y++) {
		const volatile uint32_t *p = (const volatile uint32_t *)(base + (size_t)y * st);
		int n = row_bytes / 4, i = 0;
		for (; i + 4 <= n; i += 4) x ^= p[i] ^ p[i + 1] ^ p[i + 2] ^ p[i + 3];
		for (; i < n; i++) x ^= p[i];
	}
	sink ^= x;
}

/* 2 KB, read 16 times: 8192 longwords. */
#define HOT_BYTES 2048
#define HOT_ROUNDS 16
static void loop_read_hot(volatile uint8_t *base)
{
	uint32_t x = 0;
	const volatile uint32_t *p = (const volatile uint32_t *)base;
	for (int r = 0; r < HOT_ROUNDS; r++)
		for (int i = 0; i < HOT_BYTES / 4; i += 4)
			x ^= p[i] ^ p[i + 1] ^ p[i + 2] ^ p[i + 3];
	sink ^= x;
}

static void loop_sync(const uint8_t *src, volatile uint8_t *base, int st)
{
	for (int y = 0; y < rows; y++) {
		int first = -1, last = -1;
		sync_row(src + (size_t)y * row_bytes, (uint8_t *)(base + (size_t)y * st),
		         row_bytes, &first, &last);
	}
}

static void loop_blind(const uint8_t *src, volatile uint8_t *base, int st)
{
	copy_indexed_rows(src, (uint8_t *)base, row_bytes, rows, row_bytes, st);
}

/* MOVE16 (Ax)+,(Ay)+ copies one aligned 16-byte line as a burst. The
 * opcode is spelled out so that a 68030 build assembles it; it only runs
 * after /proc/cpuinfo said 68040 and the user asked with -M. */
static void move16_line(const uint8_t *s, uint8_t *d, int n)
{
#if defined(__m68k__)
	register const uint8_t *a0 __asm__("a0") = s;
	register uint8_t *a1 __asm__("a1") = d;
	for (; n >= 16; n -= 16)
		__asm__ volatile(".word 0xf620,0x9000" /* move16 (%%a0)+,(%%a1)+ */
		                 : "+a"(a0), "+a"(a1) : : "memory");
#else
	/* C reference: the same 16-byte steps as plain longword copies. */
	for (; n >= 16; n -= 16, s += 16, d += 16) {
		const uint32_t *p = (const uint32_t *)s;
		volatile uint32_t *q = (volatile uint32_t *)d;
		q[0] = p[0]; q[1] = p[1]; q[2] = p[2]; q[3] = p[3];
	}
#endif
}

static void loop_move16(const uint8_t *src, volatile uint8_t *base, int st)
{
	for (int y = 0; y < rows; y++)
		move16_line(src + (size_t)y * row_bytes, (uint8_t *)(base + (size_t)y * st),
		            row_bytes & ~15);
}

/* ---- the mode: the boot line, else the command line, else -m ---- */

static const char *find_mode(char *buf, size_t size)
{
	static const char key[] = "macfb: frame buffer mapped ";
	int n = klogctl(10 /* SYSLOG_ACTION_SIZE_BUFFER */, NULL, 0);
	if (n > 0) {
		char *log = malloc(n + 1);
		if (log) {
			n = klogctl(3 /* SYSLOG_ACTION_READ_ALL */, log, n);
			if (n > 0) {
				log[n] = 0;
				char *p = strstr(log, key);
				if (p) {
					p += sizeof key - 1;
					size_t len = strcspn(p, " \n");
					if (len >= size) len = size - 1;
					memcpy(buf, p, len);
					buf[len] = 0;
					free(log);
					return buf;
				}
				if (strstr(log, "m68k_fbcache ignored")) {
					free(log);
					return "serialized (68030: m68k_fbcache ignored)";
				}
			}
			free(log);
		}
	}
	FILE *f = fopen("/proc/cmdline", "r");
	if (f) {
		char line[1024];
		if (fgets(line, sizeof line, f)) {
			char *p = strstr(line, "m68k_fbcache=");
			if (p) {
				p += 13;
				size_t len = strcspn(p, " \n");
				if (len >= size - 16) len = size - 16;
				snprintf(buf, size, "%.*s (cmdline)", (int)len, p);
				fclose(f);
				return buf;
			}
		}
		fclose(f);
	}
	return NULL;
}

static int is_68040(void)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	char line[256];
	int yes = 0;
	if (!f) return 0;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "CPU:", 4) && (strstr(line, "68040") || strstr(line, "68060")))
			yes = 1;
	fclose(f);
	return yes;
}

/* ---- timing ---- */

static int passes = 5;

enum { T_WRITE, T_READ, T_HOT, T_SAME, T_ALL, T_BLIND, T_MOVE16 };

/* One timed step of test t on base (video memory or RAM). a and b are
 * two RAM sources of the same shape that differ in every longword. Steps
 * alternate between them, so every step of sync-all, blind and write
 * changes every longword, and sync-same never changes one. */
static void step(int t, volatile uint8_t *base, int st, const uint8_t *a, const uint8_t *b,
                 unsigned k)
{
	const uint8_t *src = (k & 1) ? a : b;
	switch (t) {
	case T_WRITE: loop_write(base, st, (k & 1) ? 0x5a5aa5a5u : 0xa5a55a5au); break;
	case T_READ: loop_read(base, st); break;
	case T_HOT: loop_read_hot(base); break;
	case T_SAME: loop_sync(a, base, st); break;
	case T_ALL: loop_sync(src, base, st); break;
	case T_BLIND: loop_blind(src, base, st); break;
	default: loop_move16(src, base, st); break;
	}
}

/* ns for one step: steps are repeated until a pass lasts at least
 * min_pass_ns (the clock may tick only every 10 ms, as in QEMU), and the
 * fastest of the passes counts. The destination holds a before and
 * after each pass. */
static double min_pass_ns = 50e6;

static double best(int t, volatile uint8_t *base, int st, const uint8_t *a, const uint8_t *b)
{
	unsigned reps = 1;
	double min = 0;
	loop_blind(a, base, st);
	step(t, base, st, a, b, 1);	/* warm up (fills the cache where it can) */
	for (;;) {
		double t0 = now_ns();
		for (unsigned k = 0; k < reps; k++) step(t, base, st, a, b, k);
		double ns = now_ns() - t0;
		loop_blind(a, base, st);
		if (ns >= min_pass_ns || reps >= (1u << 20)) break;
		reps *= ns < min_pass_ns / 8 ? 8 : 2;
	}
	for (int i = 0; i < passes; i++) {
		double t0 = now_ns();
		for (unsigned k = 0; k < reps; k++) step(t, base, st, a, b, k);
		double ns = (now_ns() - t0) / reps;
		loop_blind(a, base, st);
		if (!i || ns < min) min = ns;
	}
	return min;
}

static void usage(void)
{
	fprintf(stderr, "usage: fbprobe [-f /dev/fb0] [-r ROWS] [-p PASSES] [-t MS] [-m MODE] [-M] [-H SECONDS]\n");
	exit(2);
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/fb0", *mode_arg = NULL;
	int want_rows = 64, try_move16 = 0, hold = 0, pass_ms = 0, c;
	while ((c = getopt(argc, argv, "f:r:p:t:m:MH:")) != -1) {
		switch (c) {
		case 'f': dev = optarg; break;
		case 'r': want_rows = atoi(optarg); break;
		case 'p': passes = atoi(optarg); break;
		case 'm': mode_arg = optarg; break;
		case 'M': try_move16 = 1; break;
		case 'H': hold = atoi(optarg); break;
		case 't': pass_ms = atoi(optarg); break;
		default: usage();
		}
	}
	if (want_rows < 1 || passes < 1) usage();

	int fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) { fprintf(stderr, "fbprobe: %s: %s\n", dev, strerror(errno)); return 1; }
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;
	if (ioctl(fd, FBIOGET_FSCREENINFO, &fix) < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0) {
		fprintf(stderr, "fbprobe: %s: %s\n", dev, strerror(errno));
		return 1;
	}
	stride = fix.line_length;
	row_bytes = (int)(var.xres * var.bits_per_pixel / 8) & ~15;
	if (row_bytes > stride) row_bytes = stride & ~15;
	rows = want_rows;
	/* read-hot reads HOT_BYTES straight on from the first row, in video
	 * memory and in the RAM copy: the rows must hold that much. */
	if (row_bytes > 0 && (size_t)rows * row_bytes < HOT_BYTES)
		rows = (HOT_BYTES + row_bytes - 1) / row_bytes;
	if (rows > (int)var.yres) rows = var.yres;
	/* The rows sit in the middle of the screen (top, below). */
	if (row_bytes < HOT_BYTES / 4 || (size_t)rows * row_bytes < HOT_BYTES ||
	    (size_t)((var.yres - rows) / 2 + rows) * stride > fix.smem_len) {
		fprintf(stderr, "fbprobe: screen too small (%d bytes a row)\n", row_bytes);
		return 1;
	}
	long page = sysconf(_SC_PAGESIZE);
	size_t off = fix.smem_start & (page - 1);
	size_t map_len = (off + fix.smem_len + page - 1) & ~(size_t)(page - 1);
	uint8_t *map = mmap(NULL, map_len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) { fprintf(stderr, "fbprobe: mmap: %s\n", strerror(errno)); return 1; }
	volatile uint8_t *fb = map + off;
	if (hold > 0) {
		if (mprotect(map, map_len, PROT_READ) || mprotect(map, map_len, PROT_READ | PROT_WRITE)) {
			fprintf(stderr, "fbprobe: mprotect: %s\n", strerror(errno));
			return 1;
		}
		printf("fbprobe: holding %zu bytes of %s at %p (after mprotect) for %d s\n",
		       map_len, dev, (void *)map, hold);
		fflush(stdout);
		double end = now_ns() + hold * 1e9;
		while (now_ns() < end)
			for (size_t i = 0; i < map_len; i += 4096) sink ^= *(volatile uint32_t *)(map + i);
		return 0;
	}

	char modebuf[96];
	const char *mode = mode_arg ? mode_arg : find_mode(modebuf, sizeof modebuf);
	int cpu040 = is_68040();
	printf("fbprobe: %s %ux%u, %u bpp, stride %d, %u KB at 0x%08lx; %s\n",
	       dev, var.xres, var.yres, var.bits_per_pixel, stride, fix.smem_len / 1024,
	       (unsigned long)fix.smem_start, cpu040 ? "68040" : "not a 68040");
	printf("fbprobe: user mapping %s\n",
	       mode ? mode : "unknown (no boot line; pass -m ser|nonser|wt)");

	/* Rows: the middle of the screen, away from a menu bar. */
	int top = ((int)var.yres - rows) / 2;
	screen = fb + (size_t)top * stride;
	size_t region = (size_t)rows * row_bytes;
	saved = malloc(region);
	uint8_t *a = aligned_alloc(16, region), *b = aligned_alloc(16, region);
	uint8_t *ram = aligned_alloc(16, (size_t)rows * stride);
	if (!saved || !a || !b || !ram) { fprintf(stderr, "fbprobe: out of memory\n"); return 1; }

	tty_fd = open("/dev/tty0", O_RDWR | O_CLOEXEC);
	if (tty_fd >= 0 && ioctl(tty_fd, KDGETMODE, &tty_mode) < 0) tty_mode = -1;
	if (tty_mode == KD_GRAPHICS)
		printf("fbprobe: the console is in graphics mode (desk's?): desk and its Macs must be stopped\n");
	else if (tty_mode >= 0)
		ioctl(tty_fd, KDSETMODE, KD_GRAPHICS);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGBUS, on_signal);
	signal(SIGSEGV, on_signal);
	get_rows(saved, screen);

	/* a: what was on the screen; b: every longword different. */
	memcpy(a, saved, region);
	for (size_t i = 0; i < region; i++) b[i] = a[i] ^ 0xa5;
	memset(ram, 0, (size_t)rows * stride);

	struct timespec res;
	if (pass_ms > 0)
		min_pass_ns = pass_ms * 1e6;
	else if (!clock_getres(CLOCK_MONOTONIC, &res) && res.tv_sec == 0 &&
	         res.tv_nsec * 50.0 > min_pass_ns)
		min_pass_ns = res.tv_nsec * 50.0;
	printf("fbprobe: %d rows of %d bytes from row %d, fastest of %d passes of at least %.0f ms\n",
	       rows, row_bytes, top, passes, min_pass_ns / 1e6);
	printf("%-10s %12s %12s\n", "test", "video ns/lw", "RAM ns/lw");
	static const char *names[] = { "write", "read", "read-hot", "sync-same",
	                               "sync-all", "blind", "move16" };
	double lw = (double)region / 4;
	for (int t = T_WRITE; t <= T_MOVE16; t++) {
		if (t == T_MOVE16 && !(try_move16 && cpu040 &&
		                       !(((uintptr_t)screen | stride) & 15))) {
			printf("%-10s %12s\n", names[t], !cpu040 ? "skipped (not a 68040)" :
			       !try_move16 ? "skipped (-M to try)" : "skipped (rows not 16-byte aligned)");
			continue;
		}
		double words = t == T_HOT ? (double)HOT_BYTES / 4 * HOT_ROUNDS : lw;
		double v = best(t, screen, stride, a, b);
		double r = best(t, ram, row_bytes, a, b);
		printf("%-10s %12.1f %12.1f\n", names[t], v / words, r / words);
		fflush(stdout);
	}

	/* Check the copy really reached video memory, then put it back. */
	loop_blind(b, screen, stride);
	uint8_t *check = malloc(region);
	int bad = 0;
	if (check) {
		get_rows(check, screen);
		bad = memcmp(check, b, region) != 0;
		free(check);
	}
	restore();
	uint8_t *after = malloc(region);
	int same = 0;
	if (after) {
		get_rows(after, screen);
		same = !memcmp(after, saved, region);
		free(after);
	}
	printf("fbprobe: read-back %s; screen %s (%zu bytes)\n",
	       bad ? "DIFFERS from what was written" : "matches",
	       same ? "restored" : "NOT restored", region);
	(void)sink;
	return bad || !same;
}
