/*
 * speedprobe - is plain user code on this 68040 running at full speed?
 *
 * Runs a few tiny loops with known 68040 cycle counts and prints the
 * cycles each iteration really took. The loops run from the program's
 * own text and data, and again from copies placed in mappings made the
 * way MacBox makes them:
 *
 *   anon   private anonymous, read/write/execute, at address 0 when
 *          allowed (root with CAP_SYS_RAWIO), else at 1 MB. This is
 *          Mac RAM on a cold boot (main_macbox.cpp).
 *   file   private read/write/execute mapping of a file. This is Mac RAM
 *          restored from a snapshot (snapshot_macbox.cpp). Code runs from
 *          page-cache pages. Data is tested on a page that was written
 *          (copied) and one that was only read.
 *   shared shared read/write memfd mapping, like a desktop window buffer
 *          (data loops only).
 *
 * The 68040 takes its cache mode from each page descriptor. A page mapped
 * write-through makes every store a bus write. A page mapped non-cacheable
 * makes every instruction fetch and load a bus read. Neither state can be
 * read from user mode, but both show clearly in these numbers.
 *
 * A run of 1500 short loops shows the processor's own speed (the fastest
 * run) apart from time taken by interrupts and other tasks (the rest).
 *
 * Also timed: the cost of touching more pages than the 64-entry data ATC
 * holds, a 60 Hz signal, a system call, and the cacheflush calls MacBox
 * makes for BlockMove.
 *
 * -a measures the ATC alone (speedprobe_atc.h): loads, stores and code
 * spread one per 4 KB or 8 KB over 16 KB to 8 MB, each against a control
 * that touches as many cache lines packed in a few pages. The difference
 * is what the translations cost, in ns and cycles per access. It tells
 * 4 KB pages from 8 KB pages (where the knee falls) and shows what a
 * kernel change to the page tables does to the cost of one miss.
 *
 * -L ADDR checks that no other address space leaks into ours: it maps
 * -M MB at ADDR, writes a pattern, and for 20 s keeps sleeping (so other
 * tasks, a MacBox included, run in between), checking every word and
 * writing the next pattern. A kernel that maps a Mac's RAM through a
 * transparent translation window must never leave that window open for
 * another task: run this at the window's addresses while that Mac runs.
 *
 * Wall time comes from CLOCK_MONOTONIC. Each test is repeated and the
 * fastest and middle repeats are printed, so other processes and
 * interrupts show up as a gap between the two. Needs no privileges and
 * does not touch the framebuffer.
 *
 * usage: speedprobe [-d DIR] [-m MHZ] [-r REPEATS] [-q] [-s] [-a [-C] [-M MB] [-T]]
 *                   [-L ADDR [-M MB] [-T]]
 *   -d DIR  directory for the file mapping (default /tmp)
 *   -m MHZ  CPU clock, default from /proc/cpuinfo "Clocking"
 *   -q      quick: fewer repeats
 *   -s      only the steal and share tests: about 12 s, and no file
 *   -a      only the ATC curves: about a minute, maps 8 MB + 64 KB
 *   -C      with -a: the C reference loops for loads and stores
 *   -M MB   with -a: largest working set, 1 to 8 (default 8); with -L: size
 *   -L ADDR only the leak check at ADDR (hex), about 20 s
 *   -T      with -a or -L: use the MacBox TT window (/dev/macbox-tt, root,
 *           a kernel booted with macbox_tt=16M@BASE) instead of
 *           anonymous memory.  -a -T shows the ATC curves inside the
 *           window (no knee expected).  -L BASE -T holds the window and
 *           checks it while a second "speedprobe -L BASE" (without -T)
 *           checks that its own memory at the same addresses never sees
 *           the window: both must pass.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>

#include "speedprobe_atc.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#define FLUSH_SCOPE_LINE 1
#define FLUSH_SCOPE_PAGE 2
#define FLUSH_CACHE_BOTH 3

typedef unsigned long (*kern_fn)(unsigned long n, void *data);

/* Position-independent kernels: copied into the mappings under test. */
asm(
"	.text\n"
"	.balign 4\n"
"	.globl k_begin, k_reg, k_store, k_load, k_fpu, k_end\n"
"k_begin:\n"
/* subq 1 + taken branch 2 = 3 cycles. Same loop as the kernel's delay. */
"k_reg:\n"
"	movel	%sp@(4),%d0\n"
"1:	subql	#1,%d0\n"
"	bnes	1b\n"
"	rts\n"
"	.balign 4\n"
/* two stores to one cache line: 1 + 1 + 1 + 2 = 5 cycles in copyback */
"k_store:\n"
"	movel	%sp@(4),%d0\n"
"	movel	%sp@(8),%a0\n"
"1:	movel	%d0,%a0@\n"
"	movel	%d0,%a0@(4)\n"
"	subql	#1,%d0\n"
"	bnes	1b\n"
"	rts\n"
"	.balign 4\n"
/* one load from a cached line: 1 + 1 + 2 = 4 cycles */
"k_load:\n"
"	movel	%sp@(4),%d0\n"
"	movel	%sp@(8),%a0\n"
"	moveq	#0,%d1\n"
"1:	addl	%a0@,%d1\n"
"	subql	#1,%d0\n"
"	bnes	1b\n"
"	movel	%d1,%d0\n"
"	rts\n"
"	.balign 4\n"
/* register-only FPU work, value stays 1.0: about 3 + 5 + 3 + 3 = 14 */
"k_fpu:\n"
"	movel	%sp@(4),%d0\n"
"	moveq	#1,%d1\n"
"	fmovel	%d1,%fp0\n"
"	fmovel	%d1,%fp1\n"
"1:	fmulx	%fp1,%fp0\n"
"	faddx	%fp1,%fp0\n"
"	fsubx	%fp1,%fp0\n"
"	subql	#1,%d0\n"
"	bnes	1b\n"
"	rts\n"
"	.balign 4\n"
"k_end:\n"
);
extern char k_begin[], k_reg[], k_store[], k_load[], k_fpu[], k_end[];

static double mhz = 25.0;
static int repeats = 7;
static int have_fpu = 1;
static char native_data[8192] __attribute__((aligned(4096)));

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

struct result { double best, mid; };

static void summarize(double *t, int n, struct result *r)
{
	qsort(t, n, sizeof *t, cmp_double);
	r->best = t[0];
	r->mid = t[n / 2];
}

static long flush(void *addr, int scope, unsigned long len)
{
	return syscall(SYS_cacheflush, addr, scope, FLUSH_CACHE_BOTH, len);
}

static void line(const char *where, const char *what, unsigned long n,
		 struct result *r, double expect)
{
	double best = r->best * mhz * 1e6 / n, mid = r->mid * mhz * 1e6 / n;

	printf("%-7s %-22s %8.2f %8.2f", where, what, best, mid);
	if (expect > 0)
		printf(" %8.1f %6.2fx\n", expect, best / expect);
	else
		printf("        -       -\n");
	fflush(stdout);
}

static void run_kernel(const char *where, const char *what, kern_fn fn,
		       unsigned long n, void *data, double expect)
{
	double t[32];
	struct result r;
	int i;

	fn(n / 16 + 1, data);
	for (i = 0; i < repeats; i++) {
		double t0 = now();

		fn(n, data);
		t[i] = now() - t0;
	}
	summarize(t, repeats, &r);
	line(where, what, n, &r, expect);
}

/* Run the copied kernels. code is where k_begin was copied, or NULL to
 * use the program's own text. */
static void run_set(const char *where, char *code, char *written, char *readonly)
{
	long off = code ? code - k_begin : 0;

	if (code) {
		run_kernel(where, "register loop", (kern_fn)(k_reg + off), 1000000, NULL, 3);
		if (have_fpu)
			run_kernel(where, "FPU register loop", (kern_fn)(k_fpu + off), 200000, NULL, 14);
	}
	if (written)
		run_kernel(where, "store, written page", (kern_fn)(k_store + off), 600000, written, 5);
	if (written)
		run_kernel(where, "load, written page", (kern_fn)(k_load + off), 750000, written, 4);
	if (readonly)
		run_kernel(where, "load, read-only page", (kern_fn)(k_load + off), 750000, readonly, 4);
}

/* One load per page. With 48 pages every translation stays in the data
 * ATC. With 128 pages every load needs a table search. The offsets keep
 * all the lines in the data cache in both cases. */
static void page_walk(const char *where, char *base)
{
	static const int counts[2] = { 48, 128 };
	double per[2];
	int c, i, rep;

	for (c = 0; c < 2; c++) {
		int pages = counts[c], rounds = 200000 / pages;
		unsigned long n = (unsigned long)pages * rounds;
		volatile unsigned long sum = 0;
		double t[32];
		struct result r;
		char what[40];

		for (i = 0; i < pages; i++)
			base[i * 4096 + (i * 16) % 1024] = 1;
		for (rep = 0; rep < repeats; rep++) {
			double t0 = now();
			int k;

			for (k = 0; k < rounds; k++)
				for (i = 0; i < pages; i++)
					sum += *(volatile unsigned char *)(base + i * 4096 + (i * 16) % 1024);
			t[rep] = now() - t0;
		}
		summarize(t, repeats, &r);
		snprintf(what, sizeof what, "one load on %d pages", pages);
		line(where, what, n, &r, 0);
		per[c] = r.best * mhz * 1e6 / n;
	}
	printf("%-7s data ATC miss costs about %.0f cycles (%.2f us)\n", where,
	       per[1] - per[0], (per[1] - per[0]) / mhz);
}

/* The classic byte sieve, 8190 flags, in compiled C. */
static unsigned sieve(char *flags, int iterations)
{
	unsigned count = 0;
	int i, k, it;

	for (it = 0; it < iterations; it++) {
		count = 0;
		memset(flags, 1, 8191);
		for (i = 0; i <= 8190; i++) {
			if (!flags[i])
				continue;
			for (k = i + i + 3 + i; k <= 8190; k += i + i + 3)
				flags[k] = 0;
			count++;
		}
	}
	return count;
}

static void run_sieve(const char *where, char *flags)
{
	double t[32];
	struct result r;
	unsigned count = 0;
	int i;

	for (i = 0; i < repeats; i++) {
		double t0 = now();

		count = sieve(flags, 10);
		t[i] = now() - t0;
	}
	summarize(t, repeats, &r);
	printf("%-7s sieve, 10 passes: best %.1f ms, middle %.1f ms (%u primes%s)\n", where,
	       r.best * 1e3, r.mid * 1e3, count, count == 1899 ? "" : ", WRONG");
	fflush(stdout);
}

/* Interrupt counts by name, for the lines of /proc/interrupts. */
struct irqs { int n; char name[12][24]; unsigned long count[12]; };

static void read_irqs(struct irqs *q)
{
	FILE *f = fopen("/proc/interrupts", "r");
	char buf[160], *p;

	q->n = 0;
	if (!f) return;
	while (q->n < 12 && fgets(buf, sizeof buf, f)) {
		unsigned long c;
		int at = 0;

		if (sscanf(buf, " %*[0-9A-Za-z]: %lu%n", &c, &at) < 1 || !at) continue;
		buf[strcspn(buf, "\n")] = 0;
		p = strrchr(buf, ' ');
		if (!p || p < buf + at) continue;
		snprintf(q->name[q->n], sizeof q->name[0], "%d %s", atoi(buf), p + 1);
		q->count[q->n++] = c;
	}
	fclose(f);
}

/* Many short runs of the register loop. The usual run is the CPU's own
 * speed with nothing else happening. Every slower run was interrupted:
 * sort the lost time by how long each interruption was. A hardware
 * interrupt is charged to whoever it interrupts, and to idle when nothing
 * runs, so /proc/stat does not show this time. The base is the 5th
 * percentile, not the fastest run: the VIA clock source can misread by a
 * fraction of a millisecond. */
static void steal(void)
{
	enum { RUNS = 2500, N = 16000 };
	static const double edge[] = { 500e-6, 1e-3, 2e-3, 5e-3, 20e-3, 1e9 };
	static const char *const name[] = {
		"under 0.5 ms", "0.5 to 1 ms", "1 to 2 ms", "2 to 5 ms", "5 to 20 ms", "over 20 ms" };
	static double t[RUNS], sorted[RUNS];
	double lost[6] = { 0 }, base, start, wall;
	unsigned count[6] = { 0 }, delayed = 0;
	struct irqs before, after;
	struct rusage a, b;
	int i, k;

	read_irqs(&before);
	getrusage(RUSAGE_SELF, &a);
	start = now();
	for (i = 0; i < RUNS; i++) {
		double t0 = now();

		((kern_fn)k_reg)(N, NULL);
		t[i] = now() - t0;
	}
	wall = now() - start;
	getrusage(RUSAGE_SELF, &b);
	read_irqs(&after);
	memcpy(sorted, t, sizeof sorted);
	qsort(sorted, RUNS, sizeof sorted[0], cmp_double);
	base = sorted[RUNS / 20];
	for (i = 0; i < RUNS; i++) {
		double extra = t[i] - base;

		if (extra < 0) extra = 0;
		for (k = 0; extra >= edge[k]; k++)
			;
		count[k]++;
		lost[k] += extra;
		if (k > 0) delayed++;
	}
	printf("steal   %d runs of %d iterations in %.2f s\n", RUNS, N, wall);
	printf("steal   usual run %.0f us: %.2f cycles an iteration (68040: 3.0); fastest %.0f us\n",
	       base * 1e6, base * mhz * 1e6 / N, sorted[0] * 1e6);
	printf("steal   the loop got %.1f%% of the time; %.1f%% went elsewhere\n",
	       100 * RUNS * base / wall, 100 - 100 * RUNS * base / wall);
	for (k = 0; k < 6; k++)
		if (count[k])
			printf("steal   %5u runs delayed %-13s %5.1f%% of the time\n", count[k], name[k],
			       100 * lost[k] / wall);
	printf("steal   %.0f runs a second were delayed 0.5 ms or more\n", delayed / wall);
	printf("steal   Linux charged this process %.2f s user and %.2f s system for %.2f s of work\n",
	       (b.ru_utime.tv_sec - a.ru_utime.tv_sec) + (b.ru_utime.tv_usec - a.ru_utime.tv_usec) * 1e-6,
	       (b.ru_stime.tv_sec - a.ru_stime.tv_sec) + (b.ru_stime.tv_usec - a.ru_stime.tv_usec) * 1e-6,
	       RUNS * base);
	for (i = 0; i < after.n; i++)
		for (k = 0; k < before.n; k++)
			if (!strcmp(after.name[i], before.name[k]) && after.count[i] != before.count[k])
				printf("steal   interrupt %-12s %6.1f a second\n", after.name[i],
				       (after.count[i] - before.count[k]) / wall);
	fflush(stdout);
}

static volatile unsigned long signals;
static void on_alarm(int sig) { (void)sig; signals++; }

static void share(void);

static void costs(char *map)
{
	struct itimerval it = { { 0, 16625 }, { 0, 16625 } }, off = { { 0, 0 }, { 0, 0 } };
	double t0, quiet, noisy, t;
	unsigned long got;
	int i, n;

	/* 60 Hz signal: the same register loop with and without it */
	t0 = now();
	((kern_fn)k_reg)(8000000, NULL);
	quiet = now() - t0;
	signal(SIGALRM, on_alarm);
	signals = 0;
	setitimer(ITIMER_REAL, &it, NULL);
	t0 = now();
	((kern_fn)k_reg)(8000000, NULL);
	noisy = now() - t0;
	setitimer(ITIMER_REAL, &off, NULL);
	got = signals;
	printf("signal  %.3f s alone, %.3f s with %lu timer signals", quiet, noisy, got);
	if (got)
		printf(": %.0f us each", (noisy - quiet) * 1e6 / got);
	printf("\n        (one pair of runs: other processes can move this a lot)\n");

	n = 2000;
	t0 = now();
	for (i = 0; i < n; i++)
		syscall(SYS_getppid);
	t = now() - t0;
	printf("syscall getppid: %.1f us\n", t * 1e6 / n);

	if (map) {
		static const struct { int scope; unsigned long len; const char *name; } f[] = {
			{ FLUSH_SCOPE_LINE, 64, "line scope, 64 bytes" },
			{ FLUSH_SCOPE_PAGE, 256, "page scope, 256 bytes" },
			{ FLUSH_SCOPE_PAGE, 65536, "page scope, 64 KB" },
		};
		unsigned j;

		memset(map + 0x40000, 1, 65536);
		for (j = 0; j < sizeof f / sizeof f[0]; j++) {
			long err = 0;

			n = f[j].len > 4096 ? 100 : 1000;
			t0 = now();
			for (i = 0; i < n; i++)
				err |= flush(map + 0x40000, f[j].scope, f[j].len);
			t = now() - t0;
			printf("syscall cacheflush, %s: %.1f us%s\n", f[j].name, t * 1e6 / n,
			       err ? " (FAILED)" : "");
		}
		/* What a page flush after BlockMove costs the next reader:
		 * the loop below reloads the line each time. */
		n = 1000;
		t0 = now();
		for (i = 0; i < n; i++) {
			flush(map + 0x40000, FLUSH_SCOPE_PAGE, 256);
			((kern_fn)k_load)(64, map + 0x40000);
		}
		t = now() - t0;
		printf("        page flush plus 64 loads from that page: %.1f us\n", t * 1e6 / n);
	}

	share();
}

/* One uninterrupted two-second loop, as Linux accounts for it. */
static void share(void)
{
	struct rusage a, b;
	double t0, t;

	getrusage(RUSAGE_SELF, &a);
	t0 = now();
	((kern_fn)k_reg)(16000000, NULL);
	t = now() - t0;
	getrusage(RUSAGE_SELF, &b);
	printf("share   2 s register loop took %.2f s: user %.2f s, system %.2f s, "
	       "%ld involuntary and %ld voluntary switches\n", t,
	       (b.ru_utime.tv_sec - a.ru_utime.tv_sec) + (b.ru_utime.tv_usec - a.ru_utime.tv_usec) * 1e-6,
	       (b.ru_stime.tv_sec - a.ru_stime.tv_sec) + (b.ru_stime.tv_usec - a.ru_stime.tv_usec) * 1e-6,
	       b.ru_nivcsw - a.ru_nivcsw, b.ru_nvcsw - a.ru_nvcsw);
	printf("        (expected %.2f s of CPU; the rest went to other tasks and interrupts)\n",
	       16000000 * 3.0 / (mhz * 1e6));
}

/* ATC curves (speedprobe_atc.h). Every row is one kind of access at one
 * stride and working set: the spread test against its dense control. */
enum { ATC_LOAD, ATC_STORE, ATC_IFETCH };
static const char *const atc_op[] = { "load", "store", "ifetch" };

static double atc_time(int op, char *base, const struct atc_layout *l, unsigned long rounds,
		       int use_c, unsigned long *check)
{
	double t[32];
	struct result r;
	unsigned long n = l->groups * l->inner;
	int i;

	for (i = 0; i < repeats; i++) {
		double t0 = now();

		if (op == ATC_IFETCH) {
#if ATC_HAVE_ASM
			k_atc_ifetch(rounds * n, base);
#endif
		} else {
			unsigned long v = atc_data(rounds, base, l, op == ATC_STORE, use_c);

			if (op == ATC_LOAD)
				*check += v;
		}
		t[i] = now() - t0;
	}
	summarize(t, repeats, &r);
	return r.best / ((double)rounds * n);
}

/* -T: map the whole MacBox TT window (patches/kernel/0102) at its base.
 * Returns the base, or MAP_FAILED: with macbox_tt=16M@0 (patches
 * 0185/0186) the base is 0, a valid window at the NULL address. The
 * mapping cannot be split: unmap all 16 MB. */
#define TT_SIZE (16ul << 20)
static char *tt_map(void)
{
	unsigned long base = 0x1000000, b = 0, size = ~0ul, v;
	char line[96], *p;
	FILE *f = fopen("/proc/m68k_atc", "r");
	int fd;

	if (f) {
		while (fgets(line, sizeof line, f)) {
			if (sscanf(line, "macbox_tt_base %lx", &v) == 1)
				b = v;
			if (sscanf(line, "macbox_tt_size %lu", &v) == 1)
				size = v;	/* base 0 is a window: test the size */
		}
		fclose(f);
		if (size == ~0ul ? b : size)
			base = b;
	}
	fd = open("/dev/macbox-tt", O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		printf("tt      /dev/macbox-tt: %s (boot with macbox_tt=16M@16M or 16M@0, run as root)\n",
		       strerror(errno));
		return MAP_FAILED;
	}
	p = mmap((void *)base, TT_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
		 MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
	close(fd);
	if (p == MAP_FAILED || (unsigned long)p != base) {
		printf("tt      cannot map the window at %#lx: %s\n", base,
		       p == MAP_FAILED ? strerror(errno) : "kernel chose another address");
		if (p != MAP_FAILED)
			munmap(p, TT_SIZE);
		return MAP_FAILED;
	}
	printf("tt      MacBox TT window mapped at %#lx, 16 MB\n", base);
	return p;
}

static int atc_curves(int use_c, int max_mb, int tt)
{
	static const unsigned long strides[2] = { 4096, 8192 };
	const unsigned long total = 100000;	/* accesses a run */
	size_t len = ((size_t)max_mb << 20) + 65536;
	unsigned long reach[3][2], ws, check = 0;
	double worst[3][2];
	char *mem;
	int op, s;

	if (tt && (mem = tt_map()) == MAP_FAILED)
		return 1;
	if (!tt)
		mem = mmap(NULL, len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mem == MAP_FAILED) {
		printf("atc     cannot map %lu KB: %s\n", (unsigned long)(len >> 10), strerror(errno));
		return 1;
	}
	/* Real pages, not the shared zero page: the cache is physically
	 * tagged, and every page of the region must have its own lines. */
	memset(mem, 0x5a, len);
	printf("atc     %lu KB mapped at %p %s; page size %ld; "
	       "%s loops; %d repeats, best kept\n", (unsigned long)(len >> 10), (void *)mem,
	       tt ? "in the MacBox TT window (shared, rwx)" : "like Mac RAM (private, anonymous, rwx)",
	       sysconf(_SC_PAGESIZE), use_c || !ATC_HAVE_ASM ? "C reference" : "m68k", repeats);
	printf("atc     %-6s %6s %7s %6s %9s %9s %9s %8s %8s\n", "op", "stride", "ws_KB", "places",
	       "spread_ns", "dense_ns", "miss_ns", "dense_cy", "miss_cy");
	fflush(stdout);
	for (op = ATC_LOAD; op <= ATC_IFETCH; op++) {
		if (op == ATC_IFETCH && !ATC_HAVE_ASM) {
			printf("atc     ifetch: needs the m68k build; skipped\n");
			break;
		}
		for (s = 0; s < 2; s++) {
			int covered = 1;

			reach[op][s] = 0;
			worst[op][s] = 0;
			for (ws = 16 << 10; ws <= ((unsigned long)max_mb << 20); ws <<= 1) {
				unsigned long n = ws / strides[s], rounds = total / n;
				struct atc_layout spread, dense;
				double a, b;

				if (!rounds) rounds = 1;
				atc_layout(&spread, n, strides[s]);
				atc_layout(&dense, n, 0);
				if (atc_span(&spread) > len) break;
#if ATC_HAVE_ASM
				if (op == ATC_IFETCH) {
					/* Stubs left from an earlier ring are never
					 * reached: each ring is closed. */
					atc_write_stubs(mem, &spread);
					if (flush(mem, FLUSH_SCOPE_PAGE, atc_span(&spread)))
						printf("atc     cacheflush failed: %s\n", strerror(errno));
				}
#endif
				a = atc_time(op, mem, &spread, rounds, use_c, &check);
#if ATC_HAVE_ASM
				if (op == ATC_IFETCH) {
					atc_write_stubs(mem, &dense);
					flush(mem, FLUSH_SCOPE_PAGE, atc_span(&dense));
				}
#endif
				b = atc_time(op, mem, &dense, rounds, use_c, &check);
				printf("atc     %-6s %5luK %7lu %6lu %9.1f %9.1f %9.1f %8.2f %8.2f\n",
				       atc_op[op], strides[s] >> 10, ws >> 10, n, a * 1e9, b * 1e9,
				       (a - b) * 1e9, b * mhz * 1e6, (a - b) * mhz * 1e6);
				fflush(stdout);
				/* "Covered": a miss costs at least 10 cycles, so
				 * under 2 extra cycles a place means most hit. The
				 * first set over that ends the covered range. */
				if (covered && (a - b) * mhz * 1e6 < 2)
					reach[op][s] = ws;
				else
					covered = 0;
				worst[op][s] = (a - b);
			}
		}
	}
	for (op = ATC_LOAD; op <= ATC_IFETCH; op++) {
		if (op == ATC_IFETCH && !ATC_HAVE_ASM) break;
		for (s = 0; s < 2; s++)
			printf("atc     summary %-6s stride %luK: covered up to %lu KB; at the largest set "
			       "a miss adds %.0f ns (%.1f cycles)\n", atc_op[op], strides[s] >> 10,
			       reach[op][s] >> 10, worst[op][s] * 1e9, worst[op][s] * mhz * 1e6);
	}
	printf("atc     expected on a 68040 with 4 KB pages: covered up to 256 KB at both strides\n"
	       "atc     (8K strides use only half of the 16 ATC sets); with 8 KB pages, 512 KB at\n"
	       "atc     both; with a transparent translation window over the region, no knee.\n"
	       "atc     checksum %lx\n", check);
	munmap(mem, tt ? TT_SIZE : len);
	return 0;
}

/* -L: map len bytes at addr, and check that what we write is what we
 * read back after other tasks ran. Returns 0 when nothing leaked. */
static int leak_check(unsigned long addr, int mb, int tt)
{
	size_t len = (size_t)mb << 20, words = len / 4, i;
	uint32_t *p, salt = (uint32_t)getpid() * 2654435761u, bad = 0, gen;
	double end;
	unsigned passes = 0;

	if (tt) {
		char *w = tt_map();

		if (w == MAP_FAILED)
			return 2;
		if (addr < (unsigned long)w || addr + len > (unsigned long)w + TT_SIZE) {
			printf("leak    %d MB at %#lx is not inside the window at %p\n", mb, addr, (void *)w);
			munmap(w, TT_SIZE);
			return 2;
		}
		p = (uint32_t *)addr;
	} else
		p = mmap((void *)addr, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE,
			 -1, 0);
	if (p == MAP_FAILED || (unsigned long)p != addr) {
		printf("leak    cannot map %d MB at %#lx: %s\n", mb, addr,
		       p == MAP_FAILED ? strerror(errno) : "kernel chose another address");
		return 2;
	}
	end = now() + 20;
	for (gen = 1; now() < end; gen++, passes++) {
		for (i = 0; i < words; i++)
			p[i] = (uint32_t)(addr + i * 4) ^ salt ^ gen;
		/* Let the other tasks run, a few times. */
		for (i = 0; i < 5; i++)
			usleep(2000);
		for (i = 0; i < words; i++)
			if (p[i] != ((uint32_t)(addr + i * 4) ^ salt ^ gen)) {
				if (bad < 10)
					printf("leak    pass %u: %#lx holds %08lx, wrote %08lx\n", passes,
					       addr + (unsigned long)i * 4, (unsigned long)p[i],
					       (unsigned long)((uint32_t)(addr + i * 4) ^ salt ^ gen));
				bad++;
			}
	}
	printf("leak    %d MB at %#lx%s, %u passes in 20 s: %lu words changed under us: %s\n", mb, addr,
	       tt ? " in the TT window" : "", passes, (unsigned long)bad, bad ? "FAILED" : "passed");
	if (tt)
		munmap((void *)(addr & ~(TT_SIZE - 1)), TT_SIZE);
	else
		munmap(p, len);
	return bad ? 1 : 0;
}

static void read_cpuinfo(int set_mhz)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	char buf[128];

	if (!f) {
		printf("/proc/cpuinfo: %s\n", strerror(errno));
		return;
	}
	while (fgets(buf, sizeof buf, f)) {
		double v;

		if (!strncmp(buf, "CPU:", 4) || !strncmp(buf, "MMU:", 4) || !strncmp(buf, "FPU:", 4) ||
		    !strncmp(buf, "Clocking:", 9) || !strncmp(buf, "BogoMips:", 9))
			printf("cpuinfo %s", buf);
		if (set_mhz && sscanf(buf, "Clocking: %lfMHz", &v) == 1 && v > 1)
			mhz = v;
		if (!strncmp(buf, "FPU:", 4) && strstr(buf, "none"))
			have_fpu = 0;
	}
	fclose(f);
}

int main(int argc, char **argv)
{
	const char *dir = "/tmp";
	size_t klen = k_end - k_begin, maplen = 1 << 20;
	char path[256], *anon, *file = MAP_FAILED, *shared = MAP_FAILED;
	int set_mhz = 1, steal_only = 0, atc_only = 0, use_c = 0, max_mb = 0, tt = 0, opt, fd;
	unsigned long leak_at = 0;
	int leak = 0;

	while ((opt = getopt(argc, argv, "d:m:r:qsaCM:L:T")) != -1) {
		switch (opt) {
		case 'd': dir = optarg; break;
		case 'm': mhz = atof(optarg); set_mhz = 0; break;
		case 'r': repeats = atoi(optarg); break;
		case 'q': repeats = 3; break;
		case 's': steal_only = 1; break;
		case 'a': atc_only = 1; break;
		case 'C': use_c = 1; break;
		case 'M': max_mb = atoi(optarg); break;
		case 'L': leak_at = strtoul(optarg, NULL, 16); leak = 1; break;
		case 'T': tt = 1; break;
		default:
			fprintf(stderr, "usage: speedprobe [-d DIR] [-m MHZ] [-r REPEATS] [-q] [-s] "
				"[-a [-C] [-M MB] [-T]] [-L ADDR [-M MB] [-T]]\n");
			return 2;
		}
	}
	if (repeats < 1) repeats = 1;
	if (repeats > 32) repeats = 32;
	if (mhz < 1) mhz = 25.0;
	if (leak)
		return leak_check(leak_at, max_mb > 0 ? max_mb : 8, tt);
	if (max_mb < 1) max_mb = 8;
	if (max_mb > 8) max_mb = 8;

	read_cpuinfo(set_mhz);
	if (steal_only) {
		steal();
		share();
		return 0;
	}
	if (atc_only)
		return atc_curves(use_c, max_mb, tt);
	printf("speedprobe: %.1f MHz assumed, %d repeats, kernels %u bytes\n", mhz, repeats,
	       (unsigned)klen);
	printf("%-7s %-22s %8s %8s %8s %7s\n", "where", "loop", "best", "middle", "68040", "ratio");
	printf("%-7s %-22s %8s %8s %8s\n", "", "", "cycles", "cycles", "cycles");

	/* the program's own text, data and stack */
	run_kernel("native", "register loop", (kern_fn)k_reg, 1000000, NULL, 3);
	if (have_fpu)
		run_kernel("native", "FPU register loop", (kern_fn)k_fpu, 200000, NULL, 14);
	memset(native_data, 1, sizeof native_data);
	run_set("native", NULL, native_data, NULL);
	run_sieve("native", malloc(8192));

	/* Mac RAM on a cold boot */
	anon = mmap((void *)0, 8 << 20, PROT_READ | PROT_WRITE | PROT_EXEC,
		    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (anon == MAP_FAILED) {
		printf("anon    address 0 refused (%s), using 1 MB instead\n", strerror(errno));
		anon = mmap((void *)0x100000, 8 << 20, PROT_READ | PROT_WRITE | PROT_EXEC,
			    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	}
	if (anon == MAP_FAILED || (anon != (char *)0 && anon != (char *)0x100000)) {
		printf("anon    mapping failed: %s\n", strerror(errno));
		if (anon != MAP_FAILED) munmap(anon, 8 << 20);
	} else {
		char *code = anon + 0x10000, *ro = anon + 0x30000;

		printf("anon    mapped at %p\n", (void *)anon);
		memcpy(code, k_begin, klen);
		if (flush(code, FLUSH_SCOPE_PAGE, klen))
			printf("anon    cacheflush failed: %s\n", strerror(errno));
		/* a page that was only ever read is the shared zero page */
		run_set("anon", code, anon + 0x20000, ro);
		run_sieve("anon", anon + 0x50000);
		page_walk("anon", anon + 0x100000);
	}

	/* Mac RAM from a snapshot */
	snprintf(path, sizeof path, "%s/speedprobe.%d", dir, (int)getpid());
	fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
	if (fd < 0) {
		printf("file    cannot create %s: %s\n", path, strerror(errno));
	} else {
		char *block = calloc(1, maplen);

		unlink(path);
		if (block) {
			memcpy(block + 0x10000, k_begin, klen);
			memset(block + 0x30000, 1, 4096);
		}
		if (!block || write(fd, block, maplen) != (ssize_t)maplen) {
			printf("file    cannot write %s: %s\n", path, strerror(errno));
		} else {
			fsync(fd);
			file = mmap(NULL, maplen, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE, fd, 0);
		}
		free(block);
		if (file != MAP_FAILED) {
			printf("file    %s mapped at %p\n", path, (void *)file);
			flush(file + 0x10000, FLUSH_SCOPE_PAGE, klen);
			run_set("file", file + 0x10000, file + 0x20000, file + 0x30000);
			run_sieve("file", file + 0x50000);
		} else if (block) {
			printf("file    mapping failed: %s\n", strerror(errno));
		}
		close(fd);
	}

	/* a desktop window buffer */
	fd = syscall(SYS_memfd_create, "speedprobe", 0);
	if (fd >= 0 && ftruncate(fd, maplen) == 0)
		shared = mmap(NULL, maplen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (shared == MAP_FAILED) {
		printf("shared  mapping failed: %s\n", strerror(errno));
	} else {
		printf("shared  memfd mapped at %p\n", (void *)shared);
		run_set("shared", NULL, shared + 0x20000, NULL);
	}

	steal();
	costs(file != MAP_FAILED ? file : shared != MAP_FAILED ? shared : NULL);
	return 0;
}
