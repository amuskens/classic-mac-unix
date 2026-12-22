/*
 * seccomp-cache-test: checks the seccomp action-cache fast paths of
 * patches/kernel/0124 (and works on any kernel). Run as any user:
 *
 *   seccomp-cache-test [ITERATIONS]
 *
 * The child processes install filters with rules the action cache can
 * hold (always allow), rules it cannot (errno, trap, rules on
 * arguments) and stacked filters, and check every result. The fast path
 * is on when /sys/module/kernel/parameters/seccomp_cache_first reads 2;
 * root can write 1 or 0 there to compare. The timing loop is a cached system call
 * with and without a filter (in QEMU a timing is no real Mac's).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LD_NR BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr))
/* The low word of the first argument. m68k's syscall_get_arguments() puts
 * the system call number in args[0] and the arguments in args[1..5]
 * (docs/known-issues.md); arg_shift is 1 there. */
static int arg_shift;
#define LD_ARG0 BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]) + 8 * arg_shift + 4)
#define IS(nr, skip) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, (nr), 0, (skip))
#define RET(v) BPF_STMT(BPF_RET | BPF_K, (v))

static int failures;
static void check(const char *what, int ok)
{
	printf("  %-56s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok)
		failures++;
}

static int install(struct sock_filter *f, unsigned short n)
{
	struct sock_fprog p = { n, f };
	return syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &p);
}

static volatile sig_atomic_t sigsys_nr = -1;
static void on_sigsys(int sig, siginfo_t *si, void *uc)
{
	(void)sig; (void)uc;
	sigsys_nr = si->si_syscall;
}

static double now_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1e6 + t.tv_nsec / 1e3;
}

static double getpid_loop(int n)
{
	double t0 = now_us();
	for (int i = 0; i < n; i++)
		syscall(__NR_getpid);
	return (now_us() - t0) / n;
}

/* As macbox's detect_arg_shift: getppid(7) under a filter that answers
 * with args[0] as the errno gives 7, or the number of getppid. */
static int detect_arg_shift(void)
{
	pid_t c = fork();
	if (c == 0) {
		struct sock_filter f[] = {
			LD_NR,
			IS(__NR_getppid, 1), BPF_JUMP(BPF_JMP | BPF_JA, 1, 0, 0),
			RET(SECCOMP_RET_ALLOW),
			BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args[0]) + 4),
			BPF_STMT(BPF_ALU | BPF_AND | BPF_K, 0xfff),
			BPF_STMT(BPF_ALU | BPF_OR | BPF_K, SECCOMP_RET_ERRNO),
			BPF_STMT(BPF_RET | BPF_A, 0),
		};
		prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
		if (install(f, sizeof f / sizeof f[0]))
			_exit(100);
		errno = 0;
		syscall(__NR_getppid, 7);
		_exit(errno == 7 ? 0 : errno == __NR_getppid ? 1 : 101);
	}
	int st;
	waitpid(c, &st, 0);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 102;
}

static int child(int iterations)
{
	double bare = getpid_loop(iterations);
	pid_t pid = getpid(), ppid = getppid();

	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	/* Filter 1: getppid -> EPERM, uname -> TRAP, getpriority allowed
	 * only for PRIO_PROCESS (a rule on an argument), the rest allowed. */
	struct sock_filter f1[] = {
		LD_NR,
		IS(__NR_getppid, 1), RET(SECCOMP_RET_ERRNO | EPERM),
		IS(__NR_uname, 1), RET(SECCOMP_RET_TRAP),
		IS(__NR_getpriority, 4),
		LD_ARG0,
		IS(PRIO_PROCESS, 1), RET(SECCOMP_RET_ALLOW),
		RET(SECCOMP_RET_ERRNO | EACCES),
		RET(SECCOMP_RET_ALLOW),
	};
	check("install filter 1", install(f1, sizeof f1 / sizeof f1[0]) == 0);

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_sigsys;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSYS, &sa, NULL);

	check("getpid (cached allow) returns the pid", syscall(__NR_getpid) == pid);
	errno = 0;
	check("getppid (errno rule) gives EPERM", syscall(__NR_getppid) == -1 && errno == EPERM);
	errno = 0;
	check("getpriority(PRIO_PROCESS) passes the argument rule",
	      syscall(__NR_getpriority, PRIO_PROCESS, 0) != -1);
	errno = 0;
	check("getpriority(PRIO_PGRP) gives EACCES",
	      syscall(__NR_getpriority, PRIO_PGRP, 0) == -1 && errno == EACCES);
	sigsys_nr = -1;
	syscall(__NR_uname, NULL);
	check("uname (trap rule) raises SIGSYS with its number", sigsys_nr == __NR_uname);

	/* Arguments survive the fast path: a write and a 5-argument call. */
	int p[2];
	char buf[8] = { 0 };
	check("pipe2", syscall(__NR_pipe2, p, 0) == 0);
	check("write of 5 bytes", syscall(__NR_write, p[1], "hello", 5) == 5);
	check("read gets them back", syscall(__NR_read, p[0], buf, sizeof buf) == 5 && !memcmp(buf, "hello", 5));
	struct timeval tv = { 0, 1000 };
	fd_set rd;
	FD_ZERO(&rd);
	FD_SET(p[0], &rd);
	errno = 0;
#ifdef __NR__newselect
	long sel = syscall(__NR__newselect, p[0] + 1, &rd, NULL, NULL, &tv);
#else
	long sel = syscall(__NR_select, p[0] + 1, &rd, NULL, NULL, &tv);
#endif
	check("select with 5 arguments times out on an empty pipe", sel == 0);
	errno = 0;
	check("an unknown system call number gives ENOSYS", syscall(9999) == -1 && errno == ENOSYS);
	errno = 0;
	check("a negative system call number gives ENOSYS", syscall(-1) == -1 && errno == ENOSYS);

	double filtered = getpid_loop(iterations);

	/* Filter 2 on top: getpid -> errno 42. The cache of the stack must
	 * no longer allow it. */
	struct sock_filter f2[] = {
		LD_NR,
		IS(__NR_getpid, 1), RET(SECCOMP_RET_ERRNO | 42),
		RET(SECCOMP_RET_ALLOW),
	};
	check("install filter 2", install(f2, sizeof f2 / sizeof f2[0]) == 0);
	errno = 0;
	check("getpid now gives errno 42 (stacked filter)", syscall(__NR_getpid) == -1 && errno == 42);
	check("gettid (still cached) returns a thread id", syscall(__NR_gettid) == pid);
	errno = 0;
	check("getppid still gives EPERM", syscall(__NR_getppid) == -1 && errno == EPERM);
	(void)ppid;

	printf("getpid: %.2f us bare, %.2f us under a filter (%d calls)\n", bare, filtered, iterations);
	return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
	int iterations = argc > 1 ? atoi(argv[1]) : 20000;
	char state[8] = "?";
	FILE *f = fopen("/sys/module/kernel/parameters/seccomp_cache_first", "r");
	if (f) {
		if (!fgets(state, sizeof state, f))
			strcpy(state, "?");
		state[strcspn(state, "\n")] = 0;
		fclose(f);
	}
	arg_shift = detect_arg_shift();
	printf("seccomp_cache_first: %s, arguments from args[%d]\n", state, arg_shift);
	if (arg_shift > 1) {
		printf("FAIL: cannot tell where the arguments are (%d)\n", arg_shift);
		return 1;
	}
	fflush(stdout);
	pid_t c = fork();
	if (c == 0)
		_exit(child(iterations));
	int st;
	waitpid(c, &st, 0);
	int ok = WIFEXITED(st) && WEXITSTATUS(st) == 0;
	printf("%s\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}
