/*
 * web_fetch.c - fetching for Expedition (web.h).
 *
 * The network is the work of a helper process, expedition-fetch
 * (tools/expedition/fetch.c): libcurl and Mbed TLS stay out of the
 * desktop's binary, a fetch can be given up by ending the helper, and the
 * window goes on answering while a slow Mac works through a TLS
 * handshake. The helper writes to a pipe:
 *
 *	stage TEXT		what it is doing, any number of times
 *	status 200		then the reply's head: the HTTP status,
 *	url https://...		the address after redirections,
 *	type text/html		the Content-Type,
 *	length 1234		the Content-Length, if the server gave one,
 *	disposition TEXT	the Content-Disposition, if it gave one,
 *				an empty line, and the body.
 *	error TEXT		in place of all that: why there is no reply
 *
 * A file:// address is read here, with no helper.
 *
 * When Expedition is confined (web_confine.c) this process can neither
 * start a program nor signal one: the helper is then started, waited for
 * and ended by the starter, which is asked over a socket. The reply still
 * comes straight from the helper, by the pipe made here.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "web.h"
#include "web_confine.h"
#include "web_policy.h"

#define HELPER "/usr/libexec/expedition-fetch"
/* f->pid of a helper that is the starter's child, not ours */
#define STARTERS (-2)

static int fail(WebFetch *f, const char *why)
{
	snprintf(f->error, sizeof f->error, "%s", why);
	f->done = 1;
	return -1;
}

static int hex(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1;
}

int web_file_path(const char *url, char *path, size_t size)
{
	const char *p = url + 7;	/* after file:// */
	size_t n = 0;
	if (strncasecmp(url, "file://", 7) || !size) return -1;
	p += strcspn(p, "/");	/* a host name means this computer */
	for (; *p && *p != '?' && *p != '#' && n + 1 < size; p++) {
		if (*p == '%' && hex(p[1]) >= 0 && hex(p[2]) >= 0) {
			path[n++] = (char)(hex(p[1]) << 4 | hex(p[2]));
			p += 2;
		} else path[n++] = *p;
	}
	path[n] = 0;
	return strlen(path) == n ? 0 : -1;
}

static int read_file(WebFetch *f, const char *url)
{
	char path[WEB_URL_MAX];
	if (web_file_path(url, path, sizeof path)) return fail(f, "The file's name is not valid.");
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	struct stat st;
	/* Confined, Expedition is refused every file outside a few folders,
	 * whoever may read it. */
	if (fd < 0 && errno == EACCES && web_confine_state() != WEB_UNCONFINED)
		return fail(f, "Expedition may open files only in the folder Expedition in your Downloads and in "
			       "/usr/share/doc. This file is somewhere else, or you may not read it. A file elsewhere "
			       "that is not hidden opens if Expedition is started with it: double-click it in Finder, or "
			       "deskweb FILE in Terminal.");
	if (fd < 0) return fail(f, errno == ENOENT ? "There is no file with that name." :
				errno == EACCES ? "You may not read that file." : "The file could not be opened.");
	if (fstat(fd, &st) || !S_ISREG(st.st_mode)) {
		close(fd);
		return fail(f, S_ISDIR(st.st_mode) ? "That is a folder. Open it in Finder." : "That is not a file that can be shown.");
	}
	size_t size = (size_t)st.st_size;
	if (size > f->max) {
		size = f->max;
		f->truncated = 1;
	}
	f->buf = malloc(size + 1);
	if (!f->buf) {
		close(fd);
		return fail(f, "There is not enough memory to open the file.");
	}
	while (f->n < size) {
		ssize_t r = read(fd, f->buf + f->n, size - f->n);
		if (r < 0 && errno == EINTR) continue;
		if (r <= 0) break;
		f->n += (size_t)r;
	}
	close(fd);
	f->head = f->done = 1;
	f->status = 200;
	return 0;
}

static const char *helper = HELPER;
static int helper_there;
static char jar[512];

/* Once, before anything is confined: is there a helper, and the cookie
 * jar ~/.config/expedition-cookies/cookies in a folder only the user can
 * read. The jar has a folder of its own because the helper is allowed to
 * write there and nowhere else. One kept beside the bookmarks by an
 * earlier Expedition is moved, but only by the start that makes the
 * folder: the old place is one the confined deskweb can write, and a jar
 * that a page left there later must not become the jar. */
void web_fetch_init(void)
{
	char dir[480], old[480];
	struct stat st;
	const char *home = getenv("HOME"), *other = getenv("EXPEDITION_FETCH");
	if (other && other[0]) helper = other;
	helper_there = !access(helper, X_OK);
	jar[0] = 0;
	if (!home || home[0] != '/' || strlen(home) > 400) return;
	snprintf(dir, sizeof dir, "%s/.config", home);
	mkdir(dir, 0700);
	snprintf(dir, sizeof dir, "%s/" WEB_COOKIE_DIR, home);
	int first = !mkdir(dir, 0700);
	if (!first && errno != EEXIST) return;
	snprintf(jar, sizeof jar, "%s/cookies", dir);
	snprintf(old, sizeof old, "%s/.config/expedition/cookies", home);
	if (first && !lstat(old, &st) && S_ISREG(st.st_mode) && rename(old, jar)) { /* it stays */ }
}

const char *web_fetch_helper(void)
{
	return helper_there ? helper : NULL;
}

const char *web_fetch_jar(void)
{
	return jar[0] ? jar : NULL;
}

int web_fetch_start(WebFetch *f, const char *url, const char *post, const char *accept, size_t max, int cookies, const char *auth)
{
	memset(f, 0, sizeof *f);
	f->pid = f->fd = f->sink = -1;
	f->length = -1;
	f->max = max;
	snprintf(f->url, sizeof f->url, "%s", url);
	if (strlen(url) >= sizeof f->url) return fail(f, "The address is too long.");
	int scheme = web_url_scheme(url);
	if (scheme == WEB_FILE) return read_file(f, url);
	if (scheme != WEB_HTTP && scheme != WEB_HTTPS && scheme != WEB_FTP) return fail(f, "Expedition cannot open this kind of address.");
	size_t post_n = post ? strlen(post) : 0, auth_n = auth ? strlen(auth) : 0;
	if (post_n > 60000) return fail(f, "The form holds more than Expedition can send.");
	if (auth_n > 530 || (auth && web_url_scheme(url) == WEB_FTP)) return fail(f, "The name and password cannot be sent.");
	int in_use = post || auth;
	/* Not confined when it should be: nothing from the network is read. */
	if (web_confine_state() == WEB_CONFINE_FAILED) return fail(f, web_confine_notice());
	if (!helper_there)
		return fail(f, "The part of Expedition that reaches the network (expedition-fetch) is not installed on this system.");
	int confined = web_confine_state() == WEB_CONFINED;
	int out[2], in[2] = { -1, -1 };
	if (pipe2(out, O_CLOEXEC)) return fail(f, "The network helper could not be started.");
	if (in_use && pipe2(in, O_CLOEXEC)) {
		close(out[0]);
		close(out[1]);
		return fail(f, "The network helper could not be started.");
	}
	/* Confined, the starter runs it, with these pipes; it is told which
	 * use of the cookie jar is wanted, never where the jar is. */
	pid_t pid = !confined ? fork() : web_launch(WEB_SLOT_PAGE, url, accept, cookies, post != NULL, auth != NULL, in[0], out[1]) ? -1 : STARTERS;
	if (pid == -1) {
		close(out[0]);
		close(out[1]);
		if (in_use) close(in[0]), close(in[1]);
		return fail(f, "The network helper could not be started.");
	}
	if (!pid && !confined) {
		const char *argv[10];
		/* without the jar the helper sends no cookies and keeps none */
		const char *with = cookies != WEB_NO_COOKIES && jar[0] ? jar : NULL;
		int n = 0, null = open("/dev/null", O_RDWR);
		dup2(in_use ? in[0] : null, 0);
		dup2(out[1], 1);
		for (int fd = 3; fd < 64; fd++) close(fd);
		argv[n++] = helper;
		if (accept) argv[n++] = "-a", argv[n++] = accept;
		if (with) argv[n++] = "-j", argv[n++] = with;
		if (post) argv[n++] = "-p";
		/* the jar is for this host: the helper goes to no other with it */
		else if (with && cookies == WEB_COOKIES_HOST) argv[n++] = "-s";
		if (auth) argv[n++] = "-u";
		argv[n++] = url;
		argv[n] = NULL;
		execv(helper, (char *const *)argv);
		_exit(127);
	}
	close(out[1]);
	if (in_use) {
		/* At most 60000 bytes and a name: the pipe takes them without
		 * waiting. The name and the password come first. */
		close(in[0]);
		if (auth && write(in[1], auth, auth_n) != (ssize_t)auth_n) { /* the helper reports what it got */ }
		if (post && write(in[1], post, post_n) != (ssize_t)post_n) { /* likewise */ }
		close(in[1]);
	}
	fcntl(out[0], F_SETFL, fcntl(out[0], F_GETFL) | O_NONBLOCK);
	f->pid = pid;
	f->fd = out[0];
	return 0;
}

/* The helper's lines before the body. */
static void read_head(WebFetch *f)
{
	while (!f->head) {
		char *line = f->buf + f->parsed, *end = memchr(line, '\n', f->n - f->parsed);
		if (!end) return;
		size_t len = (size_t)(end - line);
		f->parsed += len + 1;
		if (!len) {
			f->head = 1;
			f->body = f->parsed;
		} else if (len > 6 && !memcmp(line, "stage ", 6)) snprintf(f->stage, sizeof f->stage, "%.*s", (int)len - 6, line + 6);
		else if (len > 7 && !memcmp(line, "status ", 7)) f->status = atoi(line + 7);
		else if (len > 4 && !memcmp(line, "url ", 4) && len - 4 < sizeof f->url) snprintf(f->url, sizeof f->url, "%.*s", (int)len - 4, line + 4);
		else if (len > 6 && !memcmp(line, "moved ", 6) && len - 6 < sizeof f->moved) snprintf(f->moved, sizeof f->moved, "%.*s", (int)len - 6, line + 6);
		else if (len > 5 && !memcmp(line, "type ", 5)) snprintf(f->type, sizeof f->type, "%.*s", (int)len - 5, line + 5);
		else if (len > 7 && !memcmp(line, "length ", 7)) f->length = atoll(line + 7);
		else if (len > 11 && !memcmp(line, "auth basic ", 11)) snprintf(f->realm, sizeof f->realm, "%.*s", (int)len - 11, line + 11);
		else if (len > 12 && !memcmp(line, "auth digest ", 12)) {
			snprintf(f->realm, sizeof f->realm, "%.*s", (int)len - 12, line + 12);
			f->digest = 1;
		}
		else if (len > 12 && !memcmp(line, "disposition ", 12))
			snprintf(f->disposition, sizeof f->disposition, "%.*s", (int)len - 12, line + 12);
		else if (len > 6 && !memcmp(line, "error ", 6)) snprintf(f->error, sizeof f->error, "%.*s", (int)len - 6, line + 6);
	}
}

static int ended;	/* how the last helper ended: its wait status */
static void reap(WebFetch *f, int kill_it);

/* A download: what buf holds of the body, written to the sink. */
static int flush(WebFetch *f)
{
	size_t at = f->body;
	while (at < f->n) {
		ssize_t w = write(f->sink, f->buf + at, f->n - at);
		if (w < 0 && errno == EINTR) continue;
		if (w <= 0) {
			f->sink_error = w < 0 ? errno : ENOSPC;
			reap(f, 1);
			return -1;
		}
		at += (size_t)w;
		f->got += w;
	}
	f->n = f->parsed = f->body;
	return 0;
}

int web_fetch_sink(WebFetch *f, int fd)
{
	f->sink = fd;
	if (!f->head) return 0;
	if (flush(f)) {
		f->done = 1;
		return -1;
	}
	/* what is left of buf is the head; a small one will do from now on */
	return 0;
}

int web_fetch_keep(WebFetch *f)
{
	if (f->pid != STARTERS) return 0;	/* unconfined: the helper is ours */
	if (web_launch_keep()) {
		reap(f, 1);
		f->done = 1;
		snprintf(f->error, sizeof f->error, "The download could not be kept apart from the page.");
		return -1;
	}
	f->slot = WEB_SLOT_DOWNLOAD;
	return 0;
}

static void reap(WebFetch *f, int kill_it)
{
	if (f->fd >= 0) close(f->fd);
	f->fd = -1;
	if (f->pid > 0 || f->pid == STARTERS) {
		int status = 0;
		if (f->pid == STARTERS) status = web_launch_reap(f->slot, kill_it);
		else {
			if (kill_it) kill(f->pid, SIGKILL);
			while (waitpid(f->pid, &status, 0) < 0 && errno == EINTR) ;
		}
		if (!kill_it && !(WIFEXITED(status) && !WEXITSTATUS(status))) f->truncated = 1;
		ended = status;
	}
	f->pid = -1;
}

int web_fetch_read(WebFetch *f)
{
	if (f->done) return 1;
	for (;;) {
		if (f->n + 4096 > f->cap) {
			size_t nc = f->cap ? f->cap * 2 : 16384;
			char *p = realloc(f->buf, nc);
			if (!p) {
				f->truncated = 1;
				reap(f, 1);
				break;
			}
			f->buf = p;
			f->cap = nc;
		}
		ssize_t r = read(f->fd, f->buf + f->n, f->cap - f->n);
		if (r < 0 && errno == EINTR) continue;
		if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			read_head(f);
			return 0;
		}
		if (r <= 0) {
			reap(f, 0);
			break;
		}
		f->n += (size_t)r;
		read_head(f);
		if (f->head && f->sink >= 0) {
			if (flush(f)) break;
			continue;
		}
		if (f->sniff && !f->sniffed && f->head && f->n - f->body >= WEB_SNIFF) {
			f->sniffed = 1;
			return 2;
		}
		if (f->head && f->n - f->body > f->max) {
			/* enough: more would not fit in memory */
			f->n = f->body + f->max;
			f->truncated = 1;
			reap(f, 1);
			break;
		}
	}
	read_head(f);
	f->done = 1;
	/* (signal 31 is the confinement ending a helper that made a system
	 * call its starter's list lacks, before it could say so) */
	if (!f->head && !f->error[0])
		snprintf(f->error, sizeof f->error, "The network helper stopped before it had an answer (%s %d).",
			 WIFSIGNALED(ended) ? "signal" : "status", WIFSIGNALED(ended) ? WTERMSIG(ended) : WEXITSTATUS(ended));
	if (f->error[0]) f->truncated = 0;
	return 1;
}

void web_fetch_stop(WebFetch *f)
{
	reap(f, 1);
	free(f->buf);
	f->buf = NULL;
	f->n = f->cap = f->body = f->parsed = 0;
	f->done = 1;
}

char *web_fetch_take(WebFetch *f, size_t *n)
{
	char *buf = f->buf;
	*n = f->n > f->body ? f->n - f->body : 0;
	if (buf && f->body) memmove(buf, buf + f->body, *n);
	if (!buf) buf = malloc(1);
	f->buf = NULL;
	f->n = f->cap = f->body = f->parsed = 0;
	return buf;
}
