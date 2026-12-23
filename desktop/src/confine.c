/*
 * confine.c - Landlock and seccomp for a process that shuts itself in
 * (confine.h). The structures and numbers of the two kernel interfaces are
 * written out here, so that the file builds with any C library and, for
 * the filter's host test, on a system that is not Linux.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include "confine.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

char confine_why[160];

/* ------------------------------------------------------- the filter */

enum {
	BPF_LD_ABS = 0x20,	/* A = the 32-bit word at offset k */
	BPF_AND_K = 0x54,
	BPF_JEQ_K = 0x15,
	BPF_RET_K = 0x06
};
enum { DATA_NR = 0, DATA_ARCH = 4, DATA_ARGS = 16, DATA_SIZE = 64 };	/* struct seccomp_data */

/*
 * One comparison with the number for each call, in the order given, and
 * its answer right behind it. An entry without values ends in ALLOW
 * without loading an argument, which lets the kernel answer for that
 * number from its cache without running the filter (docs/sandbox.md 2.3);
 * the others run it, so the caller lists the frequent ones first.
 */
int confine_filter(ConfineInsn *out, int max, const ConfineCall *calls, int n, uint32_t arch, int arg0, uint32_t refuse)
{
	int k = 0;
#define PUT(c, t, f, v) do { \
		if (k >= max) return -1; \
		out[k].code = (c); out[k].jt = (uint8_t)(t); out[k].jf = (uint8_t)(f); out[k].k = (v); k++; \
	} while (0)
	PUT(BPF_LD_ABS, 0, 0, DATA_ARCH);
	PUT(BPF_JEQ_K, 1, 0, arch);
	PUT(BPF_RET_K, 0, 0, CONFINE_RET_KILL);
	PUT(BPF_LD_ABS, 0, 0, DATA_NR);
	for (int i = 0; i < n; i++) {
		const ConfineCall *c = &calls[i];
		uint32_t fails = c->err ? CONFINE_RET_ERRNO | (uint32_t)c->err : refuse;
		if (!c->values) {
			PUT(BPF_JEQ_K, 0, 1, (uint32_t)c->nr);
			PUT(BPF_RET_K, 0, 0, c->err ? fails : CONFINE_RET_ALLOW);
			continue;
		}
		int masked = c->mask != 0xffffffffu;
		/* (the kernel takes no filter that reads past its data) */
		if (c->nvalues < 1 || c->nvalues > 200 || c->arg < 0 || arg0 + 8 * c->arg + 4 > DATA_SIZE) return -1;
		PUT(BPF_JEQ_K, 0, 1 + masked + c->nvalues + 2, (uint32_t)c->nr);
		PUT(BPF_LD_ABS, 0, 0, (uint32_t)(arg0 + 8 * c->arg));
		if (masked) PUT(BPF_AND_K, 0, 0, c->mask);
		/* each jumps to the ALLOW behind the refusal */
		for (int j = 0; j < c->nvalues; j++) PUT(BPF_JEQ_K, c->nvalues - j, 0, c->values[j]);
		PUT(BPF_RET_K, 0, 0, fails);
		PUT(BPF_RET_K, 0, 0, CONFINE_RET_ALLOW);
	}
	PUT(BPF_RET_K, 0, 0, refuse);
#undef PUT
	return k;
}

#ifdef CONFINE_BUILT

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

#define AUDIT_ARCH_M68K 4u	/* EM_68K: 32 bits, big-endian */

static void why(const char *text, int err)
{
	if (err) snprintf(confine_why, sizeof confine_why, "%s (%s)", text, strerror(err));
	else snprintf(confine_why, sizeof confine_why, "%s", text);
}

static int no_new_privs(void)
{
	if (!prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0)) return 0;
	why("the kernel refused PR_SET_NO_NEW_PRIVS", errno);
	return -1;
}

/* ---------------------------------------------------------- Landlock */

struct ruleset_attr { uint64_t fs, net, scoped; };
struct path_attr { uint64_t allowed; int32_t parent_fd; } __attribute__((packed));
struct how { uint64_t flags, mode, resolve; };	/* openat2 */
enum { RULE_PATH_BENEATH = 1, NET_BIND_TCP = 1, NET_CONNECT_TCP = 2, SCOPE_ABSTRACT_UNIX = 1, SCOPE_SIGNAL = 2 };
enum { RESOLVE_NO_LINKS = 0x04, RESOLVE_UNDER = 0x08 };	/* RESOLVE_NO_SYMLINKS, RESOLVE_BENEATH */
/* What one file can have, as opposed to a folder. */
#define FILE_RIGHTS (CONFINE_EXECUTE | CONFINE_WRITE_FILE | CONFINE_READ_FILE | CONFINE_TRUNCATE | (1u << 15))

int confine_landlock_abi(void)
{
	static int abi = -1;
	if (abi < 0) {
		long r = syscall(__NR_landlock_create_ruleset, NULL, 0, 1 /* the version */);
		abi = r < 0 ? 0 : (int)r;
		if (r < 0) why(errno == EOPNOTSUPP ? "Landlock is switched off in this kernel (lsm=)" : "this kernel has no Landlock", 0);
	}
	return abi;
}

/* Version 6 or nothing. An older Landlock cannot refuse signals (6), TCP
 * (4) or truncating a file that may only be read (3), and what it cannot
 * refuse is not confined: fcntl could then have the kernel send a signal
 * to any process of the user. The kernel built here has version 7. */
static int landlock_usable(void)
{
	int abi = confine_landlock_abi();
	if (abi >= CONFINE_LANDLOCK_MIN) return 1;
	if (abi > 0) snprintf(confine_why, sizeof confine_why, "this kernel's Landlock is version %d, and version %d is needed",
			      abi, CONFINE_LANDLOCK_MIN);
	return 0;	/* (with none at all, confine_why is set) */
}

int confine_rules(ConfineRules *r, int tcp_connect)
{
	struct ruleset_attr attr = { 0, 0, 0 };
	r->fd = -1;
	r->rules = 0;
	if (!landlock_usable()) return -1;
	/* execute to make-symlink, refer (2), truncate (3), ioctl on devices
	 * (5: never allowed here) */
	r->fs = ((1u << 13) - 1) | CONFINE_REFER | CONFINE_TRUNCATE | 1u << 15;
	attr.fs = r->fs;
	attr.net = NET_BIND_TCP | (tcp_connect ? 0 : NET_CONNECT_TCP);
	attr.scoped = SCOPE_ABSTRACT_UNIX | SCOPE_SIGNAL;
	r->fd = (int)syscall(__NR_landlock_create_ruleset, &attr, sizeof attr, 0);
	if (r->fd < 0) {
		why("the kernel refused a Landlock rule set", errno);
		return -1;
	}
	return 0;
}

int confine_allow(ConfineRules *r, int dirfd, const char *path, uint32_t rights, int follow)
{
	struct how how = { O_PATH | O_CLOEXEC | (follow ? 0 : O_NOFOLLOW), 0, 0 };
	struct stat st;
	if (r->fd < 0 || !path || !path[0]) {
		errno = EINVAL;
		return -1;
	}
	if (!follow) how.resolve = RESOLVE_NO_LINKS | (dirfd >= 0 ? RESOLVE_UNDER : 0);
	/* (every kernel with Landlock has openat2) */
	int fd = (int)syscall(__NR_openat2, dirfd >= 0 ? dirfd : AT_FDCWD, path, &how, sizeof how);
	if (fd < 0) return -1;
	struct path_attr rule = { 0, fd };
	if (fstat(fd, &st) || S_ISLNK(st.st_mode)) {
		close(fd);
		errno = ELOOP;
		return -1;
	}
	if (!S_ISDIR(st.st_mode)) rights &= FILE_RIGHTS;
	rule.allowed = rights & r->fs;
	int result = rule.allowed ? (int)syscall(__NR_landlock_add_rule, r->fd, RULE_PATH_BENEATH, &rule, 0) : 0;
	int err = errno;
	close(fd);
	errno = err;
	if (!result) r->rules++;
	return result ? -1 : 0;
}

int confine_restrict(ConfineRules *r)
{
	if (r->fd < 0) {
		why("there is no Landlock rule set", 0);
		return -1;
	}
	int result = no_new_privs();
	if (!result && syscall(__NR_landlock_restrict_self, r->fd, 0)) {
		why("the kernel refused to apply the Landlock rules", errno);
		result = -1;
	}
	close(r->fd);
	r->fd = -1;
	return result;
}

/* ----------------------------------------------------------- seccomp */

struct fprog { unsigned short len; ConfineInsn *filter; };	/* struct sock_fprog */
enum { SET_MODE_FILTER = 1 };

/*
 * Where does the filter see the first argument? On m68k, 6.18's
 * syscall_get_arguments() puts the system-call number in args[0] and the
 * arguments after it (docs/known-issues.md). A filter makes getppid() fail
 * with the low bits of args[0], and getppid() is called with 7: errno 7
 * means args[0] is the argument, the call's own number means the arguments
 * start at args[1]. -1 if the kernel has no filters.
 *
 * The filter is put on this process and stays: it lets every other call
 * through without looking at an argument, and nothing here asks for its
 * parent. (A child process for it would cost the network helper a fork at
 * every fetch.)
 */
static int arg_shift = -2;

static int find_arg_shift(void)
{
	static ConfineInsn f[] = {
		{ BPF_LD_ABS, 0, 0, DATA_NR },
		{ BPF_JEQ_K, 1, 0, __NR_getppid },
		{ BPF_RET_K, 0, 0, CONFINE_RET_ALLOW },
		{ BPF_LD_ABS, 0, 0, DATA_ARGS + 4 },
		{ BPF_AND_K, 0, 0, 0xfff },
		{ 0x44 /* A |= k */, 0, 0, CONFINE_RET_ERRNO },
		{ 0x16 /* return A */, 0, 0, 0 },
	};
	struct fprog prog = { sizeof f / sizeof f[0], f };
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) || syscall(__NR_seccomp, SET_MODE_FILTER, 0, &prog)) return -1;
	errno = 0;
	if (syscall(__NR_getppid, 7, 7, 7) >= 0) return -1;
	return errno == 7 ? 0 : errno == __NR_getppid ? 1 : -1;
}

int confine_check(int layers)
{
	if ((layers & CONFINE_LANDLOCK) && !landlock_usable()) return -1;
	if (layers & CONFINE_SECCOMP) {
		if (arg_shift == -2) arg_shift = find_arg_shift();
		if (arg_shift < 0) {
			why("this kernel has no seccomp filters", 0);
			return -1;
		}
	}
	return 0;
}

static volatile int refused;
static const char *who_name = "";

int confine_refused(void)
{
	return refused;
}

/* A call that is not on the list arrives here in place of being made. It
 * returns ENOSYS to its caller. Only write() is used: this may be running
 * in the middle of anything. */
static void on_refused(int sig, siginfo_t *si, void *context)
{
	ucontext_t *uc = context;
	int saved = errno;
	(void)sig;
	if (++refused <= 12) {
		char line[120], digits[12];
		size_t n = 0, d = 0;
		unsigned nr = (unsigned)si->si_syscall;
		for (const char *p = who_name; *p && n < 40; p++) line[n++] = *p;
		for (const char *p = ": the confinement refused system call "; *p; p++) line[n++] = *p;
		do digits[d++] = (char)('0' + nr % 10); while (nr /= 10);
		while (d) line[n++] = digits[--d];
		line[n++] = '\n';
		if (write(2, line, n) < 0) { /* nowhere to say it */ }
	}
	uc->uc_mcontext.gregs[0] = -ENOSYS;	/* d0: what the call returns */
	errno = saved;
}

int confine_calls(const ConfineCall *calls, int n, const char *who)
{
	static ConfineInsn insn[1024];
	struct fprog prog = { 0, insn };
	struct sigaction sa;
	if (confine_check(CONFINE_SECCOMP)) return -1;
	int len = confine_filter(insn, sizeof insn / sizeof insn[0], calls, n, AUDIT_ARCH_M68K,
				 DATA_ARGS + 8 * arg_shift + 4, CONFINE_RET_TRAP);
	if (len < 0) {
		why("the list of system calls is too long for one filter", 0);
		return -1;
	}
	prog.len = (unsigned short)len;
	who_name = who;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_refused;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGSYS, &sa, NULL);
	if (no_new_privs()) return -1;
	if (syscall(__NR_seccomp, SET_MODE_FILTER, 0, &prog)) {
		why("the kernel refused the seccomp filter", errno);
		return -1;
	}
	return 0;
}

#else /* not built for this system */

static int absent(void)
{
	snprintf(confine_why, sizeof confine_why, "this build of Expedition has no confinement for this kind of computer");
	return -1;
}

int confine_check(int layers) { (void)layers; return absent(); }
int confine_landlock_abi(void) { return 0; }
int confine_rules(ConfineRules *r, int tcp_connect) { (void)tcp_connect; r->fd = -1; r->fs = 0; r->rules = 0; return absent(); }
int confine_allow(ConfineRules *r, int dirfd, const char *path, uint32_t rights, int follow)
{
	(void)r; (void)dirfd; (void)path; (void)rights; (void)follow;
	errno = ENOSYS;
	return -1;
}
int confine_restrict(ConfineRules *r) { (void)r; return absent(); }
int confine_calls(const ConfineCall *calls, int n, const char *who) { (void)calls; (void)n; (void)who; return absent(); }
int confine_refused(void) { return 0; }

#endif
