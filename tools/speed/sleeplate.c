/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * sleeplate - how late (or early) timed sleeps wake, and what a clock set
 * does to CLOCK_REALTIME sleepers.  Test aid for patch 0240.
 * GPL version 2 or later.
 *
 * sleeplate loop N        : N rounds of nanosleep, poll and absolute
 *                           CLOCK_MONOTONIC sleeps of 5..500 ms
 * sleeplate set           : clock set test (needs root)
 * sleeplate scan K N TICK : N sleeps of kind K (abs, ppoll, nanosleep) to
 *                           t0 + {1,2,6,12} ticks + i/N of a tick, so that
 *                           the expiries cover every phase of the tick;
 *                           prints each one's lateness past its absolute
 *                           CLOCK_MONOTONIC target and the early count
 * sleeplate loop N spin TICK: as loop, after a random 0..1 tick busy spin
 */
#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static long long ns(clockid_t c)
{
	struct timespec t;

	clock_gettime(c, &t);
	return t.tv_sec * 1000000000LL + t.tv_nsec;
}

static struct timespec ts(long long v)
{
	struct timespec t = { v / 1000000000LL, v % 1000000000LL };
	return t;
}

static const int dur_ms[] = { 5, 10, 20, 50, 100, 200, 500 };
#define ND (int)(sizeof(dur_ms) / sizeof(dur_ms[0]))
static const char *kind[] = { "nanosleep", "poll", "abs-mono" };

static long long spin_tick;

static void spin(void)
{
	long long until;

	if (!spin_tick)
		return;
	until = ns(CLOCK_MONOTONIC) + (long long)(random() % 1000) * spin_tick / 1000;
	while (ns(CLOCK_MONOTONIC) < until)
		;
}

static int loop(int n)
{
	long long sum[3][ND] = { 0 }, mn[3][ND], mx[3][ND];
	int early[3][ND] = { 0 }, cnt[3][ND] = { 0 };

	for (int k = 0; k < 3; k++)
		for (int d = 0; d < ND; d++) {
			mn[k][d] = 1LL << 62;
			mx[k][d] = -(1LL << 62);
		}
	for (int r = 0; r < n; r++)
		for (int d = 0; d < ND; d++)
			for (int k = 0; k < 3; k++) {
				long long want = dur_ms[d] * 1000000LL, t0, t1, late;
				struct timespec t;

				spin();
				t0 = ns(CLOCK_MONOTONIC);
				if (k == 0) {
					t = ts(want);
					while (nanosleep(&t, &t) && errno == EINTR)
						;
				} else if (k == 1) {
					poll(NULL, 0, dur_ms[d]);
				} else {
					t = ts(t0 + want);
					while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
						;
				}
				t1 = ns(CLOCK_MONOTONIC);
				late = t1 - t0 - want;
				if (late < 0)
					early[k][d]++;
				sum[k][d] += late;
				cnt[k][d]++;
				if (late < mn[k][d])
					mn[k][d] = late;
				if (late > mx[k][d])
					mx[k][d] = late;
			}
	printf("%-10s %5s %4s %9s %9s %9s %5s\n", "kind", "ms", "n", "min_us", "avg_us", "max_us", "early");
	for (int k = 0; k < 3; k++)
		for (int d = 0; d < ND; d++)
			printf("%-10s %5d %4d %9lld %9lld %9lld %5d\n", kind[k], dur_ms[d], cnt[k][d],
			       mn[k][d] / 1000, sum[k][d] / cnt[k][d] / 1000, mx[k][d] / 1000, early[k][d]);
	return 0;
}

/* An absolute CLOCK_REALTIME or CLOCK_MONOTONIC sleeper */
struct sleeper {
	const char *name;
	clockid_t clock;
	long long target;	/* in its clock */
	long long woke_real, woke_mono;
	int rc;
	pthread_t th;
};

static void *sleeper_fn(void *arg)
{
	struct sleeper *s = arg;
	struct timespec t = ts(s->target);

	s->rc = clock_nanosleep(s->clock, TIMER_ABSTIME, &t, NULL);
	s->woke_real = ns(CLOCK_REALTIME);
	s->woke_mono = ns(CLOCK_MONOTONIC);
	return NULL;
}

static void set_real(long long delta)
{
	struct timeval tv;
	long long v;

	gettimeofday(&tv, NULL);
	v = tv.tv_sec * 1000000LL + tv.tv_usec + delta / 1000;
	tv.tv_sec = v / 1000000;
	tv.tv_usec = v % 1000000;
	if (settimeofday(&tv, NULL))
		perror("settimeofday");
}

#define S (1000000000LL)
#define H (3600LL * S)

/*
 * Forward set of +1 h at t=0.5 s with sleepers:
 *  A: REALTIME, real0 + 2 s        -> due at the set; wakes within a tick or two
 *  B: REALTIME, real0 + 1 h + 1.5 s -> due 1 s after the set; must not wake before
 *  C: MONOTONIC, mono0 + 1.5 s     -> unaffected
 * Then a backward set of -1 h with
 *  D: REALTIME, real + 1 s; after -1 h it is 1 h away; must not wake (checked
 *     by cancelling it after 2 s)
 */
static int settest(void)
{
	long long r0 = ns(CLOCK_REALTIME), m0 = ns(CLOCK_MONOTONIC), mset, rset;
	struct sleeper sl[3] = {
		{ "A real+2s", CLOCK_REALTIME, r0 + 2 * S },
		{ "B real+1h+1.5s", CLOCK_REALTIME, r0 + H + 3 * S / 2 },
		{ "C mono+1.5s", CLOCK_MONOTONIC, m0 + 3 * S / 2 },
	};
	int fail = 0;

	for (int i = 0; i < 3; i++)
		pthread_create(&sl[i].th, NULL, sleeper_fn, &sl[i]);
	usleep(500000);
	set_real(H);
	mset = ns(CLOCK_MONOTONIC);
	rset = ns(CLOCK_REALTIME);
	for (int i = 0; i < 3; i++)
		pthread_join(sl[i].th, NULL);
	for (int i = 0; i < 3; i++) {
		struct sleeper *s = &sl[i];
		long long late = s->clock == CLOCK_REALTIME ? s->woke_real - s->target
							    : s->woke_mono - s->target;
		/* A was due at the set itself */
		if (i == 0)
			late = s->woke_mono - mset;
		printf("%-16s rc %d %s %lld us\n", s->name, s->rc,
		       i == 0 ? "woke after set" : "late", late / 1000);
		if (i != 0 && late < 0)
			fail = 1, printf("  EARLY\n");
	}
	(void)rset;

	/* backward */
	{
		struct sleeper d = { "D real+1s, set -1h", CLOCK_REALTIME, ns(CLOCK_REALTIME) + S };
		/* E: armed after the backward set, for 1.5 s on the new clock */
		struct sleeper e = { "E real+1.5s after -1h", CLOCK_REALTIME, 0 };
		long long ms;

		pthread_create(&d.th, NULL, sleeper_fn, &d);
		usleep(300000);
		set_real(-H);
		ms = ns(CLOCK_MONOTONIC);
		e.target = ns(CLOCK_REALTIME) + 3 * S / 2;
		pthread_create(&e.th, NULL, sleeper_fn, &e);
		pthread_join(e.th, NULL);
		printf("%-16s rc %d late %lld us (woke %lld us after set)\n", e.name, e.rc,
		       (e.woke_real - e.target) / 1000, (e.woke_mono - ms) / 1000);
		if (e.woke_real < e.target)
			fail = 1, printf("  EARLY\n");
		usleep(2000000);
		if (d.woke_mono) {
			printf("%-16s WOKE (should sleep about 1 h) at %lld us after set\n", d.name,
			       (d.woke_mono - ms) / 1000);
			fail = 1;
		} else {
			printf("%-16s still asleep 2 s after set: ok\n", d.name);
		}
		pthread_cancel(d.th);
		pthread_join(d.th, NULL);
	}
	printf("settest %s\n", fail ? "FAIL" : "ok");
	return fail;
}

static int scan(const char *k, int n, long long tick)
{
	static const int mult[] = { 1, 2, 6, 12 };
	long long mn = LLONG_MAX, mx = LLONG_MIN, sum = 0;
	int early = 0;

	printf("scan %s %d %lld:", k, n, tick);
	for (int i = 0; i < n; i++) {
		long long t0 = ns(CLOCK_MONOTONIC), target, t1, late;
		struct timespec t;

		target = t0 + mult[i % 4] * tick + (long long)i * tick / n;
		if (!strcmp(k, "abs")) {
			t = ts(target);
			while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
				;
		} else {
			/* relative to now: the kernel's own target is later */
			t = ts(target - ns(CLOCK_MONOTONIC));
			if (!strcmp(k, "ppoll"))
				ppoll(NULL, 0, &t, NULL);
			else
				while (nanosleep(&t, &t) && errno == EINTR)
					;
		}
		t1 = ns(CLOCK_MONOTONIC);
		late = t1 - target;
		if (late < 0)
			early++;
		sum += late;
		if (late < mn)
			mn = late;
		if (late > mx)
			mx = late;
		printf(" %lld", late / 1000);
	}
	printf("\nscansum %s n %d early %d min_us %lld avg_us %lld max_us %lld\n", k, n, early,
	       mn / 1000, sum / n / 1000, mx / 1000);
	return early != 0;
}

/* wt K N M TICK: N sleeps of M whole ticks, re-armed straight after each wake */
static int wt(const char *k, int n, int m, long long tick)
{
	int early = 0;

	printf("wt %s %d %d:", k, n, m);
	for (int i = 0; i < n; i++) {
		long long t0 = ns(CLOCK_MONOTONIC), target = t0 + m * tick, t1;
		struct timespec t;

		if (!strcmp(k, "abs")) {
			t = ts(target);
			while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
				;
		} else {
			t = ts(m * tick);
			while (nanosleep(&t, &t) && errno == EINTR)
				;
		}
		t1 = ns(CLOCK_MONOTONIC);
		if (t1 < target)
			early++;
		printf(" %lld/%lld", (t0 % tick) / 1000, (t1 - target) / 1000);
	}
	printf("\nwtsum %s early %d\n", k, early);
	return 0;
}

static void spin_n(unsigned long n)
{
	asm volatile("1: subql #1,%0\n\tbnes 1b" : "+d"(n));
}

/*
 * wts K M STEP NSTEP TICK: for s = 0, STEP, ..: three sleeps of M whole
 * ticks, each re-armed after a busy loop of s iterations from the wake, so
 * that the program's clock read and the kernel's arm move across the
 * clock's 256-cycle (327 us) steps.
 */
static int wts(const char *k, int m, int step, int nstep, long long tick)
{
	int early = 0;

	printf("wts %s %d %d:", k, m, step);
	for (int i = 0; i < nstep; i++)
		for (int r = 0; r < 3; r++) {
			long long t0, target, t1;
			struct timespec t;

			spin_n((unsigned long)i * step + 1);
			t0 = ns(CLOCK_MONOTONIC);
			target = t0 + m * tick;
			if (!strcmp(k, "abs")) {
				t = ts(target);
				while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, NULL) == EINTR)
					;
			} else {
				t = ts(m * tick);
				while (nanosleep(&t, &t) && errno == EINTR)
					;
			}
			t1 = ns(CLOCK_MONOTONIC);
			if (t1 < target)
				early++;
			printf(" %lld", (t1 - target) / 1000);
		}
	printf("\nwtssum %s early %d\n", k, early);
	return 0;
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc > 1 && !strcmp(argv[1], "set"))
		return settest();
	if (argc > 6 && !strcmp(argv[1], "wts"))
		return wts(argv[2], atoi(argv[3]), atoi(argv[4]), atoi(argv[5]), atoll(argv[6]));
	if (argc > 5 && !strcmp(argv[1], "wt"))
		return wt(argv[2], atoi(argv[3]), atoi(argv[4]), atoll(argv[5]));
	if (argc > 4 && !strcmp(argv[1], "scan"))
		return scan(argv[2], atoi(argv[3]), atoll(argv[4]));
	if (argc > 4 && !strcmp(argv[3], "spin"))
		spin_tick = atoll(argv[4]);
	return loop(argc > 2 ? atoi(argv[2]) : 3);
}
