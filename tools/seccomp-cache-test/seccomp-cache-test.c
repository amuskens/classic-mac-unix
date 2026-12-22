// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * seccomp-cache-test: check that patches/kernel/0124 (seccomp_cache_first)
 * leaves every seccomp decision as it was, and time a filtered system call.
 *
 * For each level of /sys/module/kernel/parameters/seccomp_cache_first
 * (0 = old path, 1 = C check only, 2 = C check and m68k entry fast path) a
 * child installs a test filter and calls every system call number from -1
 * to SWEEP_MAX and some beyond, with all arguments zero. The filter has the
 * shapes MacBox's has: plain allows (cached by the kernel), allows that
 * depend on an argument (not cached), a refusal that returns an errno, a
 * TRAP, a LOG and a KILL_PROCESS, and a second stacked filter (the cache
 * is the intersection of both). Each number's outcome must match the rule
 * table and be the same at every level.
 *
 *   seccomp-cache-test            the check (as /init in QEMU it powers off)
 *   seccomp-cache-test --bench N  also time N filtered getpid() at each level
 *
 * Exit status 0 = PASS. Needs root to change the level; without the
 * parameter file it runs once at the kernel's own setting.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__m68k__)
#define TEST_ARCH AUDIT_ARCH_M68K
#elif defined(__aarch64__)
#define TEST_ARCH AUDIT_ARCH_AARCH64
#elif defined(__x86_64__)
#define TEST_ARCH AUDIT_ARCH_X86_64
#else
#error "add the AUDIT_ARCH of this architecture"
#endif

#define PARAM "/sys/module/kernel/parameters/seccomp_cache_first"
#define MARK 3001	/* errno of a refused call (first filter) */
#define MARK2 3002	/* errno of the stacked filter's refusal */
#define SWEEP_MAX 520

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define LO 4
#else
#define LO 0
#endif
#define ARG_LO(i) (offsetof(struct seccomp_data, args) + 8 * (i) + LO)

enum cls { C_RUN, C_MARK, C_MARK2, C_TRAP, C_SKIP };
static const char *cls_name[] = { "ran", "refused", "refused(2nd)", "trapped", "skipped" };

#define TRAP_NR __NR_getsid		/* SECCOMP_RET_TRAP */
#define LOG_NR __NR_getpriority		/* SECCOMP_RET_LOG: runs, not cached */
#ifdef __NR_getresuid32
#define KILL_NR __NR_getresuid32	/* SECCOMP_RET_KILL_PROCESS */
#else
#define KILL_NR __NR_getresuid
#endif
#define COND_NR __NR_prctl		/* allowed only for PR_GET_DUMPABLE */
#define STACK_NR __NR_getppid		/* refused by the second filter */

/* plain allows: decided by the number alone, so the kernel caches them */
static const long plain[] = {
	__NR_getpid, __NR_getppid, __NR_gettid, __NR_sched_yield, __NR_write,
	__NR_exit, __NR_exit_group, __NR_rt_sigreturn,
#ifdef __NR_sigreturn
	__NR_sigreturn,
#endif
#ifdef __NR_getpgrp
	__NR_getpgrp,
#endif
#ifdef __NR_get_thread_area
	__NR_get_thread_area,
#endif
#ifdef __NR_getuid32
	__NR_getuid32, __NR_getgid32, __NR_geteuid32,
#else
	__NR_getuid, __NR_getgid, __NR_geteuid,
#endif
#ifdef __NR_clock_gettime64
	__NR_clock_gettime64,
#endif
	__NR_clock_gettime, __NR_read, __NR_close, __NR_rt_sigprocmask, __NR_seccomp,
};
/* numbers the sweep must not call with zero arguments */
static long skip_nr[] = {
	__NR_exit, __NR_exit_group, __NR_rt_sigreturn,
#ifdef __NR_sigreturn
	__NR_sigreturn,
#endif
	__NR_read, __NR_close, __NR_rt_sigprocmask, __NR_seccomp, KILL_NR,
};

static int nplain = sizeof plain / sizeof plain[0];

static int is_plain(long nr)
{
	for (int i = 0; i < nplain; i++)
		if (plain[i] == nr) return 1;
	return 0;
}

static int is_skip(long nr)
{
	for (size_t i = 0; i < sizeof skip_nr / sizeof skip_nr[0]; i++)
		if (skip_nr[i] == nr) return 1;
	return 0;
}

/* the rule table, as the outcome of a call with all arguments zero */
static enum cls expected(long nr, int stacked)
{
	if (is_skip(nr)) return C_SKIP;
	if (stacked && nr == STACK_NR) return C_MARK2;
	if (is_plain(nr) || nr == LOG_NR) return C_RUN;
	if (nr == TRAP_NR) return C_TRAP;
	return C_MARK;	/* COND_NR with option 0 too */
}

struct prog { struct sock_filter f[256]; int n; };

static void emit(struct prog *p, uint16_t code, uint32_t k, uint8_t jt, uint8_t jf)
{
	struct sock_filter s = { code, jt, jf, k };
	p->f[p->n++] = s;
}

static int install(struct prog *p)
{
	struct sock_fprog fp = { (unsigned short)p->n, p->f };
	return syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &fp);
}

/* filter 1: a linear list (the kernel's cache does not care about shape) */
static void build1(struct prog *p)
{
	p->n = 0;
	emit(p, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch), 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, TEST_ARCH, 1, 0);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS, 0, 0);
	emit(p, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr), 0, 0);
	for (int i = 0; i < nplain; i++) {
		emit(p, BPF_JMP | BPF_JEQ | BPF_K, plain[i], 0, 1);
		emit(p, BPF_RET | BPF_K, SECCOMP_RET_ALLOW, 0, 0);
	}
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, TRAP_NR, 0, 1);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_TRAP | 7, 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, LOG_NR, 0, 1);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_LOG, 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, KILL_NR, 0, 1);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS, 0, 0);
	/* prctl: allowed if the option is PR_GET_DUMPABLE in args[0] or, for
	 * m68k 6.18's shifted syscall_get_arguments(), args[1] */
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, COND_NR, 0, 5);
	emit(p, BPF_LD | BPF_W | BPF_ABS, ARG_LO(0), 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, PR_GET_DUMPABLE, 2, 0);
	emit(p, BPF_LD | BPF_W | BPF_ABS, ARG_LO(1), 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, PR_GET_DUMPABLE, 0, 1);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_ALLOW, 0, 0);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_ERRNO | MARK, 0, 0);
}

/* filter 2, stacked: refuses one call filter 1 allows plainly */
static void build2(struct prog *p)
{
	p->n = 0;
	emit(p, BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr), 0, 0);
	emit(p, BPF_JMP | BPF_JEQ | BPF_K, STACK_NR, 0, 1);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_ERRNO | MARK2, 0, 0);
	emit(p, BPF_RET | BPF_K, SECCOMP_RET_ALLOW, 0, 0);
}

static volatile long trapped_nr = -2;

static void on_sigsys(int sig, siginfo_t *si, void *uc)
{
	(void)sig; (void)uc;
	trapped_nr = si->si_syscall;
}

struct outcome { long nr; signed char cls; };

static enum cls call_one(long nr)
{
	trapped_nr = -2;
	errno = 0;
	long r = syscall(nr, 0, 0, 0, 0, 0, 0);
	if (trapped_nr == nr) return C_TRAP;
	if (r == -1 && errno == MARK) return C_MARK;
	if (r == -1 && errno == MARK2) return C_MARK2;
	return C_RUN;
}

static long sweep_list(long *out)
{
	long n = 0;
	out[n++] = -1;
	for (long nr = 0; nr <= SWEEP_MAX; nr++) out[n++] = nr;
	out[n++] = 0x1000;
	out[n++] = 0x7fffffff;
	return n;
}

/* child: install the filter(s), sweep, write outcomes to fd */
static void child_sweep(int fd, int stacked)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_sigsys;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSYS, &sa, NULL);
	struct prog p;
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) _exit(10);
	build1(&p);
	if (install(&p)) _exit(11);
	if (stacked) { build2(&p); if (install(&p)) _exit(12); }
	static long nrs[SWEEP_MAX + 8];
	long n = sweep_list(nrs);
	static struct outcome o[SWEEP_MAX + 8];
	for (long i = 0; i < n; i++) {
		o[i].nr = nrs[i];
		o[i].cls = is_skip(nrs[i]) ? C_SKIP : call_one(nrs[i]);
	}
	/* the conditional allow with its matching argument */
	errno = 0;
	long r = syscall(COND_NR, PR_GET_DUMPABLE, 0, 0, 0, 0);
	o[n].nr = -100; o[n].cls = (r == -1 && errno == MARK) ? C_MARK : C_RUN; n++;
	size_t len = n * sizeof o[0];
	if (write(fd, o, len) != (ssize_t)len) _exit(13);
	_exit(0);
}

static int get_level(void)
{
	char b[16] = "";
	int fd = open(PARAM, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t r = read(fd, b, sizeof b - 1);
	close(fd);
	return r > 0 ? atoi(b) : -1;
}

static int set_level(int lv)
{
	char b[4];
	int fd = open(PARAM, O_WRONLY);
	if (fd < 0) return -1;
	int n = snprintf(b, sizeof b, "%d", lv);
	int r = write(fd, b, n) == n ? 0 : -1;
	close(fd);
	return r == 0 && get_level() == lv ? 0 : -1;
}

static int run_sweep(int stacked, struct outcome *o, long *n)
{
	int pfd[2];
	if (pipe(pfd)) return -1;
	pid_t pid = fork();
	if (pid == 0) { close(pfd[0]); child_sweep(pfd[1], stacked); }
	close(pfd[1]);
	size_t got = 0, want = (SWEEP_MAX + 8) * sizeof o[0];
	ssize_t r;
	while ((r = read(pfd[0], (char *)o + got, want - got)) > 0) got += r;
	close(pfd[0]);
	int st;
	waitpid(pid, &st, 0);
	if (!WIFEXITED(st) || WEXITSTATUS(st)) {
		printf("seccomp-cache-test: sweep child failed (status 0x%x)\n", st);
		return -1;
	}
	*n = got / sizeof o[0];
	return 0;
}

static int kill_test(void)
{
	pid_t pid = fork();
	if (pid == 0) {
		struct prog p;
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
		build1(&p);
		if (install(&p)) _exit(11);
		syscall(KILL_NR, 0, 0, 0);
		_exit(20);	/* not killed */
	}
	int st;
	waitpid(pid, &st, 0);
	return WIFSIGNALED(st) && WTERMSIG(st) == SIGSYS ? 0 : -1;
}

static int same(const struct outcome *a, long na, const struct outcome *b, long nb)
{
	if (na != nb) return 0;
	for (long i = 0; i < na; i++)
		if (a[i].nr != b[i].nr || a[i].cls != b[i].cls) return 0;
	return 1;
}

static double now_us(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e6 + ts.tv_nsec / 1e3;
}

/* time n getpid() in a child: unfiltered, then under filter 1 */
static void bench(int n, int lv)
{
	int pfd[2];
	if (pipe(pfd)) return;
	pid_t pid = fork();
	if (pid == 0) {
		double t[3];
		t[0] = now_us();
		for (int i = 0; i < n; i++) syscall(__NR_getpid);
		t[1] = now_us();
		struct prog p;
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
		build1(&p);
		if (install(&p)) _exit(11);
		double t2 = now_us();
		for (int i = 0; i < n; i++) syscall(__NR_getpid);
		t[2] = now_us() - t2;
		t[1] -= t[0];
		write(pfd[1], t + 1, 2 * sizeof(double));
		_exit(0);
	}
	close(pfd[1]);
	double t[2] = { 0, 0 };
	read(pfd[0], t, sizeof t);
	close(pfd[0]);
	waitpid(pid, NULL, 0);
	printf("seccomp-cache-test: bench level %d: getpid %.2f us unfiltered, %.2f us filtered (+%.2f us), n=%d\n",
	       lv, t[0] / n, t[1] / n, (t[1] - t[0]) / n, n);
}

int main(int argc, char **argv)
{
	int nbench = 0;
	if (argc > 2 && !strcmp(argv[1], "--bench")) nbench = atoi(argv[2]);
	int is_init = getpid() == 1;
	if (is_init) {
		mkdir("/sys", 0755);
		mkdir("/proc", 0755);
		mount("sysfs", "/sys", "sysfs", 0, NULL);
		mount("proc", "/proc", "proc", 0, NULL);
		if (!nbench) nbench = 2000;
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	int orig = get_level();
	int levels[3] = { 0, 1, 2 }, nlv = 3;
	if (orig < 0) { levels[0] = -1; nlv = 1; }
	printf("seccomp-cache-test: %s, level now %d, sweep -1..%d and 2 more\n",
	       orig < 0 ? "no seccomp_cache_first parameter" : PARAM, orig, SWEEP_MAX);

	static struct outcome ref[2][SWEEP_MAX + 8], cur[SWEEP_MAX + 8];
	long nref[2] = { 0, 0 }, ncur;
	int fail = 0;
	for (int li = 0; li < nlv; li++) {
		int lv = levels[li];
		if (lv >= 0 && set_level(lv)) {
			printf("seccomp-cache-test: cannot set level %d (root?)\n", lv);
			fail = 1;
			break;
		}
		for (int stacked = 0; stacked < 2; stacked++) {
			if (run_sweep(stacked, cur, &ncur)) { fail = 1; continue; }
			int counts[5] = { 0 }, bad = 0;
			for (long i = 0; i < ncur; i++) {
				enum cls want = cur[i].nr == -100 ? C_RUN : expected(cur[i].nr, stacked);
				counts[(int)cur[i].cls]++;
				if (cur[i].cls != (signed char)want) {
					if (bad++ < 10)
						printf("seccomp-cache-test: level %d%s: nr %ld %s, expected %s\n", lv,
						       stacked ? " stacked" : "", cur[i].nr, cls_name[(int)cur[i].cls],
						       cls_name[want]);
				}
			}
			if (li == 0) { memcpy(ref[stacked], cur, sizeof cur); nref[stacked] = ncur; }
			else if (!same(ref[stacked], nref[stacked], cur, ncur)) {
				printf("seccomp-cache-test: level %d%s differs from level %d\n", lv,
				       stacked ? " stacked" : "", levels[0]);
				bad++;
			}
			printf("seccomp-cache-test: level %d%s: %ld numbers: %d ran, %d refused, %d refused by the 2nd filter, "
			       "%d trapped, %d skipped: %s\n", lv, stacked ? " stacked" : "", ncur, counts[C_RUN],
			       counts[C_MARK], counts[C_MARK2], counts[C_TRAP], counts[C_SKIP], bad ? "FAIL" : "ok");
			fail |= bad != 0;
		}
		int k = kill_test();
		printf("seccomp-cache-test: level %d: KILL_PROCESS rule kills with SIGSYS: %s\n", lv, k ? "FAIL" : "ok");
		fail |= k != 0;
		if (nbench > 0) bench(nbench, lv);
	}
	if (orig >= 0) set_level(orig);
	printf("seccomp-cache-test: %s\n", fail ? "FAIL" : "PASS");
	if (is_init) {
		sync();
		reboot(RB_POWER_OFF);
	}
	return fail;
}
