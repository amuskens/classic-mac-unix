/*
 * macpapd - AppleTalk printers for the Macs on this machine
 * (docs/appletalk.md).
 *
 * Every macbox makes a private tap "atmacN" for its AppleTalk frames (the
 * rest of its Ethernet stays on slirp). macpapd is the one other node on
 * each of those links: it answers AARP, publishes the "appletalk" names of
 * /etc/macprint/printers.conf over NBP as type LaserWriter, and runs a PAP
 * server for them. LaserWriter 8 on the Mac sees "Linux Printer" in the
 * Chooser, asks its PostScript queries (answered here) and sends the job,
 * which goes to macprintd as kind 2 (PostScript) for the mapped printer,
 * connected with the uid of the user whose Mac sent it.
 *
 *   macpapd [-f printers.conf] [-s socket] [-p prefix] [-v [-v [-v]]]
 *
 * -v logs connections and jobs, -v -v every ATP packet, -v -v -v its data.
 *
 * Root starts it (S46appletalk). It runs as nobody in two processes. The
 * one that parses the Macs' frames keeps only CAP_NET_RAW (a packet socket
 * per link). A small broker keeps CAP_SETUID/CAP_SETGID and nothing else:
 * given a tap's name it reads the tap's owner from sysfs, refuses root,
 * connects to macprintd as that user and passes the socket back. A bug in
 * the frame parser therefore cannot become an arbitrary uid, only reach
 * macprintd as a user whose Mac is running.
 *
 * (C) 2026 apple-linux project, GPL v2.
 */
#define _GNU_SOURCE
#include "at.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <arpa/inet.h>
#include <net/if.h>
#include <netpacket/packet.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/inotify.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

/* (musl has no <linux/...> headers: the few kernel constants we need) */
#ifndef ETH_P_802_2
#define ETH_P_802_2 0x0004
#endif
#define NETLINK_ROUTE_ 0
#define RTMGRP_LINK_ 1
struct sockaddr_nl_ {
	unsigned short nl_family, nl_pad;
	unsigned int nl_pid, nl_groups;
};
#define CAP_SETGID_ 6
#define CAP_SETUID_ 7
#define CAP_NET_RAW_ 13
struct cap_header_ { uint32_t version; int pid; };
struct cap_data_ { uint32_t effective, permitted, inheritable; };

static const char *conf_path = "/etc/macprint/printers.conf";
static const char *sock_path = "/run/macprint/socket";
static const char *prefix = "atmac";
static int verbose;
static volatile sig_atomic_t reload, quit;

static void logf_(const char *fmt, ...)
{
	char t[32];
	time_t now = time(NULL);
	strftime(t, sizeof t, "%H:%M:%S", localtime(&now));
	printf("macpapd %s: ", t);
	va_list ap;
	va_start(ap, fmt);
	vprintf(fmt, ap);
	va_end(ap);
	printf("\n");
	fflush(stdout);
}

static uint32_t now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000u + ts.tv_nsec / 1000000);
}

/* ---------------------------------------------------------------- config */

/* what printers.conf was when we read it */
static struct { long sec, nsec, size, ino; } conf_sig = { -1, 0, 0, 0 };

static void conf_signature(int ok, const struct stat *st, long out[4])
{
	out[0] = ok ? (long)st->st_mtim.tv_sec : 0;
	out[1] = ok ? st->st_mtim.tv_nsec : 0;
	out[2] = ok ? (long)st->st_size : -1;
	out[3] = ok ? (long)st->st_ino : 0;
}

/* Next word or "quoted string" of S into OUT; returns where it stopped */
static char *word(char *s, char *out, size_t size)
{
	while (*s == ' ' || *s == '\t') s++;
	size_t n = 0;
	if (*s == '"') {
		s++;
		while (*s && *s != '"') {
			if (n + 1 < size) out[n++] = *s;
			s++;
		}
		if (*s == '"') s++;
	} else
		while (*s && *s != ' ' && *s != '\t' && *s != '\n' && *s != '#') {
			if (n + 1 < size) out[n++] = *s;
			s++;
		}
	out[n] = 0;
	return s;
}

/* "appletalk NAME PRINTER" lines (docs/printing-spec.md 3.2). No such
 * line: "Linux Printer" for the default network printer. */
static void load_config(void)
{
	struct at_printer p[AT_MAX_PRINTERS];
	int n = 0;
	memset(p, 0, sizeof p);
	struct stat st;
	FILE *f = fopen(conf_path, "r");
	long sig[4];
	conf_signature(f && fstat(fileno(f), &st) == 0, &st, sig);
	conf_sig.sec = sig[0]; conf_sig.nsec = sig[1]; conf_sig.size = sig[2]; conf_sig.ino = sig[3];
	char line[512];
	while (f && fgets(line, sizeof line, f)) {
		char key[32], name[64], target[64];
		char *s = word(line, key, sizeof key);
		if (strcmp(key, "appletalk") != 0) continue;
		s = word(s, name, sizeof name);
		word(s, target, sizeof target);
		if (!name[0]) continue;
		if (strlen(name) > 32) {
			logf_("%s: \"%s\" is longer than 32 bytes (NBP): skipped", conf_path, name);
			continue;
		}
		if (strlen(target) > 31) {
			logf_("%s: printer \"%s\" is longer than 31 bytes: skipped", conf_path, target);
			continue;
		}
		if (n == AT_MAX_PRINTERS) {
			logf_("%s: more than %d appletalk printers: the rest are not published", conf_path,
			      AT_MAX_PRINTERS);
			break;
		}
		strcpy(p[n].name, name);
		strcpy(p[n].target, target);
		n++;
	}
	if (f) fclose(f);
	if (!n) {
		strcpy(p[0].name, "Linux Printer");
		n = 1;
	}
	at_set_printers(p, n);
	for (int i = 0; i < n; i++)
		logf_("publishing \"%s:LaserWriter@*\" -> %s", p[i].name,
		      p[i].target[0] ? p[i].target : "the default network printer");
}

static void check_config(void)
{
	struct stat st;
	long sig[4];
	conf_signature(stat(conf_path, &st) == 0, &st, sig);
	if (sig[0] != conf_sig.sec || sig[1] != conf_sig.nsec || sig[2] != conf_sig.size || sig[3] != conf_sig.ino)
		load_config();
}

/* ---------------------------------------------------------------- macprintd */

/* Socket protocol of docs/printing-spec.md 3.1: a packet is a 4-byte type,
 * a 4-byte body length (native order) and the body */
struct mp_job_body {
	uint32_t kind, pages_hint;
	int32_t page_w, page_h;
	char name[64], app[32], printer[32];
};

struct job {
	int fd;
	size_t len;
	uint8_t buf[32768];
};

static int mp_send(int fd, const char *type, const void *body, uint32_t n)
{
	uint8_t pkt[8 + 61440];
	if (n > sizeof pkt - 8) return -1;
	memcpy(pkt, type, 4);
	memcpy(pkt + 4, &n, 4);
	memcpy(pkt + 8, body, n);
	ssize_t w = send(fd, pkt, 8 + n, MSG_NOSIGNAL);
	return w == (ssize_t)(8 + n) ? 0 : -1;
}

struct link {
	struct link *next;
	char name[IFNAMSIZ];
	int ifindex, fd;
	uid_t uid;
	gid_t gid;
	struct at_link *at;
	int seen;
};
static struct link *links;
static uid_t my_uid;
static gid_t my_gid;

/* Connected with the Mac user's uid, so macprintd (SO_PEERCRED) files the
 * job as theirs */
static int mp_connect(uid_t uid, gid_t gid)
{
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	struct sockaddr_un a;
	memset(&a, 0, sizeof a);
	a.sun_family = AF_UNIX;
	snprintf(a.sun_path, sizeof a.sun_path, "%s", sock_path);
	int switched = uid != (uid_t)-1 && uid != my_uid;
	if (switched && (setegid(gid) < 0 || seteuid(uid) < 0)) {
		logf_("cannot become uid %d for the job: %s", (int)uid, strerror(errno));
		if (setegid(my_gid) < 0) {}
		close(fd);
		return -1;
	}
	int r = connect(fd, (struct sockaddr *)&a, sizeof a);
	int e = errno;
	if (switched && (seteuid(my_uid) < 0 || setegid(my_gid) < 0)) {
		logf_("cannot switch back to uid %d: %s", (int)my_uid, strerror(errno));
		exit(1);
	}
	if (r < 0) {
		logf_("%s: %s", sock_path, strerror(e));
		close(fd);
		return -1;
	}
	struct timeval tv = { 30, 0 };
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	return fd;
}

static long read_num(const char *ifname, const char *attr);

/* The broker (see the top of the file): -1 when not running as root, and
 * then jobs connect directly as our own uid. */
static int broker_fd = -1;

static int send_fd(int s, int fd, int err)
{
	char c = (char)err;
	struct iovec iov = { &c, 1 };
	union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
	struct msghdr m;
	memset(&m, 0, sizeof m);
	m.msg_iov = &iov;
	m.msg_iovlen = 1;
	if (fd >= 0) {
		memset(&u, 0, sizeof u);
		m.msg_control = u.buf;
		m.msg_controllen = sizeof u.buf;
		struct cmsghdr *h = CMSG_FIRSTHDR(&m);
		h->cmsg_level = SOL_SOCKET;
		h->cmsg_type = SCM_RIGHTS;
		h->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(h), &fd, sizeof fd);
	}
	return sendmsg(s, &m, MSG_NOSIGNAL) == 1 ? 0 : -1;
}

/* The broker's loop: one tap name in, one macprintd socket (or an errno) out. */
static void broker(int s)
{
	char name[IFNAMSIZ + 1];
	ssize_t n;
	while ((n = recv(s, name, IFNAMSIZ, 0)) > 0) {
		name[n] = 0;
		int fd = -1, err = 0;
		long uid = -1, gid = -1;
		if (strlen(name) != (size_t)n || strncmp(name, prefix, strlen(prefix)) || strchr(name, '/') || name[0] == '.')
			err = EINVAL;
		else {
			uid = read_num(name, "owner");
			gid = read_num(name, "group");
			if (uid <= 0 || gid < 0) err = EPERM;	/* no owner, or root */
		}
		if (!err) {
			fd = mp_connect((uid_t)uid, (gid_t)gid);
			if (fd < 0) err = errno ? errno : EIO;
		}
		if (send_fd(s, fd, err) < 0) break;
		if (fd >= 0) close(fd);
	}
	_exit(0);
}

/* Ask the broker for a macprintd connection as the owner of tap name. */
static int broker_connect(const char *name)
{
	if (send(broker_fd, name, strlen(name), MSG_NOSIGNAL) < 0) return -1;
	char c = 0;
	struct iovec iov = { &c, 1 };
	union { struct cmsghdr h; char buf[CMSG_SPACE(sizeof(int))]; } u;
	struct msghdr m;
	memset(&m, 0, sizeof m);
	m.msg_iov = &iov;
	m.msg_iovlen = 1;
	m.msg_control = u.buf;
	m.msg_controllen = sizeof u.buf;
	if (recvmsg(broker_fd, &m, MSG_CMSG_CLOEXEC) != 1) return -1;
	struct cmsghdr *h = CMSG_FIRSTHDR(&m);
	if (c || !h || h->cmsg_type != SCM_RIGHTS) {
		logf_("%s: no job: %s", name, strerror(c ? c : EIO));
		return -1;
	}
	int fd;
	memcpy(&fd, CMSG_DATA(h), sizeof fd);
	struct timeval tv = { 30, 0 };
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	return fd;
}

static void *job_open(void *ctx, const struct at_jobinfo *info)
{
	struct link *lk = ctx;
	/* (read now: macbox sets the owner just after it made the tap, and
	 * the netlink event can reach us in between) */
	long uid = read_num(lk->name, "owner"), gid = read_num(lk->name, "group");
	lk->uid = uid >= 0 ? (uid_t)uid : (uid_t)-1;
	lk->gid = gid >= 0 ? (gid_t)gid : my_gid;
	if (lk->uid == (uid_t)-1) {
		logf_("%s: the tap has no owner: no job from it", lk->name);
		return NULL;
	}
	struct job *j = calloc(1, sizeof *j);
	if (!j) return NULL;
	j->fd = broker_fd >= 0 ? broker_connect(lk->name) : mp_connect(lk->uid, lk->gid);
	if (j->fd < 0) {
		free(j);
		return NULL;
	}
	struct mp_job_body b;
	memset(&b, 0, sizeof b);
	b.kind = 2;	/* PostScript */
	b.page_w = info->page_w;
	b.page_h = info->page_h;
	snprintf(b.name, sizeof b.name, "%s", info->title[0] ? info->title : "Untitled");
	snprintf(b.app, sizeof b.app, "%s", info->app);
	snprintf(b.printer, sizeof b.printer, "%s", info->target);
	if (mp_send(j->fd, "JOB ", &b, sizeof b) < 0) {
		logf_("macprintd: JOB: %s", strerror(errno));
		close(j->fd);
		free(j);
		return NULL;
	}
	logf_("%s (uid %d): job \"%s\" from %s for \"%s\" -> %s", lk->name, (int)lk->uid, b.name,
	      b.app[0] ? b.app : "?", info->printer_name, b.printer[0] ? b.printer : "(default)");
	return j;
}

static int job_flush(struct job *j)
{
	if (!j->len) return 0;
	int r = mp_send(j->fd, "DATA", j->buf, (uint32_t)j->len);
	if (r < 0) logf_("macprintd: DATA: %s", strerror(errno));
	j->len = 0;
	return r;
}

static int job_data(void *job, const uint8_t *p, size_t n)
{
	struct job *j = job;
	while (n) {
		size_t k = sizeof j->buf - j->len;
		if (k > n) k = n;
		memcpy(j->buf + j->len, p, k);
		j->len += k;
		p += k;
		n -= k;
		if (j->len == sizeof j->buf && job_flush(j) < 0) return -1;
	}
	return 0;
}

static int job_end(void *job, char *msg, size_t size)
{
	struct job *j = job;
	int r = -1;
	snprintf(msg, size, "the print service did not answer");
	if (job_flush(j) == 0 && mp_send(j->fd, "END ", NULL, 0) == 0) {
		uint8_t pkt[8 + 512];
		ssize_t n = recv(j->fd, pkt, sizeof pkt, 0);
		if (n >= 8 && memcmp(pkt, "OK  ", 4) == 0) {
			uint32_t id = 0;
			if (n >= 12) memcpy(&id, pkt + 8, 4);
			snprintf(msg, size, "as job %u", id);
			r = 0;
		} else if (n >= 8 && memcmp(pkt, "ERR ", 4) == 0) {
			size_t k = (size_t)n - 8;
			if (k >= size) k = size - 1;
			memcpy(msg, pkt + 8, k);
			msg[k] = 0;
			while (k && (msg[k - 1] == 0 || msg[k - 1] == '\n')) msg[--k] = 0;
		}
	}
	close(j->fd);
	free(j);
	return r;
}

static void job_abort(void *job)
{
	struct job *j = job;
	mp_send(j->fd, "ABRT", NULL, 0);
	close(j->fd);
	free(j);
}

/* ---------------------------------------------------------------- links */

/* -v -v: every ATP packet, with its PAP bytes and the start of its data as
 * text; -v -v -v: all of the data */
static void trace_atp(const char *ifname, const char *dir, const uint8_t *f, int len)
{
	const uint8_t *p;
	int n;
	if (verbose < 2 || at_frame_kind(f, len, &p, &n) != AT_FRAME_DDP || n < 21 || p[12] != 3) return;
	int dlen = (p[0] & 3) << 8 | p[1];
	if (dlen > n) dlen = n;
	char text[2400];
	size_t k = 0, max = verbose > 2 ? sizeof text : 200;
	for (int i = 21; i < dlen && k + 5 < max; i++) {
		uint8_t ch = p[i];
		if (ch == '\r' || ch == '\n') { text[k++] = '\\'; text[k++] = ch == '\r' ? 'r' : 'n'; }
		else if (ch >= 32 && ch < 127) text[k++] = (char)ch;
		else k += (size_t)snprintf(text + k, sizeof text - k, "\\%03o", ch);
	}
	text[k] = 0;
	static const char *fn[] = { "?", "TReq", "TResp", "TRel" };
	logf_("%s: %s %u.%u:%u>%u.%u:%u %s tid %u seq %u pap %u %u %u %u, %d bytes: %s%s", ifname, dir,
	      p[6] << 8 | p[7], p[9], p[11], p[4] << 8 | p[5], p[8], p[10], fn[p[13] >> 6], p[15] << 8 | p[16], p[14],
	      p[17], p[18], p[19], p[20], dlen - 21, text, k + 5 >= max ? "..." : "");
}

static void link_send(void *ctx, const uint8_t *f, int len)
{
	struct link *lk = ctx;
	struct sockaddr_ll a;
	memset(&a, 0, sizeof a);
	a.sll_family = AF_PACKET;
	a.sll_ifindex = lk->ifindex;
	a.sll_halen = 6;
	memcpy(a.sll_addr, f, 6);
	trace_atp(lk->name, "out", f, len);
	if (sendto(lk->fd, f, len, MSG_DONTWAIT, (struct sockaddr *)&a, sizeof a) < 0 && verbose)
		logf_("%s: send: %s", lk->name, strerror(errno));
}

static long read_num(const char *ifname, const char *attr)
{
	char path[96], buf[32];
	snprintf(path, sizeof path, "/sys/class/net/%s/%s", ifname, attr);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0) return -1;
	buf[n] = 0;
	return strtol(buf, NULL, 10);
}

static void link_add(const char *name)
{
	int ifindex = (int)if_nametoindex(name);
	if (!ifindex) return;
	int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, htons(ETH_P_802_2));
	if (fd < 0) {
		logf_("%s: packet socket: %s", name, strerror(errno));
		return;
	}
	struct sockaddr_ll a;
	memset(&a, 0, sizeof a);
	a.sll_family = AF_PACKET;
	a.sll_protocol = htons(ETH_P_802_2);
	a.sll_ifindex = ifindex;
	if (bind(fd, (struct sockaddr *)&a, sizeof a) < 0) {
		logf_("%s: bind: %s", name, strerror(errno));
		close(fd);
		return;
	}
	struct link *lk = calloc(1, sizeof *lk);
	if (!lk) {
		close(fd);
		return;
	}
	snprintf(lk->name, sizeof lk->name, "%.15s", name);
	lk->ifindex = ifindex;
	lk->fd = fd;
	lk->at = at_link_new(lk);
	lk->seen = 1;
	lk->next = links;
	links = lk;
	logf_("%s: AppleTalk link up", name);
}

static void link_drop(struct link **pp)
{
	struct link *lk = *pp;
	*pp = lk->next;
	logf_("%s: link gone", lk->name);
	at_link_free(lk->at);
	close(lk->fd);
	free(lk);
}

/* The atmac* interfaces now: new ones get a link, gone ones lose theirs */
static void scan_links(void)
{
	for (struct link *lk = links; lk; lk = lk->next) lk->seen = 0;
	DIR *d = opendir("/sys/class/net");
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (strncmp(e->d_name, prefix, strlen(prefix)) != 0) continue;
		int ifindex = (int)if_nametoindex(e->d_name);
		struct link *lk;
		for (lk = links; lk; lk = lk->next)
			if (strcmp(lk->name, e->d_name) == 0 && lk->ifindex == ifindex) break;
		if (lk)
			lk->seen = 1;
		else
			link_add(e->d_name);
	}
	if (d) closedir(d);
	for (struct link **pp = &links; *pp;)
		if (!(*pp)->seen)
			link_drop(pp);
		else
			pp = &(*pp)->next;
}

/* ---------------------------------------------------------------- privileges */

static int drop_privileges(void)
{
	if (getuid() != 0) {
		my_uid = getuid();
		my_gid = getgid();
		logf_("not root: jobs are sent as uid %d", (int)my_uid);
		return 0;
	}
	uid_t nob = 65534;
	gid_t nog = 65534;
	/* nobody, keeping the permitted capabilities across the uid change
	 * (the effective set is cleared by it and raised again below) */
	if (setgroups(0, NULL) < 0 || setresgid(nog, nog, nog) < 0 || prctl(PR_SET_KEEPCAPS, 1, 0, 0, 0) < 0 ||
	    setresuid(nob, nob, nob) < 0) {
		logf_("cannot become nobody: %s", strerror(errno));
		return -1;
	}
	my_uid = nob;
	my_gid = nog;
	prctl(PR_SET_KEEPCAPS, 0, 0, 0, 0);
	prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0);
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, sv) < 0) {
		logf_("socketpair: %s", strerror(errno));
		return -1;
	}
	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0) {
		logf_("fork: %s", strerror(errno));
		return -1;
	}
	struct cap_header_ h = { 0x20080522, 0 };
	struct cap_data_ c[2];
	memset(c, 0, sizeof c);
	if (pid == 0) {
		/* the broker: setuid and setgid only, and only its socket */
		close(sv[0]);
		prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
		for (int fd = 3; fd < 1024; fd++) if (fd != sv[1]) close(fd);
		c[0].effective = c[0].permitted = (1u << CAP_SETUID_) | (1u << CAP_SETGID_);
		if (syscall(SYS_capset, &h, c) < 0) _exit(1);
		signal(SIGHUP, SIG_IGN);
		broker(sv[1]);
	}
	close(sv[1]);
	broker_fd = sv[0];
	c[0].effective = c[0].permitted = 1u << CAP_NET_RAW_;
	if (syscall(SYS_capset, &h, c) < 0) {
		logf_("capset: %s", strerror(errno));
		return -1;
	}
	return 0;
}

/* ---------------------------------------------------------------- main */

static void on_hup(int s) { (void)s; reload = 1; }
static void on_term(int s) { (void)s; quit = 1; }

static const struct at_ops ops = { link_send, job_open, job_data, job_end, job_abort, logf_ };

int main(int argc, char **argv)
{
	int c;
	while ((c = getopt(argc, argv, "f:s:p:v")) != -1) switch (c) {
	case 'f': conf_path = optarg; break;
	case 's': sock_path = optarg; break;
	case 'p': prefix = optarg; break;
	case 'v': verbose++; break;
	default:
		fprintf(stderr, "usage: macpapd [-f printers.conf] [-s socket] [-p ifprefix] [-v [-v [-v]]]\n");
		return 2;
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_hup;
	sigaction(SIGHUP, &sa, NULL);
	sa.sa_handler = on_term;
	sigaction(SIGTERM, &sa, NULL);
	sigaction(SIGINT, &sa, NULL);

	at_init(&ops);
	/* link events (a Mac starts or ends) without polling */
	int nl = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC | SOCK_NONBLOCK, NETLINK_ROUTE_);
	if (nl >= 0) {
		struct sockaddr_nl_ a = { AF_NETLINK, 0, 0, RTMGRP_LINK_ };
		if (bind(nl, (struct sockaddr *)&a, sizeof a) < 0) {
			close(nl);
			nl = -1;
		}
	}
	if (nl < 0) logf_("no netlink (%s): looking for new links every 5 s", strerror(errno));
	/* printers.conf: the Printers panel rewrites it without telling us */
	char dir[256];
	snprintf(dir, sizeof dir, "%s", conf_path);
	char *slash = strrchr(dir, '/');
	if (slash) *slash = 0; else strcpy(dir, ".");
	/* (the folder may not exist yet: then its parent is watched until it does) */
	char parent[256];
	snprintf(parent, sizeof parent, "%s", dir);
	slash = strrchr(parent, '/');
	if (slash && slash != parent) *slash = 0; else strcpy(parent, "/");
	const uint32_t evs = IN_CLOSE_WRITE | IN_MOVED_TO | IN_CREATE | IN_DELETE | IN_MOVED_FROM;
	int ino = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	int watching_dir = ino >= 0 && inotify_add_watch(ino, dir, evs) >= 0;
	if (ino >= 0 && !watching_dir && inotify_add_watch(ino, parent, IN_CREATE | IN_MOVED_TO) < 0) {
		close(ino);
		ino = -1;
	}
	if (ino < 0) logf_("cannot watch %s (%s): reading %s every 5 s", dir, strerror(errno), conf_path);
	if (drop_privileges() < 0) return 1;
	load_config();
	scan_links();

	uint32_t last_conf = now_ms();
	struct pollfd pf[64];
	struct link *pl[64];
	while (!quit) {
		int n = 0;
		if (nl >= 0) {
			pf[n].fd = nl;
			pf[n].events = POLLIN;
			pl[n++] = NULL;
		}
		if (ino >= 0) {
			pf[n].fd = ino;
			pf[n].events = POLLIN;
			pl[n++] = (struct link *)&ino;	/* (marker) */
		}
		uint32_t t = now_ms(), wait = 0xffffffff;
		for (struct link *lk = links; lk && n < 64; lk = lk->next) {
			pf[n].fd = lk->fd;
			pf[n].events = POLLIN;
			pl[n++] = lk;
			uint32_t w = at_tick(lk->at, t);
			if (w < wait) wait = w;
		}
		if ((nl < 0 || ino < 0) && wait > 5000) wait = 5000;
		int timeout = wait == 0xffffffff ? -1 : (int)wait + 1;
		int r = poll(pf, n, timeout);
		if (r < 0 && errno != EINTR) {
			logf_("poll: %s", strerror(errno));
			break;
		}
		if (reload) {
			reload = 0;
			load_config();
		}
		t = now_ms();
		if ((nl < 0 || ino < 0) && t - last_conf >= 5000) {
			last_conf = t;
			if (ino < 0) check_config();
			if (nl < 0) scan_links();
		}
		int rescan = 0;
		for (int i = 0; r > 0 && i < n; i++) {
			if (!(pf[i].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))) continue;
			if (!pl[i]) {
				char buf[4096];
				while (recv(nl, buf, sizeof buf, 0) > 0) {}
				rescan = 1;
				continue;
			}
			if (pl[i] == (struct link *)&ino) {
				char buf[1024];
				while (read(ino, buf, sizeof buf) > 0) {}
				if (!watching_dir) watching_dir = inotify_add_watch(ino, dir, evs) >= 0;
				check_config();
				continue;
			}
			struct link *lk = pl[i];
			if (pf[i].revents & POLLNVAL) {
				rescan = 1;
				continue;
			}
			if (pf[i].revents & POLLERR) {
				/* ENETDOWN when the socket was bound before macbox
				 * brought the tap up: the kernel hooks the socket in
				 * at NETDEV_UP, but the error stays pending (and poll
				 * keeps waking) until it is read */
				int err = 0;
				socklen_t el = sizeof err;
				getsockopt(lk->fd, SOL_SOCKET, SO_ERROR, &err, &el);
				if (verbose) logf_("%s: %s", lk->name, strerror(err));
				rescan = 1;
			}
			uint8_t frame[1600];
			struct sockaddr_ll from;
			for (int k = 0; k < 64; k++) {
				socklen_t fl = sizeof from;
				ssize_t len = recvfrom(lk->fd, frame, sizeof frame, 0, (struct sockaddr *)&from, &fl);
				if (len < 0) {
					if (errno == ENETDOWN || errno == ENXIO || errno == ENODEV) rescan = 1;
					break;
				}
				if (from.sll_pkttype == PACKET_OUTGOING) continue;
				trace_atp(lk->name, "in ", frame, (int)len);
				at_input(lk->at, frame, (int)len, now_ms());
			}
		}
		if (rescan) scan_links();
	}
	while (links) link_drop(&links);
	logf_("stopped");
	return 0;
}
