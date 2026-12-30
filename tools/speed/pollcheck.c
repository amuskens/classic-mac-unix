/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Behaviour checks of poll, select, ppoll and pselect for patches 0241/0242. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails;
#define CHECK(c, ...) do { if (c) printf("PASS "); else { printf("FAIL "); fails++; } \
	printf(__VA_ARGS__); printf("\n"); fflush(stdout); } while (0)

static double now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e3 + t.tv_nsec / 1e6;
}

static volatile sig_atomic_t got;
static void on_sig(int s) { (void)s; got++; }

/* poll with no fds via the raw syscall (no libc wrapper differences) */
static int rpoll(struct pollfd *p, unsigned n, int t) { return syscall(SYS_poll, p, n, t); }
/* select(2) itself: glibc's select() may go through pselect6_time64 */
/* select(2) takes the 32-bit __kernel_old_timeval; glibc's struct timeval is 64-bit here */
typedef struct { long tv_sec; long tv_usec; } otv_t;
static int rselect(int n, void *r, void *w, void *e, otv_t *tv) { return syscall(SYS__newselect, n, r, w, e, tv); }

static void timeouts(const char *tag)
{
	int pfd[2];
	pipe(pfd);
	struct pollfd p = { .fd = pfd[0], .events = POLLIN };
	int ms[] = { 0, 1, 20 };
	for (unsigned k = 0; k < 3; k++) {
		int n = ms[k] == 20 ? 20 : 40, early = 0, bad = 0;
		double mn = 1e9, mx = 0, sum = 0;
		for (int i = 0; i < n; i++) {
			double t0 = now_ms();
			int r = rpoll(&p, 1, ms[k]);
			double d = now_ms() - t0;
			if (r != 0 || p.revents) bad++;
			if (d < ms[k]) early++;
			if (d < mn) mn = d;
			if (d > mx) mx = d;
			sum += d;
		}
		CHECK(!bad && !early, "%s poll(empty pipe, %d ms) x%d: ret 0 every time, none early; elapsed min %.3f mean %.3f max %.3f ms",
		      tag, ms[k], n, mn, sum / n, mx);
	}
	/* select timeouts, and the remaining time written back */
	for (unsigned k = 1; k < 3; k++) {
		int early = 0, bad = 0;
		double mx = 0;
		for (int i = 0; i < 10; i++) {
			fd_set r; FD_ZERO(&r); FD_SET(pfd[0], &r);
			otv_t tv = { 0, ms[k] * 1000 };
			double t0 = now_ms();
			int ret = rselect(pfd[0] + 1, &r, NULL, NULL, &tv);
			double d = now_ms() - t0;
			if (ret != 0 || FD_ISSET(pfd[0], &r) || tv.tv_sec || tv.tv_usec) bad++;
			if (d < ms[k]) early++;
			if (d > mx) mx = d;
		}
		CHECK(!bad && !early, "%s select(empty pipe, %d ms) x10: ret 0, set cleared, timeval left 0, none early; max %.3f ms",
		      tag, ms[k], mx);
	}
	close(pfd[0]); close(pfd[1]);
}

static void infinite_with_pipe(void)
{
	int pfd[2];
	pipe(pfd);
	pid_t c = fork();
	if (!c) { usleep(50000); write(pfd[1], "x", 1); _exit(0); }
	struct pollfd p = { .fd = pfd[0], .events = POLLIN };
	double t0 = now_ms();
	int r = rpoll(&p, 1, -1);
	double d = now_ms() - t0;
	char ch = 0;
	CHECK(r == 1 && p.revents == POLLIN && read(pfd[0], &ch, 1) == 1 && ch == 'x' && d >= 40,
	      "poll(pipe, -1) woken by a write after 50 ms: ret %d revents %#x after %.1f ms", r, p.revents, d);
	waitpid(c, NULL, 0);
	/* data already there: -1 returns at once */
	write(pfd[1], "y", 1);
	r = rpoll(&p, 1, -1);
	CHECK(r == 1 && p.revents == POLLIN, "poll(readable pipe, -1): ret %d revents %#x", r, p.revents);
	read(pfd[0], &ch, 1);
	/* 20 ms timeout, woken early by a write */
	c = fork();
	if (!c) { usleep(5000); write(pfd[1], "z", 1); _exit(0); }
	r = rpoll(&p, 1, 2000);
	CHECK(r == 1 && p.revents == POLLIN, "poll(pipe, 2000 ms) woken by a write: ret %d revents %#x", r, p.revents);
	read(pfd[0], &ch, 1);
	waitpid(c, NULL, 0);
	/* hangup */
	close(pfd[1]);
	r = rpoll(&p, 1, 100);
	CHECK(r == 1 && (p.revents & POLLHUP), "poll(pipe with writer closed, 100 ms): ret %d revents %#x", r, p.revents);
	close(pfd[0]);
}

/* many fds: on the stack and past it (poll: more than 31 pollfds; select:
   more than 336 fds), every third readable, negative fds, a closed fd */
static void many(int n)
{
	int npipe = n / 2;
	int (*pp)[2] = calloc(npipe, sizeof(*pp));
	for (int i = 0; i < npipe; i++) {
		if (pipe(pp[i])) { CHECK(0, "pipe %d: %s", i, strerror(errno)); return; }
		if (i % 3 == 0) write(pp[i][1], "a", 1);
	}
	/* poll */
	struct pollfd *p = calloc(npipe + 2, sizeof(*p));
	for (int i = 0; i < npipe; i++) {
		p[i].fd = pp[i][0]; p[i].events = POLLIN; p[i].revents = 0x5555;
	}
	p[npipe].fd = -1; p[npipe].events = POLLIN; p[npipe].revents = 0x5555;
	p[npipe + 1].fd = 100000 + n; p[npipe + 1].events = POLLIN; p[npipe + 1].revents = 0x5555; /* not open */
	int want = (npipe + 2) / 3 + 1, bad = 0;
	int r = rpoll(p, npipe + 2, 20);
	for (int i = 0; i < npipe; i++)
		if (p[i].revents != (i % 3 == 0 ? POLLIN : 0)) bad++;
	if (p[npipe].revents != 0) bad++;
	if (p[npipe + 1].revents != POLLNVAL) bad++;
	CHECK(r == want && !bad, "poll(%d pollfds, every 3rd readable, fd -1, a closed fd, 20 ms): ret %d (want %d), %d wrong revents",
	      npipe + 2, r, want, bad);
	/* nothing readable: times out with all revents 0 */
	for (int i = 0; i < npipe; i += 3) { char c; read(pp[i][0], &c, 1); }
	double t0 = now_ms();
	r = rpoll(p, npipe, 20);
	double d = now_ms() - t0;
	bad = 0;
	for (int i = 0; i < npipe; i++) if (p[i].revents) bad++;
	CHECK(r == 0 && !bad && d >= 20, "poll(%d pollfds, none readable, 20 ms): ret %d, %d revents set, %.1f ms", npipe, r, bad, d);
	for (int i = 0; i < npipe; i += 3) write(pp[i][1], "a", 1);

	/* select over the same fds, read and write sets */
	int maxfd = 0;
	for (int i = 0; i < npipe; i++) { if (pp[i][0] > maxfd) maxfd = pp[i][0]; if (pp[i][1] > maxfd) maxfd = pp[i][1]; }
	size_t words = (maxfd + 1 + 31) / 32 + 1;
	unsigned long *rs = calloc(words, 4), *ws = calloc(words, 4), *es = calloc(words, 4);
#define BSET(s, f) ((s)[(f) / 32] |= 1UL << ((f) % 32))
#define BISSET(s, f) (((s)[(f) / 32] >> ((f) % 32)) & 1)
	for (int i = 0; i < npipe; i++) { BSET(rs, pp[i][0]); if (i % 5 == 0) BSET(ws, pp[i][1]); BSET(es, pp[i][0]); }
	otv_t tv = { 0, 20000 };
	r = syscall(SYS__newselect, maxfd + 1, rs, ws, es, &tv);
	bad = 0;
	int wantr = 0;
	for (int i = 0; i < npipe; i++) {
		if (BISSET(rs, pp[i][0]) != (i % 3 == 0)) bad++;
		if (BISSET(es, pp[i][0])) bad++;
		if (BISSET(ws, pp[i][1]) != (i % 5 == 0)) bad++;
		wantr += (i % 3 == 0) + (i % 5 == 0);
	}
	for (int f = 0; f <= maxfd; f++) {
		int ours = 0;
		for (int i = 0; i < npipe; i++) if (pp[i][0] == f || pp[i][1] == f) ours = 1;
		if (!ours && (BISSET(rs, f) || BISSET(ws, f) || BISSET(es, f))) bad++;
	}
	CHECK(r == wantr && !bad, "select(nfds %d, every 3rd read end readable, every 5th write end asked, 20 ms): ret %d (want %d), %d wrong bits",
	      maxfd + 1, r, wantr, bad);
	/* none ready, with a timeout */
	for (int i = 0; i < npipe; i += 3) { char c; read(pp[i][0], &c, 1); }
	memset(ws, 0, words * 4); memset(es, 0, words * 4); memset(rs, 0, words * 4);
	for (int i = 0; i < npipe; i++) BSET(rs, pp[i][0]);
	tv.tv_sec = 0; tv.tv_usec = 20000;
	t0 = now_ms();
	r = syscall(SYS__newselect, maxfd + 1, rs, NULL, NULL, &tv);
	d = now_ms() - t0;
	bad = 0;
	for (size_t w = 0; w < words; w++) if (rs[w]) bad++;
	CHECK(r == 0 && !bad && d >= 20 && !tv.tv_sec && !tv.tv_usec,
	      "select(nfds %d, none readable, 20 ms): ret %d, %d words set, %.1f ms, timeval left %ld.%06ld", maxfd + 1, r, bad, d,
	      (long)tv.tv_sec, (long)tv.tv_usec);
	/* a closed fd in the set gives EBADF */
	memset(rs, 0, words * 4);
	BSET(rs, maxfd + 1);
	tv.tv_sec = 0; tv.tv_usec = 1000;
	r = syscall(SYS__newselect, maxfd + 2, rs, NULL, NULL, &tv);
	CHECK(r == -1 && errno == EBADF, "select with a closed fd: ret %d errno %d (want EBADF)", r, errno);
	for (int i = 0; i < npipe; i++) { close(pp[i][0]); close(pp[i][1]); }
	free(pp); free(p); free(rs); free(ws); free(es);
}

static void signals(void)
{
	int pfd[2];
	pipe(pfd);
	struct sigaction sa = { .sa_handler = on_sig };
	sigaction(SIGUSR1, &sa, NULL);
	sigset_t blk, empty;
	sigemptyset(&blk); sigaddset(&blk, SIGUSR1); sigemptyset(&empty);
	sigprocmask(SIG_BLOCK, &blk, NULL);
	pid_t me = getpid(), c;
	struct pollfd p = { .fd = pfd[0], .events = POLLIN };

	/* ppoll: SIGUSR1 blocked except during the call */
	got = 0;
	c = fork();
	if (!c) { usleep(50000); kill(me, SIGUSR1); _exit(0); }
	struct timespec ts = { 2, 0 };
	double t0 = now_ms();
	int r = ppoll(&p, 1, &ts, &empty);
	double d = now_ms() - t0;
	int e = errno;
	CHECK(r == -1 && e == EINTR && got == 1 && d < 1500, "ppoll(2 s, unblocks SIGUSR1) with SIGUSR1 at 50 ms: ret %d errno %d handler %d, %.1f ms",
	      r, e, (int)got, d);
	waitpid(c, NULL, 0);
	/* the signal stays blocked outside ppoll */
	got = 0; kill(me, SIGUSR1);
	CHECK(got == 0, "SIGUSR1 blocked again after ppoll: handler ran %d times", (int)got);
	ts.tv_sec = 0; ts.tv_nsec = 1000000;
	r = ppoll(&p, 1, &ts, &empty);
	e = errno;
	CHECK(r == -1 && e == EINTR && got == 1, "ppoll with SIGUSR1 pending delivers it: ret %d errno %d handler %d", r, e, (int)got);
	/* ppoll timeout */
	ts.tv_sec = 0; ts.tv_nsec = 20000000;
	t0 = now_ms();
	r = ppoll(&p, 1, &ts, &empty);
	d = now_ms() - t0;
	CHECK(r == 0 && d >= 20, "ppoll(20 ms, nothing): ret %d after %.1f ms", r, d);
	/* pselect with a signal */
	got = 0;
	c = fork();
	if (!c) { usleep(50000); kill(me, SIGUSR1); _exit(0); }
	fd_set rs; FD_ZERO(&rs); FD_SET(pfd[0], &rs);
	ts.tv_sec = 2; ts.tv_nsec = 0;
	t0 = now_ms();
	r = pselect(pfd[0] + 1, &rs, NULL, NULL, &ts, &empty);
	d = now_ms() - t0;
	e = errno;
	CHECK(r == -1 && e == EINTR && got == 1 && d < 1500, "pselect(2 s) with SIGUSR1 at 50 ms: ret %d errno %d handler %d, %.1f ms",
	      r, e, (int)got, d);
	waitpid(c, NULL, 0);
	sigprocmask(SIG_UNBLOCK, &blk, NULL);

	/* poll and select with a handler, SA_RESTART: still EINTR (ERESTARTNOHAND) */
	sa.sa_flags = SA_RESTART;
	sigaction(SIGUSR1, &sa, NULL);
	got = 0;
	c = fork();
	if (!c) { usleep(50000); kill(me, SIGUSR1); _exit(0); }
	r = rpoll(&p, 1, 2000);
	e = errno;
	CHECK(r == -1 && e == EINTR && got == 1, "poll(2000 ms) with an SA_RESTART handler run at 50 ms: ret %d errno %d", r, e);
	waitpid(c, NULL, 0);
	got = 0;
	c = fork();
	if (!c) { usleep(50000); kill(me, SIGUSR1); _exit(0); }
	FD_ZERO(&rs); FD_SET(pfd[0], &rs);
	otv_t tv = { 2, 0 };
	t0 = now_ms();
	r = rselect(pfd[0] + 1, &rs, NULL, NULL, &tv);
	d = now_ms() - t0;
	e = errno;
	double left = tv.tv_sec * 1e3 + tv.tv_usec / 1e3;
	CHECK(r == -1 && e == EINTR && got == 1 && left > 2000 - d - 30 && left < 2000 - d + 30,
	      "select(2 s) with a handler at 50 ms: ret %d errno %d, %.1f ms in, %.1f ms left written back", r, e, d, left);
	waitpid(c, NULL, 0);
	close(pfd[0]); close(pfd[1]);
}

/* SIGSTOP/SIGCONT with no handler: the call restarts and keeps its end time */
static void restart(void)
{
	const char *what[] = { "poll(300 ms)", "poll(-1), write at 400 ms", "select(300 ms)", "ppoll(300 ms)" };
	for (int k = 0; k < 4; k++) {
		int pfd[2], res[2];
		pipe(pfd); pipe(res);
		pid_t c = fork();
		if (!c) {
			struct pollfd p = { .fd = pfd[0], .events = POLLIN };
			double t0 = now_ms();
			int r, e;
			if (k == 0) r = rpoll(&p, 1, 300);
			else if (k == 1) r = rpoll(&p, 1, -1);
			else if (k == 2) {
				fd_set rs; FD_ZERO(&rs); FD_SET(pfd[0], &rs);
				otv_t tv = { 0, 300000 };
				r = rselect(pfd[0] + 1, &rs, NULL, NULL, &tv);
			} else {
				struct timespec ts = { 0, 300000000 };
				r = ppoll(&p, 1, &ts, NULL);
			}
			e = errno;
			double d = now_ms() - t0;
			char buf[96];
			int n = snprintf(buf, sizeof(buf), "%d %d %.1f %#x", r, r < 0 ? e : 0, d, p.revents);
			write(res[1], buf, n);
			_exit(0);
		}
		close(res[1]);
		usleep(80000);
		kill(c, SIGSTOP);
		usleep(80000);
		kill(c, SIGCONT);
		if (k == 1) { usleep(240000); write(pfd[1], "x", 1); }
		char buf[96] = { 0 };
		read(res[0], buf, sizeof(buf) - 1);
		int st;
		waitpid(c, &st, 0);
		int r = 0, e = 0; double d = 0; unsigned rev = 0;
		sscanf(buf, "%d %d %lf %x", &r, &e, &d, &rev);
		int ok;
		/* poll restarts with its end time (restart_block): about 300 ms.
		   select and ppoll restart with the time left written back when
		   the stop interrupted them, so the 80 ms stopped add on. */
		if (k == 1) ok = r == 1 && rev == POLLIN && d >= 380;
		else if (k == 0) ok = r == 0 && d >= 300 && d < 300 + 60;
		else ok = r == 0 && d >= 380 && d < 380 + 60;
		CHECK(ok, "%s stopped at 80 ms, continued at 160 ms: ret %d errno %d after %.1f ms (want %s)",
		      what[k], r, e, d, k == 1 ? ">= 380 ms" : k == 0 ? "300-360 ms" : "380-440 ms");
		close(pfd[0]); close(pfd[1]); close(res[0]);
	}
}

static int set_param(const char *v)
{
	int fd = open("/sys/module/kernel/parameters/poll_relative_slack", O_WRONLY);
	if (fd < 0) return -1;
	int r = write(fd, v, 1) == 1 ? 0 : -1;
	close(fd);
	return r;
}

int main(int argc, char **argv)
{
	struct rlimit rl = { 4096, 4096 };
	setrlimit(RLIMIT_NOFILE, &rl);
	(void)argc; (void)argv;
	char cur[8] = "?";
	int fd = open("/sys/module/kernel/parameters/poll_relative_slack", O_RDONLY);
	if (fd >= 0) { read(fd, cur, sizeof(cur) - 1); close(fd); cur[strcspn(cur, "\n")] = 0; }
	printf("poll_relative_slack=%s timer_slack_ns=%d\n", cur, prctl(PR_GET_TIMERSLACK));
	timeouts(cur[0] == 'Y' ? "[relative slack on]" : "[as booted]");
	infinite_with_pipe();
	many(40);	/* poll and select on the stack */
	many(700);	/* poll's kmalloc chain, select's kvmalloc */
	signals();
	restart();
	if (fd >= 0) {
		CHECK(set_param("0") == 0, "poll_relative_slack set to 0");
		timeouts("[relative slack off]");
		restart();
		/* nice task: 0.5% slack */
		CHECK(set_param("1") == 0, "poll_relative_slack set to 1");
		if (nice(5) != -1) timeouts("[relative slack on, nice 5]");
		prctl(PR_SET_TIMERSLACK, 1);
		timeouts("[relative slack on, timer_slack_ns 1]");
	}
	printf("pollcheck: %d failures\n", fails);
	return fails != 0;
}
