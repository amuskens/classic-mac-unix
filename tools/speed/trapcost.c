// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * trapcost: what a system call, a signal and a page fault cost a user
 * process (docs/performance-030.md, "What a signal and a page fault cost
 * on a IIcx").  Each operation is timed on its own, many times, and the
 * minimum and median are reported, so that time lost to other tasks
 * drops out.  On a 68030 Mac CLOCK_MONOTONIC moves in 327 us steps; the
 * "clock pair" line shows the step.
 *
 *   m68k-linux-gnu-gcc -m68030 -O2 -static -o trapcost tools/speed/trapcost.c
 *   trapcost [N] [MODES]   N samples (default 500); MODES any of
 *                          p (getpid) k (kill) a (SIGILL) f (faults)
 *   w, W, F: one kill / SIGILL / fault loop of N between READY and DONE,
 *   each waiting for a line on stdin, to bracket a QEMU -d exec profile.
 * As pid 1 (rdinit=/init in QEMU) it powers the machine off at the end.
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <sys/reboot.h>

static volatile int hits;
static long long ns(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}
static void on_usr1(int s) { (void)s; hits++; }
static void on_ill(int s, siginfo_t *si, void *uc)
{
	(void)s; (void)si;
	((ucontext_t *)uc)->uc_mcontext.gregs[R_PC] += 2;
	hits++;
}
static int cmp(const void *a, const void *b)
{
	long long x = *(const long long *)a, y = *(const long long *)b;
	return x < y ? -1 : x > y;
}
static long long *d;
static int n;
static long long base;
static void report(const char *what, int per)
{
	qsort(d, n, sizeof *d, cmp);
	long long sum = 0;
	for (int i = 0; i < n; i++) sum += d[i];
	printf("%-22s min %8lld  p10 %8lld  med %8lld  p90 %8lld  mean %8lld ns (clock pair %lld subtracted)\n",
	       what, (d[0] - base) / per, (d[n / 10] - base) / per,
	       (d[n / 2] - base) / per, (d[n * 9 / 10] - base) / per,
	       (sum / n - base) / per, base);
}
#define TIME(what, per, op) do { \
	for (int i = 0; i < n; i++) { long long t0 = ns(); op; d[i] = ns() - t0; } \
	report(what, per); \
	{ long long t0 = ns(); for (int i = 0; i < n; i++) { op; } \
	  printf("%-22s batch mean %8lld ns\n", what, (ns() - t0) / n / per); } } while (0)

static void cpu(const char *tag)
{
	struct rusage ru;
	getrusage(RUSAGE_SELF, &ru);
	printf("%s: utime %ld.%06ld stime %ld.%06ld nvcsw %ld nivcsw %ld minflt %ld\n", tag,
	       (long)ru.ru_utime.tv_sec, (long)ru.ru_utime.tv_usec,
	       (long)ru.ru_stime.tv_sec, (long)ru.ru_stime.tv_usec,
	       ru.ru_nvcsw, ru.ru_nivcsw, ru.ru_minflt);
}

int main(int argc, char **argv)
{
	n = argc > 1 ? atoi(argv[1]) : 500;
	const char *only = argc > 2 ? argv[2] : "";
	d = calloc(n, sizeof *d);
	struct sigaction sa;
	long long w0 = ns();

	/* the clock pair itself, ns units */
	for (int i = 0; i < n; i++) { long long t0 = ns(); d[i] = ns() - t0; }
	qsort(d, n, sizeof *d, cmp);
	base = d[0];
	printf("clock pair: min %lld med %lld ns\n", d[0], d[n / 2]);
	base = d[0];
	cpu("start");
	if (!*only || strchr(only, 'p'))
		TIME("getpid x10", 10, for (int k = 0; k < 10; k++) syscall(SYS_getpid));
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_usr1;
	sigaction(SIGUSR1, &sa, NULL);
	pid_t me = getpid();
	{ struct sigaction si; memset(&si, 0, sizeof si); si.sa_sigaction = on_ill; si.sa_flags = SA_SIGINFO; sigaction(SIGILL, &si, NULL); }
	if (strchr(only, 'w')) {
		/* profile window: the host turns QEMU's exec log on, then
		 * sends a byte; the loop below runs only n kills */
		char c;
		printf("READY\n"); fflush(stdout);
		read(0, &c, 1);
		for (int i = 0; i < n; i++) kill(me, SIGUSR1);
		printf("DONE\n"); fflush(stdout);
		read(0, &c, 1);
	}
	if (strchr(only, 'W')) {
		char c;
		printf("READY\n"); fflush(stdout);
		read(0, &c, 1);
		for (int i = 0; i < n; i++) __asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
		printf("DONE\n"); fflush(stdout);
		read(0, &c, 1);
	}
	if (strchr(only, 'F')) {
		char c, *m = mmap(NULL, (size_t)n * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		printf("READY\n"); fflush(stdout);
		read(0, &c, 1);
		for (int i = 0; i < n; i++) m[(size_t)i * 4096] = 1;
		printf("DONE\n"); fflush(stdout);
		read(0, &c, 1);
	}
	if (!*only || strchr(only, 'k'))
		TIME("kill+handler", 1, kill(me, SIGUSR1));
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_ill;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGILL, &sa, NULL);
	if (!*only || strchr(only, 'a'))
		TIME("SIGILL A-line", 1, __asm__ volatile(".short 0xA9FF" ::: "cc", "memory"));
	if (!*only || strchr(only, 'f')) {
		int j = 0;
		char *m = mmap(NULL, (size_t)n * 8192, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (m == MAP_FAILED) { perror("mmap"); return 1; }
		TIME("anon write fault", 1, (m[(size_t)(j++) * 4096] = 1));
		munmap(m, (size_t)n * 8192);
		m = mmap(NULL, (size_t)n * 8192, PROT_READ,
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		j = 0;
		volatile char sink;
		TIME("anon read fault(zero)", 1, (sink = m[(size_t)(j++) * 4096]));
		(void)sink;
		munmap(m, (size_t)n * 8192);
	}
	cpu("end");
	printf("wall %lld ms\n", (ns() - w0) / 1000000);
	fflush(stdout);
	if (getpid() == 1) reboot(RB_POWER_OFF);
	return 0;
}
