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
 * Wall time comes from CLOCK_MONOTONIC. Each test is repeated and the
 * fastest and middle repeats are printed, so other processes and
 * interrupts show up as a gap between the two. Needs no privileges and
 * does not touch the framebuffer.
 *
 * usage: speedprobe [-d DIR] [-m MHZ] [-r REPEATS] [-q] [-s]
 *   -d DIR  directory for the file mapping (default /tmp)
 *   -m MHZ  CPU clock, default from /proc/cpuinfo "Clocking"
 *   -q      quick: fewer repeats
 *   -s      only the steal and share tests: about 12 s, and no file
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
	int set_mhz = 1, steal_only = 0, opt, fd;

	while ((opt = getopt(argc, argv, "d:m:r:qs")) != -1) {
		switch (opt) {
		case 'd': dir = optarg; break;
		case 'm': mhz = atof(optarg); set_mhz = 0; break;
		case 'r': repeats = atoi(optarg); break;
		case 'q': repeats = 3; break;
		case 's': steal_only = 1; break;
		default:
			fprintf(stderr, "usage: speedprobe [-d DIR] [-m MHZ] [-r REPEATS] [-q] [-s]\n");
			return 2;
		}
	}
	if (repeats < 1) repeats = 1;
	if (repeats > 32) repeats = 32;
	if (mhz < 1) mhz = 25.0;

	read_cpuinfo(set_mhz);
	if (steal_only) {
		steal();
		share();
		return 0;
	}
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
