/*
 * wake-probe - what one timed wake of another task costs a computing task.
 *
 * Copyright (C) 2026 Anders Muskens. GPL version 2 or later.
 *
 * A busy loop (the "Mac thread") does a fixed amount of work while a
 * waker loops on poll(NULL, 0, T), the way macbox's desk input thread,
 * desk and the Wi-Fi worker wait. The waker runs either as a second
 * thread of this process (same mm: two switches per wake, no switch_mm)
 * or in a forked process (adds switch_mm and the ATC flush it brings).
 * A control arm runs the same work with no waker. Each round runs
 * control, thread T..., control, proc T..., control, and every waker arm
 * is compared with the straight line between the controls before and
 * after it in the same round, so slow drift in the background (the tick,
 * the Wi-Fi poll ramp, daemons) cancels to first order.
 *
 *   loss share = (wall with waker - control at that arm) / wall with waker
 *   cost per wake = (wall with waker - control at that arm) / wakes in the arm
 *
 * The summary also fits, for each load and waker kind, the time lost
 * against the wake count over all T and rounds: the slope is the cost of
 * one wake, and it is less sensitive than any single T to a fixed cost
 * per arm.
 *
 * Two loads:
 *   reg    the 3-cycle register loop of speedprobe and the kernel's delay:
 *          only the direct cost of a wake (interrupt, scheduler, two
 *          switches, the waker's syscall), no cache to lose.
 *   cache  a 3 KB unrolled loop reading 3 KB of data: it fits the
 *          68040's 4 KB I and D caches when nothing else runs, so a wake
 *          also costs the refill of whatever the wake evicted. A real Mac
 *          thread's working set is far larger than the caches, so the
 *          true refill share lies between the two loads.
 *
 * The timed part makes no system call: one clock read before and one
 * after each arm. Interrupt rates come from /proc/interrupts, read
 * outside the timed part.
 *
 * usage: wake-probe [-t MS,MS,..] [-m thread,proc] [-l reg,cache]
 *                   [-d SECS] [-r ROUNDS] [-W KB] [-P PAGES] [-M MHZ] [-q]
 *   -t   waker timeouts in ms (default 100,35,20)
 *   -m   waker kinds (default thread,proc)
 *   -l   loads (default reg,cache)
 *   -d   seconds of work per arm, as the control runs it (default 4)
 *   -r   rounds (default 3); every round runs every arm once
 *   -W   KB the waker reads per wake from its own 64 KB buffer, at a
 *        moving offset, to stand in for a shape scan (default 0)
 *   -P   pages the waker touches per wake: one word in each of PAGES
 *        pages of its own buffer (at most 512), to bound what a scan
 *        that spans many pages costs in ATC misses and table walks; the
 *        040's ATCs hold 64 entries each (default 0)
 *   -M   CPU clock in MHz for the cycle column (default /proc/cpuinfo)
 *   -q   quick function check: -d 1 -r 1
 *
 * Needs no privileges. Run it alone: nothing else should compute.
 * It sets an alarm at twice its expected run time plus 2 minutes, so a
 * bad calibration cannot leave a busy loop running for long.
 *
 * Build (static m68k, as tools/speed/tsamp.c):
 *   m68k-linux-gnu-gcc -m68040 -O2 -static -s -pthread -Wall \
 *       -o wake-probe tools/speed/wake-probe.c
 */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/time.h>
#include <sys/utsname.h>
#include <sys/wait.h>

typedef unsigned long (*kern_fn)(unsigned long n, void *data);

asm(
"	.text\n"
"	.balign 16\n"
"	.globl k_reg, k_cache\n"
/* subq 1 + taken branch 2 = 3 cycles. Same loop as the kernel's delay. */
"k_reg:\n"
"	movel	%sp@(4),%d0\n"
"1:	subql	#1,%d0\n"
"	bnes	1b\n"
"	rts\n"
"	.balign 16\n"
/* 768 x (load-add, eor): 3 KB of code reading 3 KB of data per pass */
"k_cache:\n"
"	movel	%sp@(4),%d0\n"
"	movel	%sp@(8),%a1\n"
"	moveq	#0,%d1\n"
"1:	movel	%a1,%a0\n"
"	.rept	768\n"
"	addl	%a0@+,%d1\n"
"	eorl	%d0,%d1\n"
"	.endr\n"
"	subql	#1,%d0\n"
"	bnew	1b\n"
"	movel	%d1,%d0\n"
"	rts\n"
);
extern char k_reg[], k_cache[];

static char cache_data[3072] __attribute__((aligned(4096)));
static char waker_buf[65536] __attribute__((aligned(4096)));
static double mhz = 25.0;

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

/* ------------------------------------------------------------ waker */

struct shared {
	volatile unsigned long wakes;
	volatile int stop;
	volatile unsigned long sink;
};
static struct shared *sh;
static int waker_ms, waker_kb, waker_pages;
static char *page_buf;
static long page_size = 4096;

static void *waker(void *arg)
{
	unsigned off = 0, sum = 0;

	(void)arg;
	while (!sh->stop) {
		poll(NULL, 0, waker_ms);
		sh->wakes++;
		if (waker_kb) {
			unsigned n = waker_kb * 1024, i;

			for (i = 0; i < n; i += 4)
				sum += *(volatile unsigned *)(waker_buf + ((off + i) & (sizeof waker_buf - 4)));
			off += n;
		}
		if (waker_pages) {
			unsigned at = (unsigned)(sh->wakes * 16) & (page_size - 4);
			int pg;

			for (pg = 0; pg < waker_pages; pg++)
				sum += *(volatile unsigned *)(page_buf + pg * page_size + at);
		}
	}
	sh->sink = sum;
	return NULL;
}

enum { CTRL, THREAD, PROC };

struct waker_h { int kind; pthread_t t; pid_t pid; };

static int waker_start(struct waker_h *w, int kind, int ms)
{
	w->kind = kind;
	sh->stop = 0;
	sh->wakes = 0;
	waker_ms = ms;
	if (kind == THREAD)
		return pthread_create(&w->t, NULL, waker, NULL) ? -1 : 0;
	if (kind == PROC) {
		w->pid = fork();
		if (w->pid < 0) return -1;
		if (w->pid == 0) {
			/* never outlive a killed parent */
			prctl(PR_SET_PDEATHSIG, SIGKILL);
			if (getppid() == 1) _exit(0);
			waker(NULL);
			_exit(0);
		}
	}
	return 0;
}

static void waker_stop(struct waker_h *w)
{
	sh->stop = 1;
	if (w->kind == THREAD)
		pthread_join(w->t, NULL);
	else if (w->kind == PROC)
		waitpid(w->pid, NULL, 0);
}

/* ------------------------------------------------------- interrupts */

struct irqs { unsigned long total, timer; };

static void read_irqs(struct irqs *q)
{
	FILE *f = fopen("/proc/interrupts", "r");
	char buf[200];

	q->total = q->timer = 0;
	if (!f) return;
	while (fgets(buf, sizeof buf, f)) {
		unsigned long c;
		int at = 0;

		if (sscanf(buf, " %*[0-9]: %lu%n", &c, &at) < 1 || !at) continue;
		q->total += c;
		if (strstr(buf, "timer")) q->timer += c;
	}
	fclose(f);
}

/* ------------------------------------------------------------- arms */

struct load { const char *name; kern_fn fn; void *data; unsigned long per_call, calls; };

static unsigned long run_load(const struct load *l)
{
	unsigned long i, s = 0;

	for (i = 0; i < l->calls; i++)
		s += l->fn(l->per_call, l->data);
	return s;
}

/* Calls of about 0.1 s each, enough of them for SECS. The clock may
 * tick only once a jiffy (QEMU), so grow the trial until it takes at
 * least 50 ms, then take the best of three at that size. */
static void calibrate(struct load *l, double secs)
{
	unsigned long n = l->fn == (kern_fn)k_reg ? 20000 : 20;
	double best = 1e9, t, per;
	int i;

	for (;;) {
		double t0 = now();

		l->fn(n, l->data);
		t = now() - t0;
		if (t >= 0.05 || n >= 0x40000000UL) break;
		n *= 2;
	}
	for (i = 0; i < 3; i++) {
		double t0 = now();

		l->fn(n, l->data);
		t = now() - t0;
		if (t < best) best = t;
	}
	per = n * 0.1 / best;
	l->per_call = per > 2e9 ? 2000000000UL : per < 1 ? 1 : (unsigned long)per;
	l->calls = (unsigned long)(secs / 0.1 + 0.5);
	if (l->calls < 1) l->calls = 1;
}

struct result {
	double wall;
	unsigned long wakes, nivcsw, nvcsw;
	double timer_hz, irq_hz;
};

static volatile unsigned long sink;

static int run_arm(const struct load *l, int kind, int ms, struct result *r)
{
	struct waker_h w;
	struct rusage a, b;
	struct irqs i0, i1;
	unsigned long w0;
	double t0;

	if (waker_start(&w, kind, ms)) return -1;
	/* let the waker reach its poll and make a first wake or two */
	poll(NULL, 0, kind == CTRL ? 50 : 2 * ms + 20);
	read_irqs(&i0);
	getrusage(RUSAGE_THREAD, &a);
	w0 = sh->wakes;
	t0 = now();
	sink += run_load(l);
	r->wall = now() - t0;
	r->wakes = sh->wakes - w0;
	getrusage(RUSAGE_THREAD, &b);
	read_irqs(&i1);
	waker_stop(&w);
	r->nivcsw = b.ru_nivcsw - a.ru_nivcsw;
	r->nvcsw = b.ru_nvcsw - a.ru_nvcsw;
	r->timer_hz = (i1.timer - i0.timer) / r->wall;
	r->irq_hz = (i1.total - i0.total) / r->wall;
	return 0;
}

static int cmp_double(const void *a, const void *b)
{
	double x = *(const double *)a, y = *(const double *)b;

	return x < y ? -1 : x > y;
}

static double median(double *v, int n)
{
	double s[64];

	if (n <= 0) return 0;
	if (n > 64) n = 64;
	memcpy(s, v, n * sizeof *v);
	qsort(s, n, sizeof *s, cmp_double);
	return n & 1 ? s[n / 2] : (s[n / 2 - 1] + s[n / 2]) / 2;
}

static void read_mhz(void)
{
	FILE *f = fopen("/proc/cpuinfo", "r");
	char buf[160];
	double v;

	if (!f) return;
	while (fgets(buf, sizeof buf, f)) {
		if (!strncmp(buf, "CPU:", 4) || !strncmp(buf, "MMU:", 4) ||
		    !strncmp(buf, "Clocking:", 9) || !strncmp(buf, "BogoMips:", 9))
			printf("cpuinfo %s", buf);
		if (sscanf(buf, "Clocking: %lfMHz", &v) == 1 && v > 1)
			mhz = v;
	}
	fclose(f);
}

#define MAXT 8
#define MAXR 32

int main(int argc, char **argv)
{
	int ts[MAXT] = { 100, 35, 20 }, nt = 3, rounds = 3, use_thread = 1, use_proc = 1;
	int use_reg = 1, use_cache = 1, set_mhz = 1, opt, li, ri, ti, ki;
	double secs = 4;
	char *p;

	setvbuf(stdout, NULL, _IOLBF, 0);
	while ((opt = getopt(argc, argv, "t:m:l:d:r:W:P:M:q")) != -1) {
		switch (opt) {
		case 't':
			nt = 0;
			for (p = strtok(optarg, ","); p && nt < MAXT; p = strtok(NULL, ","))
				if (atoi(p) > 0) ts[nt++] = atoi(p);
			break;
		case 'm':
			use_thread = !!strstr(optarg, "thread");
			use_proc = !!strstr(optarg, "proc");
			break;
		case 'l':
			use_reg = !!strstr(optarg, "reg");
			use_cache = !!strstr(optarg, "cache");
			break;
		case 'd': secs = atof(optarg); break;
		case 'r': rounds = atoi(optarg); break;
		case 'W': waker_kb = atoi(optarg); break;
		case 'P': waker_pages = atoi(optarg); break;
		case 'M': mhz = atof(optarg); set_mhz = 0; break;
		case 'q': secs = 1; rounds = 1; break;
		default:
			fprintf(stderr, "usage: %s [-t MS,..] [-m thread,proc] [-l reg,cache] "
				"[-d SECS] [-r ROUNDS] [-W KB] [-P PAGES] [-M MHZ] [-q]\n", argv[0]);
			return 2;
		}
	}
	if (rounds < 1) rounds = 1;
	if (rounds > MAXR) rounds = MAXR;
	if (waker_kb > 64) waker_kb = 64;
	if (waker_kb < 0) waker_kb = 0;
	if (waker_pages > 512) waker_pages = 512;
	if (waker_pages < 0) waker_pages = 0;
	if (!nt || !(use_thread || use_proc) || !(use_reg || use_cache) || secs <= 0) {
		fprintf(stderr, "%s: nothing to run\n", argv[0]);
		return 2;
	}
	{
		double keep = mhz;

		read_mhz();
		if (!set_mhz) mhz = keep;
	}
	sh = mmap(NULL, sizeof *sh, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (sh == MAP_FAILED) { perror("mmap"); return 1; }
	memset(cache_data, 1, sizeof cache_data);
	memset(waker_buf, 2, sizeof waker_buf);
	if (sysconf(_SC_PAGESIZE) > 0) page_size = sysconf(_SC_PAGESIZE);
	if (waker_pages) {
		page_buf = mmap(NULL, waker_pages * page_size, PROT_READ | PROT_WRITE,
				MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (page_buf == MAP_FAILED) { perror("mmap"); return 1; }
		memset(page_buf, 3, waker_pages * page_size);
	}

	/* arms: control, thread T..., control, proc T..., control */
	int kinds[2 * MAXT + 2], tms[2 * MAXT + 2], na = 0;

	kinds[na] = CTRL; tms[na++] = 0;
	if (use_thread)
		for (ti = 0; ti < nt; ti++) { kinds[na] = THREAD; tms[na++] = ts[ti]; }
	if (use_proc) {
		if (use_thread) { kinds[na] = CTRL; tms[na++] = 0; }
		for (ti = 0; ti < nt; ti++) { kinds[na] = PROC; tms[na++] = ts[ti]; }
	}
	kinds[na] = CTRL; tms[na++] = 0;
	static const char *const kname[] = { "control", "thread", "proc" };

	struct load loads[2];
	int nl = 0;

	if (use_reg) loads[nl++] = (struct load){ "reg", (kern_fn)k_reg, NULL, 0, 0 };
	if (use_cache) loads[nl++] = (struct load){ "cache", (kern_fn)k_cache, cache_data, 0, 0 };
	for (li = 0; li < nl; li++)
		calibrate(&loads[li], secs);
	{
		struct utsname u;

		if (!uname(&u))
			printf("uname %s %s %s\n", u.release, u.version, u.machine);
	}
	printf("wake-probe: %.1f MHz, %d rounds, %.1f s of work per arm, waker reads %d KB"
	       " and touches %d pages of %ld bytes per wake\n",
	       mhz, rounds, secs, waker_kb, waker_pages, page_size);
	{
		/* each arm: its work, its settle poll, the waker's start and stop */
		double est = 10 + rounds * nl * na * (secs * 1.1 + 0.5);

		alarm((unsigned)(2 * est + 120));
		printf("guard: alarm after %u s (expected run about %.0f s)\n",
		       (unsigned)(2 * est + 120), est);
	}
	for (li = 0; li < nl; li++)
		printf("load %-5s %lu calls of %lu %s\n", loads[li].name, loads[li].calls,
		       loads[li].per_call, loads[li].fn == (kern_fn)k_reg ? "iterations" : "passes");

	static struct result res[2][2 * MAXT + 2][MAXR];

	printf("%-5s %-5s %-7s %4s %8s %6s %8s %7s %7s %7s %7s\n", "round", "load", "waker", "T",
	       "wall s", "wakes", "wakes/s", "nivcsw", "nvcsw", "timer/s", "irq/s");
	for (ri = 0; ri < rounds; ri++)
		for (li = 0; li < nl; li++)
			for (ki = 0; ki < na; ki++) {
				struct result *r = &res[li][ki][ri];

				if (run_arm(&loads[li], kinds[ki], tms[ki], r)) {
					perror("waker");
					return 1;
				}
				printf("%-5d %-5s %-7s %4d %8.4f %6lu %8.2f %7lu %7lu %7.1f %7.1f\n", ri + 1,
				       loads[li].name, kname[kinds[ki]], tms[ki], r->wall, r->wakes,
				       r->wakes / r->wall, r->nivcsw, r->nvcsw, r->timer_hz, r->irq_hz);
			}

	/* Summary. Each arm is compared with the straight line between the
	 * controls before and after it in its own round, and the median over
	 * rounds is printed with the smallest and largest round. The control
	 * line shows the median over rounds of each round's mean control. */
	printf("\nsummary: loss = share of the loop's wall time lost to the waker; cost per wake from"
	       " the wall time\nagainst the controls on either side in the same round"
	       " (median over rounds, [min..max])\n");
	printf("%-5s %-7s %4s %8s %8s %-17s %8s %-19s %7s\n", "load", "waker", "T", "wakes/s",
	       "loss %", "  [range]", "us/wake", "  [range]", "cycles");
	for (li = 0; li < nl; li++) {
		double cw[MAXR], spread;
		int nc;

		for (ri = 0; ri < rounds; ri++) {
			double s = 0;

			nc = 0;
			for (ki = 0; ki < na; ki++)
				if (kinds[ki] == CTRL) { s += res[li][ki][ri].wall; nc++; }
			cw[ri] = s / nc;
		}
		{
			double lo = 1e9, hi = 0;

			for (ri = 0; ri < rounds; ri++)
				for (ki = 0; ki < na; ki++)
					if (kinds[ki] == CTRL) {
						double w = res[li][ki][ri].wall;

						if (w < lo) lo = w;
						if (w > hi) hi = w;
					}
			spread = 100 * (hi - lo) / lo;
		}
		printf("%-5s %-7s %4s %8s %8s   control %.4f s, controls spread %.2f%%%s\n",
		       loads[li].name, "control", "-", "-", "0", median(cw, rounds), spread,
		       spread > 0.5 ? " (NOISY: a loss under this is noise)" : "");
		double fx[3] = { 0 }, fy[3] = { 0 }, fxx[3] = { 0 }, fxy[3] = { 0 };
		int fn[3] = { 0 };

		for (ki = 0; ki < na; ki++) {
			double loss[MAXR], us[MAXR], rate[MAXR], lo_l = 1e9, hi_l = -1e9, lo_u = 1e9, hi_u = -1e9;
			int pc, qc, k = kinds[ki];

			if (k == CTRL) continue;
			/* the controls before and after this arm (the first and last arms are controls) */
			for (pc = ki; kinds[pc] != CTRL; pc--) ;
			for (qc = ki; kinds[qc] != CTRL; qc++) ;
			for (ri = 0; ri < rounds; ri++) {
				struct result *r = &res[li][ki][ri];
				double c0 = res[li][pc][ri].wall, c1 = res[li][qc][ri].wall;
				double d = r->wall - (c0 + (c1 - c0) * (ki - pc) / (qc - pc));

				fx[k] += r->wakes; fy[k] += d; fxx[k] += (double)r->wakes * r->wakes;
				fxy[k] += r->wakes * d; fn[k]++;

				loss[ri] = 100 * d / r->wall;
				us[ri] = r->wakes ? d * 1e6 / r->wakes : 0;
				rate[ri] = r->wakes / r->wall;
				if (loss[ri] < lo_l) lo_l = loss[ri];
				if (loss[ri] > hi_l) hi_l = loss[ri];
				if (us[ri] < lo_u) lo_u = us[ri];
				if (us[ri] > hi_u) hi_u = us[ri];
			}
			char a[32], b[32];

			snprintf(a, sizeof a, "[%.2f..%.2f]", lo_l, hi_l);
			snprintf(b, sizeof b, "[%.0f..%.0f]", lo_u, hi_u);
			printf("%-5s %-7s %4d %8.2f %8.2f %-17s %8.0f %-19s %7.0f\n", loads[li].name,
			       kname[kinds[ki]], tms[ki], median(rate, rounds), median(loss, rounds), a,
			       median(us, rounds), b, median(us, rounds) * mhz);
		}
		for (ki = THREAD; ki <= PROC; ki++) {
			double den = fn[ki] * fxx[ki] - fx[ki] * fx[ki], slope, icpt;

			if (fn[ki] < 3 || den <= 0) continue;
			slope = (fn[ki] * fxy[ki] - fx[ki] * fy[ki]) / den;
			icpt = (fy[ki] - slope * fx[ki]) / fn[ki];
			printf("%-5s %-7s  fit: lost time = %.1f ms + %.0f us x wakes (%d points), %.0f cycles per wake\n",
			       loads[li].name, kname[ki], icpt * 1e3, slope * 1e6, fn[ki], slope * 1e6 * mhz);
		}
	}
	printf("\nA wake in the same process costs a computing thread its switches and the"
	       " waker's work;\n'proc' adds switch_mm. 'cache' minus 'reg' is the refill of a"
	       " 3+3 KB working set.\nQEMU figures are function checks only, never a timing of a 68040.\n");
	return sink == 1 && sh->sink == 1 ? 3 : 0; /* keep the loops' results live */
}
