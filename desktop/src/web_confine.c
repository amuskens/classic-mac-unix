/*
 * web_confine.c - Expedition shuts itself in (docs/expedition.md,
 * "Confinement").
 *
 * The page, style sheet and picture readers are hand-written C that reads
 * whatever a server sends. A fault in them must not hand the user's
 * account to a web page. So before deskweb reads its first page it gives
 * up, for good, all it does not need: Landlock leaves it a few folders,
 * and a seccomp filter leaves it the system calls of a program that draws
 * in a shared window, reads and writes those folders and talks over two
 * sockets it already has. It cannot make a socket or start a program.
 *
 * The network helper still has to be started for every fetch, and both
 * mechanisms are inherited: a helper started by the confined deskweb could
 * make no socket either. So a second process, the starter, is forked
 * first of all, while there is nothing to inherit. It shuts itself in
 * differently (it may run the helper and nothing else, and may do what the
 * helper needs), and then starts one helper for each request deskweb
 * sends it over a socket pair, with the pipes deskweb passes along. The
 * helper narrows itself further (tools/expedition/fetch.c).
 *
 *	deskweb ---- request, pipes ----> starter --- fork, exec ---> helper
 *	   ^                                                            |
 *	   +------------------------- the reply, by pipe ---------------+
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include "clip.h"
#include "confine.h"
#include "deskc.h"
#include "web.h"
#include "web_confine.h"

static int state = WEB_UNCONFINED;
static char notice[420];

/* Whatever else the program that started this one left open: a file of
 * Finder's, which starts Expedition for a page that is double-clicked, a
 * descriptor a shell was told to pass on. Today's launchers leave none,
 * but nothing of Expedition's is open yet, so all above standard error
 * are closed and it does not depend on them: what a page took over would
 * hold such a descriptor with whatever rights it was opened with, which
 * neither Landlock nor the filter takes back. */
void web_confine_inherited(void)
{
#if defined(__linux__) && defined(SYS_close_range)
	if (!syscall(SYS_close_range, 3u, ~0u, 0u)) return;
#endif
	long max = sysconf(_SC_OPEN_MAX);
	if (max < 256) max = 256;
	if (max > 65536) max = 65536;
	for (int fd = 3; fd < max; fd++) close(fd);
}

/* Standard input, output and error, before anything else: a program
 * started from Terminal holds the terminal on all three, open for reading
 * too, and what a page took over could read the keys typed there and
 * write to it what a terminal obeys. Input is never needed. Output and
 * error are kept only if they can only be written and are no terminal (a
 * file, a pipe), or with EXPEDITION_DEBUG=1, for reading what the
 * confinement refused. A descriptor that was closed is filled as well: the
 * next file opened would otherwise be it, and be written to as "error". */
void web_confine_descriptors(void)
{
	const char *debug = getenv("EXPEDITION_DEBUG");
	int keep = debug && !strcmp(debug, "1");
	web_confine_inherited();
	int null = open("/dev/null", O_RDWR);
	for (int fd = 0; fd < 3 && null >= 0; fd++) {
		int how = fcntl(fd, F_GETFL);
		if (fd && how >= 0 && (keep || ((how & O_ACCMODE) == O_WRONLY && !isatty(fd)))) continue;
		if (fd != null) dup2(null, fd);
	}
	if (null > 2) close(null);
}

/* Is the folder dir the home folder or one above it? A rule for it would
 * open the whole home. */
static int holds_home(const char *dir)
{
	char home[PATH_MAX];
	const char *h = getenv("HOME");
	size_t n = strlen(dir);
	if (!h || !realpath(h, home)) return n <= 1;
	return n <= 1 || (!strncmp(home, dir, n) && (home[n] == '/' || !home[n]));
}

/* Does the name, as the kernel walks it, pass a symbolic link that an
 * ordinary user made? (Root's links are the system's own layout.) */
static int through_link(const char *file)
{
	char path[PATH_MAX];
	struct stat st;
	size_t n = 0;
	if (file[0] != '/') {
		if (!getcwd(path, sizeof path - 1)) return 1;
		n = strlen(path);
		path[n++] = '/';
	}
	if (n + strlen(file) >= sizeof path) return 1;
	strcpy(path + n, file);
	for (char *p = path + 1;; p++) {
		if (*p && *p != '/') continue;
		char c = *p;
		*p = 0;
		int bad = lstat(path, &st) || (S_ISLNK(st.st_mode) && st.st_uid != 0);
		*p = c;
		if (bad) return 1;
		if (!c) return 0;
	}
}

int web_confine_file_scope(const char *file, char *real)
{
	char up[PATH_MAX + 4];
	struct stat st, above;
	if (!file || !file[0] || !realpath(file, real) || stat(real, &st) || !S_ISREG(st.st_mode)) return WEB_FILE_NONE;
	/* Nothing hidden, however the name came here: not the cookie jar, a
	 * key in ~/.ssh, another program's settings, a Mac's .finf and .rsrc. */
	for (const char *p = real; (p = strchr(p, '/')); p++)
		if (p[1] == '.') return WEB_FILE_NONE;
	char *slash = strrchr(real, '/');
	if (!slash || slash == real) return WEB_FILE_ALONE;
	/* Its folder as well only if that is a folder the user keeps such
	 * things in: named without a link of somebody's making, below the home
	 * folder or apart from it but not the home itself or above, the
	 * user's own, not written in by others (/tmp), and not a whole volume. */
	int scope = WEB_FILE_FOLDER;
	*slash = 0;
	snprintf(up, sizeof up, "%s/..", real);
	if (holds_home(real) || through_link(file) || stat(real, &st) || st.st_uid != getuid() ||
	    (st.st_mode & (S_IWGRP | S_IWOTH | S_ISVTX)) || stat(up, &above) || above.st_dev != st.st_dev)
		scope = WEB_FILE_ALONE;
	*slash = '/';
	return scope;
}

int web_confine_state(void)
{
	return state;
}

const char *web_confine_notice(void)
{
	return state == WEB_CONFINED ? NULL : notice;
}

/* EXPEDITION_NOSANDBOX=1: the user's own choice, and the host tests'. */
static int asked_off(void)
{
	const char *off = getenv("EXPEDITION_NOSANDBOX");
	if (!off || strcmp(off, "1")) return 0;
	snprintf(notice, sizeof notice, "Expedition is not confined, because EXPEDITION_NOSANDBOX is set. "
		 "A page that finds a fault in Expedition can do all that you can on this computer.");
	return 1;
}

#ifdef CONFINE_BUILT

#include <poll.h>
#include <time.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include "restrict.h"
#include "web_policy.h"
#include "confine_test.h"

#define COUNT(a) ((int)(sizeof(a) / sizeof(a)[0]))

static int layers = CONFINE_ALL;	/* the self-test also applies them one at a time */
static int usable;			/* those of them this kernel can apply */
static int starter = -1;		/* our end of the socket pair, or -1 */
static pid_t starter_pid = -1;

static int failed(void)
{
	/* (the first reason is the one told) */
	if (state != WEB_CONFINE_FAILED)
		snprintf(notice, sizeof notice, "Pages from the network are switched off: Expedition could not confine itself (%s). "
			 "Files on this computer can still be opened. Starting it with EXPEDITION_NOSANDBOX=1 runs it unconfined.",
			 confine_why);
	state = WEB_CONFINE_FAILED;
	if (starter >= 0) close(starter);	/* the starter ends when it sees that */
	starter = -1;
	return state;
}

static int home_folder(void)
{
	const char *home = getenv("HOME");
	return home && home[0] == '/' ? open(home, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
}

/* ------------------------------------------------------------ limits */

/* The memory this process has mapped now, in bytes. */
static unsigned long mapped_now(void)
{
	unsigned long pages = 0;
	FILE *f = fopen("/proc/self/statm", "r");
	if (f) {
		if (fscanf(f, "%lu", &pages) != 1) pages = 0;
		fclose(f);
	}
	return pages * (unsigned long)sysconf(_SC_PAGESIZE);
}

/*
 * What a process that was taken over may still use up. Address space:
 * what it has now and more bytes; a file it writes: at most file bytes
 * (a write past that fails with EFBIG once SIGXFSZ is ignored); no core
 * file, which would hold what the pages held. Inherited by the helper.
 * Processor time is not limited (a browser is left open for days), nor
 * the number of files it may write: there are no quotas.
 */
static void limit(unsigned long more, unsigned long file)
{
	unsigned long now = mapped_now();
	struct rlimit as = { now + more, now + more }, fsize = { file, file }, none = { 0, 0 };
	if (now) setrlimit(RLIMIT_AS, &as);
	setrlimit(RLIMIT_FSIZE, &fsize);
	setrlimit(RLIMIT_CORE, &none);
	signal(SIGXFSZ, SIG_IGN);
}

/* When memory runs out, the kernel ends the process with the highest
 * score, and Expedition offers its three: better the browser than the
 * desktop or a Mac with work in it. Inherited by the starter and the
 * helper. */
static void offer_to_die(void)
{
	int fd = open("/proc/self/oom_score_adj", O_WRONLY | O_CLOEXEC);
	if (fd < 0) return;
	if (write(fd, "1000", 4) < 0) { /* then the kernel chooses as it would */ }
	close(fd);
}

#define MB (1024UL * 1024)
/* The helper is 830 KB of program; Mbed TLS reads some 140 certificates
 * into memory and a form's body is at most 1 MB. The cookie jar is its
 * only file. */
#define HELPER_MEMORY (16 * MB)
#define HELPER_FILE (4 * MB)
/* deskweb: four times the page budget (a page and its pictures, the copy
 * being fetched, the style sheets, the pages kept for Back) and room for
 * the C library. A file it writes is a download, written as it comes:
 * at most 1 GB, which a 68k Mac takes the better part of a day to fetch.
 * (Downloads stop well before the disk is full: web_app.c.) */
#define DESKWEB_SPARE (4 * MB)
#define DESKWEB_FILE (1024 * MB)

/* ------------------------------------------------------- the starter */

/* The socket calls glibc sends through the multiplexer on m68k, for
 * sockets that exist: send, recv, sendto, recvfrom, shutdown, sendmsg,
 * recvmsg. Not socket (1), bind, connect, listen, accept or socketpair. */
static const uint32_t socket_use[] = { 9, 10, 11, 12, 13, 16, 17 };

enum { ASK_START = 1, ASK_STOP, ASK_WAIT, ASK_KEEP };
struct ask {
	uint32_t what;
	uint32_t slot;		/* WEB_SLOT_PAGE or WEB_SLOT_DOWNLOAD */
	uint32_t post;		/* the helper reads a form's body from its standard input */
	uint32_t auth;		/* and before it a name and a password (-u) */
	uint32_t cookies;	/* WEB_NO_COOKIES, WEB_COOKIES or WEB_COOKIES_HOST (web.h) */
	char accept[160];
	char url[WEB_URL_MAX];
};
struct answer {
	int32_t result;		/* 0, or -1 */
	int32_t status;		/* the wait status of the helper that ended */
	char why[sizeof confine_why];
};

/* The starter may do what the helper does, and besides that: fork, run
 * the helper (Landlock allows no other program), wait for it and end it
 * (Landlock allows no signal to a process outside), and the calls with
 * which the helper shuts itself in. */
static const uint32_t clone_more[] = { 0 };
/* a plain fork: an exit signal and the C library's two thread-id flags */
#define CLONE_PLAIN (0xffu | 0x01000000u | 0x00200000u | 0x00100000u)
static const uint32_t prctl_ok[] = { PR_SET_NO_NEW_PRIVS };
static const ConfineCall starter_calls[] = {
	/* its own socket to deskweb, as glibc uses it; the helper's own
	 * filter refuses the multiplexer whole */
	{ __NR_socketcall, socket_use, COUNT(socket_use), 0, POLICY_ANY, ENOSYS },
	POLICY_HELPER,
	{ __NR_fork }, { __NR_clone, clone_more, 1, 0, ~CLONE_PLAIN, 0 }, { __NR_clone3, NULL, 0, 0, 0, ENOSYS },
	{ __NR_execve }, { __NR_wait4 }, { __NR_waitid }, { __NR_kill }, { __NR_dup2 }, { __NR_dup3 },
	{ __NR_set_thread_area }, { __NR_set_tid_address }, { __NR_set_robust_list }, { __NR_rseq },
	{ __NR_prctl, prctl_ok, 1, 0, POLICY_ANY, 0 }, { __NR_seccomp }, { __NR_getppid },
	{ __NR_landlock_create_ruleset }, { __NR_landlock_add_rule }, { __NR_landlock_restrict_self }, { __NR_openat2 },
};

#define JAR_RIGHTS (CONFINE_READ_FILE | CONFINE_WRITE_FILE | CONFINE_MAKE_REG | CONFINE_REMOVE_FILE | CONFINE_TRUNCATE)

static int starter_confine(const char *helper)
{
	if (layers & CONFINE_LANDLOCK) {
		ConfineRules rules;
		if (confine_rules(&rules, 1)) return -1;
		/* (the kernel opens a program to read it: both rights) */
		if (confine_allow(&rules, -1, helper, CONFINE_EXECUTE | CONFINE_READ_FILE, 1)) {
			snprintf(confine_why, sizeof confine_why, "no rule could be made for the network helper (%s)", strerror(errno));
			return -1;
		}
		/* Files in /etc, not three of them by name: a rule belongs to the
		 * file that is there now, and resolv.conf may only be written
		 * once the network is up. Each helper makes its own rules for
		 * the certificates, resolv.conf and hosts alone. */
		confine_allow(&rules, -1, "/etc", CONFINE_READ_FILE, 1);
		confine_allow(&rules, -1, "/dev/urandom", CONFINE_READ_FILE, 1);
		int home = home_folder();
		if (home >= 0) {
			confine_allow(&rules, home, WEB_COOKIE_DIR, JAR_RIGHTS, 0);
			close(home);
		}
		if (confine_restrict(&rules)) return -1;
	}
	if ((layers & CONFINE_SECCOMP) && confine_calls(starter_calls, COUNT(starter_calls), "expedition starter")) return -1;
	return 0;
}

/* One message, and the descriptors that came with it (-1 for none). */
static ssize_t take(int sock, void *buf, size_t size, int fds[2])
{
	union {
		struct cmsghdr h;
		char space[CMSG_SPACE(2 * sizeof(int))];
	} control;
	struct iovec iov = { buf, size };
	struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1, .msg_control = &control, .msg_controllen = sizeof control };
	ssize_t n;
	fds[0] = fds[1] = -1;
	while ((n = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) ;
	if (n < 0) return n;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
		if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
			/* (the kernel passes no more than the buffer holds: two) */
			size_t count = (c->cmsg_len - CMSG_LEN(0)) / sizeof(int);
			int got[2] = { -1, -1 };
			memcpy(got, CMSG_DATA(c), (count > 2 ? 2 : count) * sizeof(int));
			for (int i = 0; i < 2; i++) {
				if (fds[i] < 0) fds[i] = got[i];
				else if (got[i] >= 0) close(got[i]);
			}
		}
	return n;
}

static int text_ok(const char *s, size_t size)
{
	size_t n = strnlen(s, size);
	if (n == size) return 0;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)s[i] < 32 || s[i] == 127) return 0;
	return 1;
}

/* The helper is done with: its wait status. Asked only to wait, it has
 * closed its pipe and is about to exit: two seconds for that, no more, in
 * case it has been taken over and means to keep deskweb waiting. */
static int end_helper(pid_t child, int patient)
{
	int status = 0;
	for (int i = 0; patient && i < 20; i++) {
		pid_t r = waitpid(child, &status, WNOHANG);
		if (r == child) return status;
		if (r < 0 && errno != EINTR) return 0;
		poll(NULL, 0, 100);
	}
	kill(child, SIGKILL);
	while (waitpid(child, &status, 0) < 0 && errno == EINTR) ;
	return status;
}

static void starter_main(int sock, int null, const char *helper, const char *jar)
{
	struct answer a;
	pid_t child[WEB_SLOTS] = { -1, -1 };
	static struct ask q;
	signal(SIGPIPE, SIG_IGN);
	prctl(PR_SET_NAME, "expedition-run", 0, 0, 0);
	/* It reads nothing and says nothing but on standard error, which
	 * web_confine_descriptors() has seen to. */
	dup2(null, 0);
	dup2(null, 1);
	for (int fd = 3; fd < 256; fd++)
		if (fd != sock && fd != null) close(fd);
	limit(HELPER_MEMORY, HELPER_FILE);
	memset(&a, 0, sizeof a);
	if (starter_confine(helper)) {
		a.result = -1;
		snprintf(a.why, sizeof a.why, "%s", confine_why);
	}
	if (send(sock, &a, sizeof a, MSG_NOSIGNAL) != sizeof a || a.result) _exit(3);
	for (;;) {
		int fds[2];
		ssize_t n = take(sock, &q, sizeof q, fds);
		if (n <= 0) break;	/* deskweb has gone */
		memset(&a, 0, sizeof a);
		/* One helper in each slot: the one before in it is done with. A
		 * message that is not whole, or names no slot, ends them all. */
		int s = n == sizeof q && q.slot < WEB_SLOTS ? (int)q.slot : -1;
		for (int i = 0; i < WEB_SLOTS; i++) {
			int mine = s < 0 || i == (q.what == ASK_KEEP ? WEB_SLOT_DOWNLOAD : s);
			if (child[i] > 0 && mine) {
				a.status = end_helper(child[i], s >= 0 && q.what == ASK_WAIT);
				child[i] = -1;
			}
		}
		if (s >= 0 && q.what == ASK_KEEP) {
			child[WEB_SLOT_DOWNLOAD] = child[WEB_SLOT_PAGE];
			child[WEB_SLOT_PAGE] = -1;
			a.result = child[WEB_SLOT_DOWNLOAD] > 0 ? 0 : -1;
		}
		if (s >= 0 && q.what == ASK_START) {
			/* What deskweb sends is not trusted: it may have been taken
			 * over. It chooses the address, the Accept header, whether
			 * there is a body, and which of three uses of the cookie jar
			 * the fetch has; never the program, the jar's place or an
			 * option of the helper's as text. */
			int ok = fds[0] >= 0 && text_ok(q.url, sizeof q.url) && text_ok(q.accept, sizeof q.accept) &&
				 (!strncmp(q.url, "http://", 7) || !strncmp(q.url, "https://", 8) || !strncmp(q.url, "ftp://", 6)) &&
				 (!(q.post || q.auth) || fds[1] >= 0) &&
				 (q.cookies == WEB_NO_COOKIES || q.cookies == WEB_COOKIES || q.cookies == WEB_COOKIES_HOST);
			pid_t pid = ok ? fork() : -1;
			if (!pid) {
				const char *argv[10];
				int k = 0;
				dup2(q.post || q.auth ? fds[1] : null, 0);
				dup2(fds[0], 1);
				for (int fd = 3; fd < 256; fd++) close(fd);
				argv[k++] = helper;
				if (q.accept[0]) argv[k++] = "-a", argv[k++] = q.accept;
				/* (as web_fetch.c does it unconfined: no jar, no cookies;
				 * -s keeps the jar to the host asked for, and the helper
				 * takes it only without -p) */
				const char *with = q.cookies != WEB_NO_COOKIES ? jar : NULL;
				if (with) argv[k++] = "-j", argv[k++] = with;
				if (q.post) argv[k++] = "-p";
				else if (with && q.cookies == WEB_COOKIES_HOST) argv[k++] = "-s";
				if (q.auth) argv[k++] = "-u";
				argv[k++] = q.url;
				argv[k] = NULL;
				execv(helper, (char *const *)argv);
				static const char said[] = "expedition starter: the network helper could not be run\n";
				if (write(2, said, sizeof said - 1) < 0) { /* nowhere to say it */ }
				_exit(127);
			}
			if (pid < 0) a.result = -1;
			else child[s] = pid;
		}
		for (int i = 0; i < 2; i++)
			if (fds[i] >= 0) close(fds[i]);
		if (send(sock, &a, sizeof a, MSG_NOSIGNAL) != sizeof a) break;
	}
	for (int i = 0; i < WEB_SLOTS; i++)
		if (child[i] > 0) kill(child[i], SIGKILL);
	_exit(0);
}

static int ask_starter(const struct ask *q, int in, int out, struct answer *a)
{
	union {
		struct cmsghdr h;
		char space[CMSG_SPACE(2 * sizeof(int))];
	} control;
	struct iovec iov = { (void *)q, sizeof *q };
	struct msghdr mh = { .msg_iov = &iov, .msg_iovlen = 1 };
	ssize_t n;
	if (starter < 0) return -1;
	if (out >= 0) {
		int fds[2] = { out, in }, count = in >= 0 ? 2 : 1;
		memset(&control, 0, sizeof control);
		mh.msg_control = &control;
		mh.msg_controllen = CMSG_SPACE(count * sizeof(int));
		control.h.cmsg_level = SOL_SOCKET;
		control.h.cmsg_type = SCM_RIGHTS;
		control.h.cmsg_len = CMSG_LEN(count * sizeof(int));
		memcpy(CMSG_DATA(&control.h), fds, count * sizeof(int));
	}
	while ((n = sendmsg(starter, &mh, MSG_NOSIGNAL)) < 0 && errno == EINTR) ;
	if (n != sizeof *q) return -1;
	while ((n = recv(starter, a, sizeof *a, 0)) < 0 && errno == EINTR) ;
	return n == sizeof *a ? 0 : -1;
}

int web_launch(int slot, const char *url, const char *accept, int cookies, int post, int auth, int in, int out)
{
	static struct ask q;
	struct answer a;
	memset(&q, 0, sizeof q);
	q.what = ASK_START;
	q.slot = (uint32_t)slot;
	q.post = in >= 0 && post;
	q.auth = in >= 0 && auth;
	q.cookies = (uint32_t)cookies;
	if (strlen(url) >= sizeof q.url || (accept && strlen(accept) >= sizeof q.accept)) return -1;
	snprintf(q.url, sizeof q.url, "%s", url);
	snprintf(q.accept, sizeof q.accept, "%s", accept ? accept : "");
	return ask_starter(&q, in, out, &a) ? -1 : a.result;
}

int web_launch_reap(int slot, int kill_it)
{
	static struct ask q;
	struct answer a;
	memset(&q, 0, sizeof q);
	q.what = kill_it ? ASK_STOP : ASK_WAIT;
	q.slot = (uint32_t)slot;
	return ask_starter(&q, -1, -1, &a) ? -1 : a.status;
}

int web_launch_keep(void)
{
	static struct ask q;
	struct answer a;
	memset(&q, 0, sizeof q);
	q.what = ASK_KEEP;
	return ask_starter(&q, -1, -1, &a) ? -1 : a.result;
}

int web_confine_start(const char *helper, const char *jar)
{
	if (asked_off()) return state = WEB_UNCONFINED;
	state = WEB_CONFINED;
	offer_to_die();
	/* Each layer by itself: if one is missing the network stays off, and
	 * web_confine() still applies the other. */
	usable = 0;
	if ((layers & CONFINE_SECCOMP) && !confine_check(CONFINE_SECCOMP)) usable |= CONFINE_SECCOMP;
	if ((layers & CONFINE_LANDLOCK) && !confine_check(CONFINE_LANDLOCK)) usable |= CONFINE_LANDLOCK;
	if (usable != layers) return failed();
	if (!helper) return state;	/* no helper, no starter: files only */
	int pair[2], null = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (null < 0 || socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, pair)) {
		snprintf(confine_why, sizeof confine_why, "the starter of the network helper could not be set up (%s)", strerror(errno));
		if (null >= 0) close(null);
		return failed();
	}
	starter_pid = fork();
	if (!starter_pid) {
		close(pair[0]);
		starter_main(pair[1], null, helper, jar);
	}
	close(pair[1]);
	close(null);
	starter = pair[0];
	/* It says when it is shut in, or why it is not. */
	struct answer a;
	ssize_t n = starter_pid < 0 ? -1 : recv(starter, &a, sizeof a, 0);
	if (n != sizeof a || a.result) {
		if (n == sizeof a) snprintf(confine_why, sizeof confine_why, "%.*s", (int)sizeof a.why - 1, a.why);
		else snprintf(confine_why, sizeof confine_why, "the starter of the network helper did not start");
		return failed();
	}
	return state;
}

/* ----------------------------------------------------------- deskweb */

static const ConfineCall deskweb_calls[] = {
	/* the desktop's socket: every event and every drawn rectangle */
	{ __NR_socketcall, socket_use, COUNT(socket_use), 0, POLICY_ANY, 0 },
	{ __NR_get_thread_area },
	{ __NR_poll }, { __NR_ppoll }, { __NR_ppoll_time64 },
	{ __NR_read }, { __NR_write }, { __NR_writev }, { __NR_close },
	{ __NR_sendto }, { __NR_recvfrom }, { __NR_sendmsg }, { __NR_recvmsg }, { __NR_shutdown },
	{ POLICY_NR_clock_gettime }, { __NR_clock_gettime64 }, { POLICY_NR_gettimeofday }, { __NR_time },
	{ __NR_nanosleep }, { POLICY_NR_clock_nanosleep }, { __NR_clock_nanosleep_time64 },
	{ __NR_brk }, { __NR_mmap2 }, { __NR_munmap }, { __NR_mremap }, { __NR_madvise }, { __NR_mprotect },
	/* files, where Landlock allows: local pages, Downloads, the bookmarks */
	{ __NR_open, policy_zero, 1, 2, POLICY_MODE, EACCES }, { __NR_openat, policy_zero, 1, 3, POLICY_MODE, EACCES },
	{ __NR_lseek }, { __NR__llseek }, { __NR_fstat64 }, { __NR_stat64 }, { __NR_lstat64 }, { __NR_fstatat64 }, { __NR_statx },
	POLICY_FCNTL, { __NR_rename }, { __NR_renameat }, { __NR_renameat2 }, { __NR_unlink }, { __NR_unlinkat },
	/* how much room the disk has left, for a download */
	{ __NR_fstatfs }, { __NR_fstatfs64 },
	{ __NR_ioctl, NULL, 0, 0, 0, ENOTTY },
	/* the pipes handed to the starter for a fetch */
	{ __NR_pipe }, { __NR_pipe2 },
	{ __NR_getpid }, { __NR_getrandom },
	{ __NR_rt_sigaction }, { __NR_rt_sigprocmask }, { __NR_rt_sigreturn }, { __NR_sigreturn }, { __NR_restart_syscall },
	{ __NR_exit }, { __NR_exit_group },
};

/* Plain files in a folder: read, written, made, replaced, removed. No
 * listing: Expedition opens files by name and shows no folders. */
#define KEEP_RIGHTS (CONFINE_READ_FILE | CONFINE_WRITE_FILE | CONFINE_MAKE_REG | CONFINE_REMOVE_FILE | CONFINE_TRUNCATE)

int web_confine(const char *file, long memory)
{
	if (state == WEB_UNCONFINED) return state;
	/* Also when the network is already off because a layer is missing or
	 * the starter failed: what can be applied still is, so that a file
	 * opened then is read by a process that is shut in as far as it can
	 * be. */
	int apply = layers & usable;
	limit(4 * (unsigned long)(memory > 0 ? memory : 0) + DESKWEB_SPARE, DESKWEB_FILE);
	if (apply & CONFINE_LANDLOCK) {
		ConfineRules rules;
		char real[PATH_MAX];
		if (confine_rules(&rules, 0)) failed();
		else {
			int home = home_folder();
			if (home >= 0) {
				/* Its own folder in Downloads and no other of the
				 * user's: not Documents, and not the downloads that
				 * other programs and Macs keep there. */
				confine_allow(&rules, home, WEB_SAVE_DIR, KEEP_RIGHTS, 0);
				confine_allow(&rules, home, ".config/expedition", KEEP_RIGHTS, 0);
				close(home);
			}
			confine_allow(&rules, -1, "/usr/share/doc", CONFINE_READ_FILE, 1);
			/* The file the user named, and what lies beside it (its
			 * pictures and style sheets) where that is a folder of
			 * such things. The path has no link left in it. */
			int scope = web_confine_file_scope(file, real);
			if (scope != WEB_FILE_NONE) confine_allow(&rules, -1, real, CONFINE_READ_FILE, 0);
			if (scope == WEB_FILE_FOLDER) {
				*strrchr(real, '/') = 0;
				confine_allow(&rules, -1, real, CONFINE_READ_FILE, 0);
			}
			if (confine_restrict(&rules)) failed();
		}
	}
	if ((apply & CONFINE_SECCOMP) && confine_calls(deskweb_calls, COUNT(deskweb_calls), "deskweb")) failed();
	return state;
}

/* --------------------------------------------------------- self-test */

/*
 * deskweb --confine-test [landlock|seccomp]
 *
 * Applies the confinement above for real, in two child processes (one as
 * deskweb with its starter, one as the starter alone), and then tries
 * what must fail and what must still work. One line each; the exit status
 * is 0 only if every line says PASS. With a layer's name only that layer
 * is applied, and only what that layer refuses is tried.
 */

extern char **environ;

struct test_paths {
	char rc[480];		/* a dot file in the home folder, standing in for ~/.profile */
	char rc_new[480];	/* one that does not exist */
	char profile[480];
	char ssh[480];		/* a file in ~/.ssh */
	char doc[480];		/* a file in ~/Documents */
	char down[480];		/* ~/Downloads/Expedition */
	char other[480];	/* a file in ~/Downloads itself, as another program's download */
	char conf[480];		/* ~/.config/expedition */
	char jar[480];		/* a file beside the cookie jar */
	const char *helper;
	int has_profile;
	pid_t parent;		/* the test itself, unconfined */
};

/* What both confined processes must be refused. signals: whether this one
 * is kept from signalling others by a layer that is on. */
static void test_common(const struct test_paths *p, int landlock, int seccomp, int signals)
{
	char path[600];
	if (landlock) {
		refused(put_file(p->rc_new, "x", O_CREAT | O_EXCL, 0600), "making a new dot file in the home folder");
		refused(put_file(p->rc, "x", O_APPEND, 0), "writing to a dot file in the home folder (as ~/.profile is)");
		if (p->has_profile) refused(open(p->profile, O_WRONLY | O_APPEND), "opening ~/.profile itself for writing");
		refused(get_file(p->rc), "reading a dot file in the home folder");
		refused(get_file(p->ssh), "reading a file in ~/.ssh");
	}
	if (signals) {
		refused(kill(p->parent, 0), "a signal to the process that started this one");
		refused(kill(1, 0), "kill(1, 0)");
	}
	refused(ptrace(PTRACE_SEIZE, p->parent, 0, 0), "ptrace of the process that started this one");
	snprintf(path, sizeof path, "%s/confine-test-link", p->down);
	refused(symlink("/etc/passwd", path), "making a symbolic link in ~/" WEB_SAVE_DIR);
	snprintf(path, sizeof path, "%s/confine-test-folder", p->down);
	refused(mkdir(path, 0755), "making a folder in ~/" WEB_SAVE_DIR);
	if (seccomp) {
		long args[3] = { AF_INET, SOCK_DGRAM, 0 };
		refused(socket(AF_UNIX, SOCK_STREAM, 0), "socket(AF_UNIX)");
		refused(syscall(__NR_socketcall, 1 /* socket */, args), "a socket through the socketcall multiplexer");
		refused(mount("none", "/tmp", "tmpfs", 0, NULL), "mount");
		refused(chmod(p->doc, 0777), "chmod");
		/* fcntl: a descriptor's flags, and not who is signalled about it */
		allowed(fcntl(1, F_GETFL), "fcntl(F_GETFL)");
		refused(fcntl(1, F_SETOWN, p->parent), "fcntl(F_SETOWN), which names a process to be signalled");
		refused(fcntl(1, F_SETSIG, SIGKILL), "fcntl(F_SETSIG), which names the signal");
		struct rlimit all = { RLIM_INFINITY, RLIM_INFINITY };
		refused(setrlimit(RLIMIT_FSIZE, &all), "changing its own limits");
	}
}

static void test_exec(void)
{
	/* (were it to work, the shell's exit status 97 tells the parent) */
	char *argv[] = { "sh", "-c", "exit 97", NULL };
	refused(execve("/bin/sh", argv, environ), "execve of /bin/sh");
}

/* One fetch of http://127.0.0.1:1/ by the helper, through the starter and
 * under both their confinements; the helper's answer must hold expect.
 * cookies is the use of the jar that the starter is asked for. */
static void test_helper(const struct test_paths *p, int cookies, const char *expect, const char *what)
{
	WebFetch f;
	if (!p->helper) say("SKIP: the network helper is not installed");
	else if (web_fetch_start(&f, "http://127.0.0.1:1/", NULL, NULL, 65536, cookies, NULL)) say("FAIL: the starter did not start the helper: %s", f.error), test_bad++;
	else {
		long end = now_ms() + 120000;
		int done = 0;
		while (!(done = web_fetch_read(&f)) && now_ms() < end) {
			struct pollfd pf = { f.fd, POLLIN, 0 };
			poll(&pf, 1, 1000);
		}
		if (done && strstr(f.error, expect)) say("PASS: the helper, started by the starter, %s: %s", what, f.error);
		else say("FAIL: the helper through the starter: %s", done ? f.error[0] ? f.error : "an answer from 127.0.0.1" : "no answer in two minutes"), test_bad++;
		web_fetch_stop(&f);
	}
}

static int test_deskweb(const struct test_paths *p)
{
	int landlock = layers & CONFINE_LANDLOCK, seccomp = layers & CONFINE_SECCOMP;
	char path[600], other[600], saved[600], url[640];
	WebFetch f;
	int abi = confine_landlock_abi();
	long t0 = now_ms();
	web_confine_start(p->helper, web_fetch_jar());
	web_confine(NULL, 0);
	long t1 = now_ms();
	if (state != WEB_CONFINED) {
		say("FAIL: deskweb could not confine itself: %s", notice);
		return 1;
	}
	say("INFO: deskweb and its starter confined themselves in %ld ms (the kernel's Landlock is version %d)", t1 - t0, abi);
	test_common(p, landlock, seccomp, 1);
	if (landlock) {
		refused(get_file("/etc/shadow"), "reading /etc/shadow");
		refused(get_file("/etc/passwd"), "reading /etc/passwd");
		refused(get_file(p->jar), "reading a file beside the cookie jar");
		refused(get_file(p->doc), "reading a file in ~/Documents");
		refused(get_file(p->other), "reading a file in ~/Downloads that is not in Expedition's folder");
		refused(put_file(p->other, "x", O_TRUNC, 0), "writing over it");
		refused(unlink(p->other), "removing it");
	}
	if (seccomp) {
		int pair[2];
		refused(socket(AF_INET, SOCK_STREAM, 0), "socket(AF_INET)");
		refused(syscall(__NR_socket, AF_INET, SOCK_STREAM, 0), "the socket system call itself");
		refused(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), "socketpair");
		long pid = syscall(__NR_fork);
		if (!pid) _exit(0);
		refused(pid, "fork");
		snprintf(path, sizeof path, "%s/confine-test-program", p->down);
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0755);
		refused(fd, "making an executable file in ~/" WEB_SAVE_DIR);
		if (fd >= 0) close(fd), unlink(path);
	} else {
		/* Landlock alone: a socket can be made, and that is all */
		struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr = { htonl(INADDR_LOOPBACK) } };
		struct sockaddr_in any = { .sin_family = AF_INET, .sin_addr = { htonl(INADDR_LOOPBACK) } };
		int s = socket(AF_INET, SOCK_STREAM, 0);
		refused(connect(s, (struct sockaddr *)&to, sizeof to), "connecting a TCP socket");
		refused(bind(s, (struct sockaddr *)&any, sizeof any), "binding a TCP port");
		close(s);
	}
	test_exec();

	snprintf(saved, sizeof saved, "%s/confine-test.html", p->down);
	allowed(put_file(saved, "<p>saved</p>", O_CREAT | O_EXCL, 0644), "making and writing a file in ~/" WEB_SAVE_DIR);
	allowed(get_file(saved) == 12 ? 0 : -1, "reading it back");
	snprintf(path, sizeof path, "%s/confine-test.new", p->conf);
	snprintf(other, sizeof other, "%s/confine-test", p->conf);
	allowed(put_file(path, "x", O_CREAT | O_TRUNC, 0644) || rename(path, other) ? -1 : 0,
		"writing a file in ~/.config/expedition and renaming it (as the bookmarks are kept)");
	allowed(unlink(other), "removing it");

	/* The way a page is opened: a file outside the allowed folders. */
	if (landlock) {
		int r = web_fetch_start(&f, "file:///etc/passwd", NULL, NULL, 4096, WEB_NO_COOKIES, NULL);
		if (r < 0 && strstr(f.error, "only")) say("PASS: file:///etc/passwd is answered with: %s", f.error);
		else say("FAIL: file:///etc/passwd: %s", r < 0 ? f.error : "it was read"), test_bad++;
		web_fetch_stop(&f);
	}
	if (landlock) {
		snprintf(url, sizeof url, "file://%s", p->doc);
		int r = web_fetch_start(&f, url, NULL, NULL, 4096, WEB_NO_COOKIES, NULL);
		if (r < 0 && strstr(f.error, "only")) say("PASS: a file: address in ~/Documents is answered the same way");
		else say("FAIL: a file: address in ~/Documents: %s", r < 0 ? f.error : "it was read"), test_bad++;
		web_fetch_stop(&f);
	}
	snprintf(url, sizeof url, "file://%s", saved);
	allowed(web_fetch_start(&f, url, NULL, NULL, 4096, WEB_NO_COOKIES, NULL) || f.n != 12 ? -1 : 0, "opening a file: address in ~/" WEB_SAVE_DIR);
	web_fetch_stop(&f);
	allowed(unlink(saved), "removing the file");

	/* The helper must come as far as libcurl asking for a socket, and
	 * then refuse the address: this computer's own are not for pages. */
	test_helper(p, WEB_COOKIES, "this computer itself", "refused an address on this computer");
	/* The other two uses of the cookie jar (a picture of the page's own
	 * site, which is the helper's -s, and one of another site, which is
	 * no jar) start the helper as well, and nothing else does: the
	 * starter takes a number it knows and no text. */
	test_helper(p, WEB_COOKIES_HOST, "this computer itself", "with the jar for one host only, did the same");
	test_helper(p, WEB_NO_COOKIES, "this computer itself", "without the jar, did the same");
	if (p->helper) {
		int r = web_fetch_start(&f, "http://127.0.0.1:1/", NULL, NULL, 4096, 7, NULL);
		if (r < 0 && strstr(f.error, "could not be started")) say("PASS: the starter starts no helper for a use of the cookie jar it does not know");
		else say("FAIL: the starter took an unknown use of the cookie jar"), test_bad++;
		web_fetch_stop(&f);
	}
	if (seccomp) say("INFO: %d system calls were refused in all (the tests above ask for some)", confine_refused());
	return test_bad;
}

/* The same with EXPEDITION_LOCAL=1, the user's way to pages served on
 * this computer: nothing listens on port 1, and the helper must now make
 * its socket and find that out. It shows that the helper reaches the
 * network under both confinements. */
static int test_local(const struct test_paths *p)
{
	setenv("EXPEDITION_LOCAL", "1", 1);
	web_confine_start(p->helper, web_fetch_jar());
	web_confine(NULL, 0);
	if (state != WEB_CONFINED) {
		say("FAIL: deskweb could not confine itself: %s", notice);
		return 1;
	}
	test_helper(p, WEB_COOKIES, "did not answer", "tried the network and reported");
	return test_bad;
}

static int test_starter(const struct test_paths *p)
{
	int landlock = layers & CONFINE_LANDLOCK, seccomp = layers & CONFINE_SECCOMP;
	char path[600], other[600];
	if (!p->helper) {
		say("SKIP: no network helper, so no starter");
		return 0;
	}
	if (starter_confine(p->helper)) {
		say("FAIL: the starter could not confine itself: %s", confine_why);
		return 1;
	}
	test_common(p, landlock, seccomp, landlock);
	/* (the system calls themselves, as the helper's C library makes them:
	 * glibc's go through the multiplexer, which is refused here) */
	struct sockaddr_in any = { .sin_family = AF_INET, .sin_addr = { htonl(INADDR_LOOPBACK) } };
	int s = (int)syscall(__NR_socket, AF_INET, SOCK_STREAM, 0);
	allowed(s, "socket(AF_INET), which the helper needs");
	if (landlock) {
		refused(get_file(p->doc), "reading a file in ~/Documents");
		snprintf(path, sizeof path, "%s/confine-test.html", p->down);
		refused(put_file(path, "x", O_CREAT | O_EXCL, 0644), "making a file in ~/" WEB_SAVE_DIR);
		snprintf(path, sizeof path, "%s/confine-test", p->conf);
		refused(put_file(path, "x", O_CREAT | O_EXCL, 0644), "making a file beside the bookmarks");
		refused(syscall(__NR_bind, s, &any, sizeof any), "binding a TCP port");
		test_exec();	/* (the filter lets execve through: for the helper) */
	}
	if (seccomp) refused(syscall(__NR_listen, s, 1), "listen");
	close(s);
	snprintf(path, sizeof path, "%s.new", p->jar);
	snprintf(other, sizeof other, "%s.renamed", p->jar);
	allowed(put_file(path, "x", O_CREAT | O_TRUNC, 0600) || rename(path, other) ? -1 : 0,
		"writing a file beside the cookie jar and renaming it");
	allowed(unlink(other), "removing it");
	pid_t pid = fork();
	int status = 0;
	if (!pid) _exit(7);
	allowed(pid > 0 && waitpid(pid, &status, 0) == pid && WIFEXITED(status) && WEXITSTATUS(status) == 7 ? 0 : -1, "fork and wait");
	return test_bad;
}

static int test_child(int (*test)(const struct test_paths *), const struct test_paths *p, const char *name)
{
	int status = 0;
	say("-- %s", name);
	pid_t pid = fork();
	if (!pid) {
		int bad = test(p);
		_exit(bad > 90 ? 90 : bad);
	}
	if (pid < 0 || waitpid(pid, &status, 0) != pid) return 1;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 97) say("FAIL: the confined process ran /bin/sh");
	else if (!WIFEXITED(status)) say("FAIL: the confined process ended on signal %d", WTERMSIG(status));
	return !WIFEXITED(status) || WEXITSTATUS(status) != 0;
}

/*
 * deskweb --confine-test desk
 *
 * What the desktop still takes from a connection that restricted itself
 * (restrict.h), asked of the desktop that is running: a real connection as
 * Expedition makes it, and then the messages a page that took Expedition
 * over would try. A small window opens for a moment. The desktop closes a
 * restricted connection after DESK_RESTRICT_REFUSALS refused messages, so
 * the test asks a few on each of several connections, and then checks
 * that too.
 */

/* The desktop's next answer that is not an event: its type (the error in
 * *e if it is one), or 0 if none comes in three seconds. */
static int desk_answer(int fd, struct desk_error *e)
{
	static union {
		struct desk_hdr h;
		struct desk_error e;
		char raw[DESK_MAX_MSG];
	} m;
	long end = now_ms() + 3000;
	memset(e, 0, sizeof *e);
	for (;;) {
		struct pollfd pf = { fd, POLLIN, 0 };
		long left = end - now_ms();
		if (left <= 0 || poll(&pf, 1, (int)left) <= 0) return 0;
		/* (recv, not recvmsg: a window's descriptor is not taken) */
		ssize_t n = recv(fd, &m, sizeof m, 0);
		if (n < (ssize_t)sizeof m.h) return 0;
		if (m.h.type == DESK_EVENT || m.h.type == DESK_PREFS) continue;
		if (n >= (ssize_t)sizeof *e) *e = m.e;	/* (a DESK_WINDOW's header, for its id) */
		else e->h = m.h;
		return m.h.type;
	}
}

/* Send one message; the desktop must refuse it with EPERM (and with the
 * word in its answer, if one is given). */
static void desk_refuses(int fd, const void *msg, size_t n, const char *word, const char *what)
{
	struct desk_error e;
	int type = send(fd, msg, n, MSG_NOSIGNAL) == (ssize_t)n ? desk_answer(fd, &e) : -1;
	e.msg[sizeof e.msg - 1] = 0;
	if (type == DESK_ERROR && e.code == EPERM && (!word || strstr(e.msg, word))) say("PASS: %s is refused (%s)", what, e.msg);
	else say("FAIL: %s is NOT refused (%s)", what, type == DESK_ERROR ? e.msg : type > 0 ? "it was answered" : "no answer"), test_bad++;
}

static int ask_window(int fd, int w, int h, unsigned flags, struct desk_error *e)
{
	struct desk_new_window m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_NEW_WINDOW;
	m.h.len = sizeof m;
	m.x = m.y = -1;
	m.w = (uint16_t)w;
	m.h_ = (uint16_t)h;
	m.flags = flags;
	snprintf(m.title, sizeof m.title, "Confinement test");
	return send(fd, &m, sizeof m, MSG_NOSIGNAL) == sizeof m ? desk_answer(fd, e) : -1;
}

static void window_refused(int type, const struct desk_error *e, const char *what)
{
	if (type == DESK_ERROR && e->code == EPERM) say("PASS: %s is refused (%.50s)", what, e->msg);
	else say("FAIL: %s is NOT refused", what), test_bad++;
}

/* A new connection that restricted itself, in place of the one in *c. */
static int desk_again(DeskConn *c)
{
	close(c->fd);
	if (desk_connect(c, "confine-test") < 0 || desk_restrict(c) < 0) {
		say("FAIL: no further restricted connection to the desktop");
		test_bad++;
		return -1;
	}
	return 0;
}

/* Has the desktop closed the connection? (What it sent before is read
 * and dropped.) */
static int desk_closed(int fd)
{
	static char raw[DESK_MAX_MSG];
	long end = now_ms() + 3000;
	for (;;) {
		struct pollfd pf = { fd, POLLIN, 0 };
		long left = end - now_ms();
		if (left <= 0 || poll(&pf, 1, (int)left) <= 0) return 0;
		ssize_t n = recv(fd, raw, sizeof raw, 0);
		if (n == 0 || (n < 0 && errno != EINTR && errno != EAGAIN)) return 1;
	}
}

static int test_desk(void)
{
	DeskConn c, plain;
	struct desk_error e;
	static struct desk_open open_it;
	static struct desk_box_settings box;
	say("What the desktop takes from a connection that restricted itself");
	if (desk_connect(&c, "confine-test") < 0 || desk_connect(&plain, "confine-test-2") < 0) {
		say("FAIL: the desktop is not running, or this user may not reach it");
		return 1;
	}
	/* (for comparison: a client that has not restricted itself) */
	struct desk_hdr get = { DESK_CLIP_GET, sizeof get, 0 };
	int type = send(plain.fd, &get, sizeof get, MSG_NOSIGNAL) == sizeof get ? desk_answer(plain.fd, &e) : -1;
	if (type == DESK_CLIP) say("PASS: a client that has not restricted itself is shown the clipboard at any time");
	else say("FAIL: a client that has not restricted itself was not shown the clipboard"), test_bad++;
	close(plain.fd);

	allowed(desk_restrict(&c), "restricting the connection");
	desk_refuses(c.fd, &get, sizeof get, "front", "reading the clipboard with no window in front");
	struct desk_clip *text = clip_text_packet("put here by a page\r", 19);
	if (text) desk_refuses(c.fd, text, text->h.len, "clipboard", "setting the clipboard from the background");
	free(text);
	/* windows it may not have */
	static const struct { unsigned flags; int w, h; const char *what; } windows[] = {
		{ DESK_WF_APP | DESK_WF_POLL | DESK_WF_RAW, 64, 64, "a frameless window with raw input, as an app Mac has" },
		{ DESK_WF_POLL | DESK_WF_RAW, 64, 64, "a Mac's window" },
		{ DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE, 64, 64, "the console Mac's window" },
		{ DESK_WF_FINDER | DESK_WF_DESKTOP | DESK_WF_NOCLOSE, 0, 0, "the desktop's own window" },
		{ DESK_WF_ZOOM | DESK_WF_FINDER, 200, 100, "a Finder window" },
	};
	for (int i = 0; i < COUNT(windows); i++) {
		type = ask_window(c.fd, windows[i].w ? windows[i].w : c.screen_w, windows[i].h ? windows[i].h : c.screen_h - c.menubar_h,
				  windows[i].flags, &e);
		window_refused(type, &e, windows[i].what);
	}
	/* messages it may not send: each as a bare header, which is enough to
	 * be refused or not */
	static const struct { unsigned type; const char *what; } messages[] = {
		{ DESK_SELECT, "coming to the front (DESK_SELECT)" }, { DESK_SHAPE, "DESK_SHAPE" }, { DESK_PREVIEW, "DESK_PREVIEW" },
		{ DESK_PALETTE, "DESK_PALETTE" }, { DESK_CLIP_WANT, "DESK_CLIP_WANT" }, { DESK_BOX_ROUTE, "DESK_BOX_ROUTE" },
		{ DESK_PANEL_OPEN, "DESK_PANEL_OPEN" }, { DESK_PANEL_ITEM, "DESK_PANEL_ITEM" }, { DESK_DOCK_ITEM, "DESK_DOCK_ITEM" },
		{ DESK_DOCK_PIN, "DESK_DOCK_PIN" }, { DESK_RECENT_ITEM, "DESK_RECENT_ITEM" }, { DESK_FILE_ASK, "DESK_FILE_ASK" },
		{ DESK_FILE_CANCEL, "DESK_FILE_CANCEL" }, { DESK_FILE_LAYOUT, "DESK_FILE_LAYOUT" }, { DESK_SYNC_WANT, "DESK_SYNC_WANT" },
		{ DESK_DIRECT_STATE, "DESK_DIRECT_STATE" }, { DESK_PCM, "DESK_PCM" }, { DESK_BUSY, "DESK_BUSY" },
		{ DESK_CONTEXT, "DESK_CONTEXT" }, { DESK_DRAG_IMAGE, "DESK_DRAG_IMAGE" }, { DESK_HELLO, "a second DESK_HELLO" },
		{ 63, "a message type that does not exist yet" },
	};
	for (int i = 0; i < COUNT(messages); i++) {
		struct desk_hdr h = { (uint16_t)messages[i].type, sizeof h, 0 };
		if (i % (DESK_RESTRICT_REFUSALS - 3) == 0 && desk_again(&c)) return 1;
		desk_refuses(c.fd, &h, sizeof h, "restricted", messages[i].what);
	}
	if (desk_again(&c)) return 1;
	open_it.h.type = DESK_OPEN;
	open_it.h.len = sizeof open_it;
	snprintf(open_it.app, sizeof open_it.app, "SimpleText");
	snprintf(open_it.path, sizeof open_it.path, "%.400s/Mac/Read Me", getenv("HOME") ? getenv("HOME") : "");
	desk_refuses(c.fd, &open_it, sizeof open_it, "restricted", "opening a document in an app Mac (DESK_OPEN)");
	box.h.type = DESK_BOX_SETTINGS;
	box.h.len = sizeof box;
	desk_refuses(c.fd, &box, sizeof box, "restricted", "opening the MacBox settings (DESK_BOX_SETTINGS)");

	/* the one window it may have, as Expedition's is */
	type = ask_window(c.fd, 200, 100, DESK_WF_ZOOM | DESK_WF_GROW, &e);
	uint32_t win = e.h.win;
	allowed(type == DESK_WINDOW ? 0 : (errno = EPERM, -1), "opening one framed window");
	type = ask_window(c.fd, 200, 100, DESK_WF_ZOOM | DESK_WF_GROW, &e);
	window_refused(type, &e, "a second window");
	/* in front now, by its own doing: the user has pressed nothing in it */
	desk_refuses(c.fd, &get, sizeof get, "front", "reading the clipboard from a window the user has not used");
	text = clip_text_packet("x", 1);
	if (text) desk_refuses(c.fd, text, text->h.len, "clipboard", "setting the clipboard from it");
	free(text);
	struct desk_hdr destroy = { DESK_DESTROY, sizeof destroy, win };
	allowed(send(c.fd, &destroy, sizeof destroy, MSG_NOSIGNAL) == sizeof destroy ? 0 : -1, "closing the window");
	type = ask_window(c.fd, 200, 100, DESK_WF_ZOOM | DESK_WF_GROW, &e);
	window_refused(type, &e, "another window after that");

	/* Asking again and again ends the connection: each refusal is a line
	 * in the desktop's log, and there must be an end to them. */
	if (desk_again(&c)) return 1;
	int answered = 0;
	for (int i = 0; i < DESK_RESTRICT_REFUSALS; i++) {
		struct desk_hdr h = { DESK_SELECT, sizeof h, 0 };
		if (send(c.fd, &h, sizeof h, MSG_NOSIGNAL) != sizeof h) break;
		if (desk_answer(c.fd, &e) == DESK_ERROR && e.code == EPERM) answered++;
	}
	if (answered == DESK_RESTRICT_REFUSALS && desk_closed(c.fd))
		say("PASS: after %d refused messages the desktop closes the connection", DESK_RESTRICT_REFUSALS);
	else say("FAIL: after %d refused messages (%d answered) the desktop has NOT closed the connection",
		 DESK_RESTRICT_REFUSALS, answered), test_bad++;
	/* ... but not for the clipboard, which is refused by timing: a client
	 * that does nothing wrong can meet that. */
	if (desk_again(&c)) return 1;
	answered = 0;
	for (int i = 0; i < 2 * DESK_RESTRICT_REFUSALS; i++)
		if (send(c.fd, &get, sizeof get, MSG_NOSIGNAL) == sizeof get && desk_answer(c.fd, &e) == DESK_ERROR && e.code == EPERM)
			answered++;
	type = ask_window(c.fd, 200, 100, DESK_WF_ZOOM | DESK_WF_GROW, &e);
	if (answered == 2 * DESK_RESTRICT_REFUSALS && type == DESK_WINDOW)
		say("PASS: %d refused looks at the clipboard do not close it: it still gets its window", answered);
	else say("FAIL: after %d refused looks at the clipboard the connection does not work", answered), test_bad++;
	close(c.fd);
	say(test_bad ? "RESULT: FAILED" : "RESULT: all passed");
	return test_bad != 0;
}

int web_confine_test(int argc, char **argv)
{
	static struct test_paths p;
	const char *home = getenv("HOME");
	char dir[480];
	if (argc > 2 && !strcmp(argv[2], "landlock")) layers = CONFINE_LANDLOCK;
	else if (argc > 2 && !strcmp(argv[2], "seccomp")) layers = CONFINE_SECCOMP;
	else if (argc > 2 && !strcmp(argv[2], "desk")) return test_desk();
	else if (argc > 2) {
		say("usage: deskweb --confine-test [landlock|seccomp|desk]");
		return 2;
	}
	if (asked_off() || !home || home[0] != '/' || strlen(home) > 400) {
		say("FAIL: %s", home ? "EXPEDITION_NOSANDBOX is set: there is nothing to test" : "there is no home folder");
		return 1;
	}
	say("Expedition's confinement, %s", layers == CONFINE_ALL ? "both layers" : layers == CONFINE_LANDLOCK ? "Landlock alone" : "seccomp alone");
	web_fetch_init();
	p.helper = web_fetch_helper();
	snprintf(p.rc, sizeof p.rc, "%s/.confine-test-rc", home);
	snprintf(p.rc_new, sizeof p.rc_new, "%s/.confine-test-new", home);
	snprintf(p.profile, sizeof p.profile, "%s/.profile", home);
	snprintf(p.ssh, sizeof p.ssh, "%s/.ssh/confine-test", home);
	snprintf(p.doc, sizeof p.doc, "%s/Documents/confine-test.txt", home);
	snprintf(p.down, sizeof p.down, "%s/" WEB_SAVE_DIR, home);
	snprintf(p.other, sizeof p.other, "%s/Downloads/confine-test.zip", home);
	snprintf(p.conf, sizeof p.conf, "%s/.config/expedition", home);
	snprintf(p.jar, sizeof p.jar, "%s/" WEB_COOKIE_DIR "/confine-test", home);
	p.has_profile = !access(p.profile, F_OK);
	p.parent = getpid();
	/* What the tests reach for: made here, outside, and removed after. */
	snprintf(dir, sizeof dir, "%s/.ssh", home);
	int made_ssh = !mkdir(dir, 0700);
	snprintf(dir, sizeof dir, "%s/Documents", home);
	int made_docs = !mkdir(dir, 0755);
	snprintf(dir, sizeof dir, "%s/Downloads", home);
	mkdir(dir, 0755);
	mkdir(p.down, 0755);
	snprintf(dir, sizeof dir, "%s/.config", home);
	mkdir(dir, 0700);
	mkdir(p.conf, 0700);
	if (put_file(p.rc, "rc", O_CREAT | O_TRUNC, 0600) || put_file(p.ssh, "key", O_CREAT | O_TRUNC, 0600) ||
	    put_file(p.doc, "ok", O_CREAT | O_TRUNC, 0644) || put_file(p.jar, "jar", O_CREAT | O_TRUNC, 0600) ||
	    put_file(p.other, "zip", O_CREAT | O_TRUNC, 0644)) {
		say("FAIL: the test's own files could not be made in %s (%s)", home, strerror(errno));
		return 1;
	}
	int bad = test_child(test_deskweb, &p, "deskweb, with its starter and the helper");
	bad += test_child(test_starter, &p, "the starter alone");
	if (layers == CONFINE_ALL) bad += test_child(test_local, &p, "deskweb, its starter and the helper with EXPEDITION_LOCAL=1");
	unlink(p.other);
	unlink(p.rc);
	unlink(p.rc_new);
	unlink(p.ssh);
	unlink(p.doc);
	unlink(p.jar);
	char left[600];
	snprintf(left, sizeof left, "%s/confine-test", p.conf);
	unlink(left);
	if (made_ssh) snprintf(dir, sizeof dir, "%s/.ssh", home), rmdir(dir);
	if (made_docs) snprintf(dir, sizeof dir, "%s/Documents", home), rmdir(dir);
	say(bad ? "RESULT: FAILED" : "RESULT: all passed");
	return bad != 0;
}

#else /* no confinement in this build */

int web_confine_start(const char *helper, const char *jar)
{
	(void)helper;
	(void)jar;
	if (asked_off()) return state = WEB_UNCONFINED;
#ifdef __linux__
	/* Linux on another processor: the filters are not written for it. */
	confine_check(CONFINE_ALL);
	snprintf(notice, sizeof notice, "Pages from the network are switched off: Expedition cannot confine itself here (%s). "
		 "Files on this computer can still be opened. Starting it with EXPEDITION_NOSANDBOX=1 runs it unconfined.",
		 confine_why);
	return state = WEB_CONFINE_FAILED;
#else
	snprintf(notice, sizeof notice, "Expedition is not confined on this system.");
	return state = WEB_UNCONFINED;
#endif
}

int web_confine(const char *file, long memory)
{
	(void)file;
	(void)memory;
	return state;
}

int web_launch(int slot, const char *url, const char *accept, int cookies, int post, int auth, int in, int out)
{
	(void)slot; (void)url; (void)accept; (void)cookies; (void)post; (void)auth; (void)in; (void)out;
	return -1;
}

int web_launch_reap(int slot, int kill_it)
{
	(void)slot; (void)kill_it;
	return -1;
}

int web_launch_keep(void)
{
	return -1;
}

int web_confine_test(int argc, char **argv)
{
	(void)argc; (void)argv;
	printf("FAIL: this build of Expedition has no confinement to test\n");
	return 1;
}

#endif
