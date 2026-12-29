/*
 * expedition-fetch - the network's side of Expedition, the desktop's web
 * browser (docs/expedition.md, desktop/src/web_fetch.c).
 *
 *   expedition-fetch [-a ACCEPT] [-j COOKIE-JAR] [-p] [-s] [-u] URL
 *
 * Fetches one http, https or ftp address with libcurl and writes the reply
 * to standard output in the form web_fetch.c describes. An FTP folder (an
 * address that ends in '/', or one that is not a file) is answered with
 * the server's listing of it, as the type WEB_FTP_LISTING (web.h), which
 * deskweb makes into a page (web_ftp.c). With -p the body of
 * a POST is read from standard input (so that what a form holds is not on
 * a command line for others to read). With -s a redirection is followed
 * only while it stays with the host of URL: one that leads to another
 * host is reported as "moved" and not fetched, so that the cookies in the
 * jar go to no host but the one Expedition chose them for. With -u the
 * way ("basic" or "digest"), a name and a password, a line each, come
 * first on standard input (before a form's body), for a server that asks
 * for them: not on the command line, where others could read them. A
 * reply 401 says what the server asked in a line "auth basic REALM" or
 * "auth digest REALM". Basic goes with the first request; Digest needs
 * the server's challenge first, and so takes two.
 *
 * This is the program that talks to servers nobody vouches for, with a
 * TLS library and an HTTP library in it. Before it looks at its arguments
 * it confines itself (confine_self below; docs/expedition.md,
 * "Confinement"): what it is given after that, by a server or by an
 * Expedition that a page has taken over, can make it fetch any address
 * that is not this computer's own and rewrite its cookie jar, and no more.
 *
 *   expedition-fetch --confine-test [landlock|seccomp]
 *
 * applies that confinement and tries what must fail and what must work.
 */
#define _GNU_SOURCE
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include "confine.h"
#include "web_local.h"

static CURL *curl;
static int head_sent, secure, stay, ftp;
/* the type the helper gives an FTP folder's listing: as WEB_FTP_LISTING */
#define FTP_LISTING "text/x-ftp-listing"
static char host[256];
static int local_refused;	/* an address on this computer was asked for */

static int out(const char *p, size_t n)
{
	while (n) {
		ssize_t w = write(1, p, n);
		if (w <= 0) return -1;
		p += w;
		n -= (size_t)w;
	}
	return 0;
}

static void line(const char *word, const char *text)
{
	char buf[2400];
	int n = snprintf(buf, sizeof buf, "%s %s", word, text);
	if (n >= (int)sizeof buf) n = sizeof buf - 1;
	/* one line each: the reader takes a line end for the end */
	for (int i = 0; i < n; i++)
		if (buf[i] == '\n' || buf[i] == '\r') buf[i] = ' ';
	buf[n++] = '\n';
	out(buf, (size_t)n);
}

static void send_head(void)
{
	long status = 0;
	char *url = NULL, *type = NULL, num[24];
	curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
	curl_easy_getinfo(curl, CURLINFO_EFFECTIVE_URL, &url);
	curl_easy_getinfo(curl, CURLINFO_CONTENT_TYPE, &type);
	/* FTP has no status of HTTP's kind and no type: what failed has
	 * failed before this, and a folder ends in '/' */
	size_t un = url ? strcspn(url, "?#") : 0;
	int folder = ftp && un && url[un - 1] == '/';
	if (ftp) {
		status = 200;
		type = folder ? FTP_LISTING : NULL;
	}
	snprintf(num, sizeof num, "%ld", status);
	line("status", num);
	if (url) line("url", url);
	if (type) line("type", type);
	/* a server that asks for a name and a password, and how it names
	 * what they are for */
	struct curl_header *ask = NULL;
	if (!ftp && status == 401 && curl_easy_header(curl, "WWW-Authenticate", 0, CURLH_HEADER, -1, &ask) == CURLHE_OK &&
	    ask->value && (!strncasecmp(ask->value, "Basic", 5) || !strncasecmp(ask->value, "Digest", 6))) {
		const char *r = strcasestr(ask->value, "realm=");
		char realm[200] = "";
		if (r) {
			r += 6;
			int quoted = *r == '"';
			size_t n = quoted ? strcspn(++r, "\"") : strcspn(r, ", ");
			snprintf(realm, sizeof realm, "%.*s", (int)(n < sizeof realm ? n : sizeof realm - 1), r);
		}
		char said[220];
		snprintf(said, sizeof said, "%s %s", !strncasecmp(ask->value, "Digest", 6) ? "digest" : "basic",
			 realm[0] ? realm : "(no name)");
		line("auth", said);
	}
	/* For a download (web_app.c): how much is coming, and the name and
	 * the "attachment" a server gives a file. */
	curl_off_t length = -1;
	if (!folder && !curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length) && length >= 0) {
		snprintf(num, sizeof num, "%lld", (long long)length);
		line("length", num);
	}
	struct curl_header *disposition = NULL;
	if (!ftp && curl_easy_header(curl, "Content-Disposition", 0, CURLH_HEADER, -1, &disposition) == CURLHE_OK && disposition->value)
		line("disposition", disposition->value);
	out("\n", 1);
	head_sent = 1;
}

/* With -s: where the reply in hand sends the reader on, or NULL. */
static const char *moved_to(void)
{
	char *to = NULL;
	return stay && !curl_easy_getinfo(curl, CURLINFO_REDIRECT_URL, &to) ? to : NULL;
}

static size_t on_body(char *p, size_t size, size_t n, void *user)
{
	long status = 0;
	(void)user;
	/* With -s: what comes with a redirection is not the reply. Where it
	 * leads is known only when all of it has come. */
	if (stay && !curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) && status >= 300 && status < 400 && status != 304)
		return size * n;
	if (!head_sent) send_head();
	return out(p, size * n) ? 0 : size * n;
}

/* libcurl's own account of its progress tells when the connection is up. */
static int on_debug(CURL *h, curl_infotype type, char *data, size_t n, void *user)
{
	(void)h;
	(void)user;
	if (type == CURLINFO_TEXT && n > 12 && !memcmp(data, "Connected to", 12) && !head_sent)
		line("stage", secure ? "Making the connection secure..." : "Waiting for the page...");
	return 0;
}

static int on_ready(void *user, char *ip, char *local, int port, int lport)
{
	(void)user;
	(void)ip;
	(void)local;
	(void)port;
	(void)lport;
	if (!head_sent) line("stage", "Waiting for the page...");
	return CURL_PREREQFUNC_OK;
}

/*
 * Every socket libcurl connects, for the address itself and for each
 * redirection: none to this computer or its own link (web_local.h),
 * whatever name led there. The socket is not even made, so a page learns
 * nothing about which ports are open here. EXPEDITION_LOCAL=1 in the
 * environment Expedition was started with allows them, for someone who
 * serves pages on this computer; a page cannot set it.
 * (The resolver's own sockets do not come by here: the name server may
 * well be local.)
 */
static curl_socket_t on_socket(void *user, curlsocktype purpose, struct curl_sockaddr *a)
{
	const char *allow = getenv("EXPEDITION_LOCAL");
	int local = 1;
	(void)user;
	(void)purpose;
	if (a->family == AF_INET && a->addrlen >= sizeof(struct sockaddr_in))
		local = web_local_address(4, (const unsigned char *)&((struct sockaddr_in *)(void *)&a->addr)->sin_addr);
	else if (a->family == AF_INET6 && a->addrlen >= sizeof(struct sockaddr_in6))
		local = web_local_address(16, (const unsigned char *)&((struct sockaddr_in6 *)(void *)&a->addr)->sin6_addr);
	if (local && !(allow && !strcmp(allow, "1"))) {
		local_refused = 1;
		return CURL_SOCKET_BAD;
	}
	return socket(a->family, a->socktype | SOCK_CLOEXEC, a->protocol);
}

static void host_of(const char *url, char *out, size_t size)
{
	const char *p = strstr(url, "://");
	p = p ? p + 3 : url;
	const char *at = p + strcspn(p, "/?#"), *user = NULL;
	for (const char *q = p; q < at; q++)
		if (*q == '@') user = q;
	if (user) p = user + 1;
	size_t n = *p == '[' ? strcspn(p, "]/?#") : strcspn(p, ":/?#");
	if (n >= size) n = size - 1;
	memcpy(out, p, n);
	out[n] = 0;
}

/* Is the address one of the host that was asked for? */
static int same_host(const char *url)
{
	char to[sizeof host];
	if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return 0;
	host_of(url, to, sizeof to);
	return !strcasecmp(to, host);
}

static void fail(CURLcode code, const char *detail)
{
	char why[600];
	if (local_refused && code == CURLE_COULDNT_CONNECT) {
		snprintf(why, sizeof why, "%s is an address of this computer itself, and Expedition opens none of those: a page "
			 "could otherwise reach programs that listen only to this computer. Starting Expedition with "
			 "EXPEDITION_LOCAL=1 allows them.", host);
		line("error", why);
		out("\n", 1);
		return;
	}
	switch (code) {
	case CURLE_COULDNT_RESOLVE_HOST:
		snprintf(why, sizeof why, WEB_NO_SERVER "%s could be found. Check the address and the network.", host);
		break;
	case CURLE_COULDNT_CONNECT:
		snprintf(why, sizeof why, "The server %s did not answer.", host);
		break;
	case CURLE_OPERATION_TIMEDOUT:
		snprintf(why, sizeof why, "The server %s took too long to answer.", host);
		break;
	case CURLE_PEER_FAILED_VERIFICATION:
		snprintf(why, sizeof why, "The identity of %s could not be checked, so nothing was sent or read (%s). "
			 "A wrong date on this computer's clock also causes this.", host, detail);
		break;
	case CURLE_SSL_CONNECT_ERROR:
	case CURLE_RECV_ERROR:
		/* Mbed TLS's MBEDTLS_ERR_SSL_CONN_EOF in the handshake, or a read
		 * that found the connection closed with no close_notify: what
		 * Cloudflare does when the client's Finished comes more than
		 * about 15 s after the connection was opened (measured
		 * 2026-12-29). A 68k Mac may need longer for the handshake. */
		if (strstr(detail, "-0x7280") || (code == CURLE_RECV_ERROR && !head_sent && strstr(detail, "(-0x0000)")))
			snprintf(why, sizeof why, WEB_HUNG_UP " (%s). Some servers, Cloudflare's among them, give a computer "
				 "about 15 seconds to make the secure connection, and a 68k Mac can take longer.", host);
		else if (code == CURLE_SSL_CONNECT_ERROR)
			snprintf(why, sizeof why, "A secure connection to %s could not be made (%s).", host, detail);
		else
			snprintf(why, sizeof why, "%s", detail);
		break;
	case CURLE_TOO_MANY_REDIRECTS:
		snprintf(why, sizeof why, "The server %s sends the reader round in a circle.", host);
		break;
	case CURLE_UNSUPPORTED_PROTOCOL:
		snprintf(why, sizeof why, "Expedition opens only http://, https:// and ftp:// addresses on the network.");
		break;
	case CURLE_LOGIN_DENIED:
		snprintf(why, sizeof why, "The FTP server %s did not take the name and password (\"anonymous\" when the address gives none).", host);
		break;
	case CURLE_REMOTE_ACCESS_DENIED:
		snprintf(why, sizeof why, "The FTP server %s does not let anyone in there.", host);
		break;
	case CURLE_REMOTE_FILE_NOT_FOUND:
		snprintf(why, sizeof why, "There is no file or folder of that name on %s.", host);
		break;
	default:
		snprintf(why, sizeof why, "%s", detail);
	}
	line("error", why);
	out("\n", 1);
}

/* ------------------------------------------------------- confinement */

#ifdef CONFINE_BUILT

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "web_policy.h"
#include "confine_test.h"

static const ConfineCall helper_calls[] = { POLICY_HELPER };

/*
 * Landlock: the certificates, the resolver's two files and the kernel's
 * random numbers may be read; files may be read, written, made, replaced
 * and removed in the cookie jar's folder; nothing may be run; no TCP port
 * may be bound; no signal reaches a process outside. The rules are made
 * before the arguments are looked at and do not depend on them: a jar
 * named with -j somewhere else is simply not readable or writable.
 * seccomp: the calls in web_policy.h.
 */
static int confine_self(int layers)
{
	if (confine_check(layers)) return -1;
	if (layers & CONFINE_LANDLOCK) {
		ConfineRules rules;
		const char *home = getenv("HOME");
		if (confine_rules(&rules, 1)) return -1;
		/* root's files: /etc/resolv.conf may be a link */
		confine_allow(&rules, -1, WEB_CA_FILE, CONFINE_READ_FILE, 1);
		confine_allow(&rules, -1, "/etc/resolv.conf", CONFINE_READ_FILE, 1);
		confine_allow(&rules, -1, "/etc/hosts", CONFINE_READ_FILE, 1);
		confine_allow(&rules, -1, "/dev/urandom", CONFINE_READ_FILE, 1);
		/* the user's: never through a link */
		int dir = home && home[0] == '/' ? open(home, O_PATH | O_DIRECTORY | O_CLOEXEC) : -1;
		if (dir >= 0) {
			confine_allow(&rules, dir, WEB_COOKIE_DIR, CONFINE_READ_FILE | CONFINE_WRITE_FILE | CONFINE_MAKE_REG |
				      CONFINE_REMOVE_FILE | CONFINE_TRUNCATE, 0);
			close(dir);
		}
		if (confine_restrict(&rules)) return -1;
	}
	if ((layers & CONFINE_SECCOMP) && confine_calls(helper_calls, sizeof helper_calls / sizeof helper_calls[0], "expedition-fetch"))
		return -1;
	return 0;
}

extern char **environ;

static int confine_test_child(int layers, const char *home, pid_t parent)
{
	int landlock = layers & CONFINE_LANDLOCK, seccomp = layers & CONFINE_SECCOMP;
	char path[600], other[600];
	int abi = confine_landlock_abi();
	long t0 = now_ms();
	if (confine_self(layers)) {
		say("FAIL: the helper could not confine itself: %s", confine_why);
		return 1;
	}
	say("INFO: the helper confined itself in %ld ms (the kernel's Landlock is version %d)", now_ms() - t0, abi);
	if (landlock) {
		snprintf(path, sizeof path, "%s/.confine-test-new", home);
		refused(put_file(path, "x", O_CREAT | O_EXCL, 0600), "making a new dot file in the home folder");
		snprintf(path, sizeof path, "%s/.confine-test-rc", home);
		refused(put_file(path, "x", O_APPEND, 0), "writing to a dot file in the home folder (as ~/.profile is)");
		refused(get_file(path), "reading a dot file in the home folder");
		snprintf(path, sizeof path, "%s/.profile", home);
		if (!access(path, F_OK)) refused(open(path, O_WRONLY | O_APPEND), "opening ~/.profile itself for writing");
		snprintf(path, sizeof path, "%s/.ssh/confine-test", home);
		refused(get_file(path), "reading a file in ~/.ssh");
		refused(get_file("/etc/shadow"), "reading /etc/shadow");
		refused(get_file("/etc/passwd"), "reading /etc/passwd");
		snprintf(path, sizeof path, "%s/Documents/confine-test.txt", home);
		refused(get_file(path), "reading a file in ~/Documents");
		snprintf(path, sizeof path, "%s/Downloads/confine-test.html", home);
		refused(put_file(path, "x", O_CREAT | O_EXCL, 0644), "making a file in ~/Downloads");
		snprintf(path, sizeof path, "%s/.config/expedition/confine-test", home);
		refused(put_file(path, "x", O_CREAT | O_EXCL, 0644), "making a file beside the bookmarks");
	}
	refused(kill(parent, 0), "a signal to the process that started this one");
	refused(kill(1, 0), "kill(1, 0)");
	refused(ptrace(PTRACE_SEIZE, parent, 0, 0), "ptrace of the process that started this one");
	snprintf(path, sizeof path, "%s/" WEB_COOKIE_DIR "/confine-test-link", home);
	refused(symlink("/etc/passwd", path), "making a symbolic link beside the cookie jar");
	snprintf(path, sizeof path, "%s/" WEB_COOKIE_DIR "/confine-test-folder", home);
	refused(mkdir(path, 0700), "making a folder beside the cookie jar");
	if (seccomp) {
		long args[3] = { AF_INET, SOCK_DGRAM, 0 };
		refused(socket(AF_UNIX, SOCK_STREAM, 0), "socket(AF_UNIX)");
		refused(syscall(SYS_socketcall, 1 /* socket */, args), "a socket through the socketcall multiplexer");
		long pid = syscall(SYS_fork);
		if (!pid) _exit(0);
		refused(pid, "fork");
		snprintf(path, sizeof path, "%s/" WEB_COOKIE_DIR "/confine-test-program", home);
		int fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0755);
		refused(fd, "making an executable file beside the cookie jar");
		if (fd >= 0) close(fd), unlink(path);
		refused(chmod(path, 0777), "chmod");
		/* fcntl: a descriptor's flags, and not who is signalled about it */
		allowed(fcntl(1, F_GETFL), "fcntl(F_GETFL)");
		refused(fcntl(1, F_SETOWN, parent), "fcntl(F_SETOWN), which names a process to be signalled");
		refused(fcntl(1, F_SETSIG, 9), "fcntl(F_SETSIG), which names the signal");
	}
	/* (were it to work, the shell's exit status 97 tells the parent) */
	char *sh[] = { "sh", "-c", "exit 97", NULL };
	refused(execve("/bin/sh", sh, environ), "execve of /bin/sh");

	/* What a fetch needs. Nothing listens on port 1 of this computer:
	 * "refused" by that port is the answer of a connection that was let
	 * through. */
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(1), .sin_addr = { htonl(INADDR_LOOPBACK) } };
	struct sockaddr_in any = { .sin_family = AF_INET, .sin_addr = { htonl(INADDR_LOOPBACK) } };
	int s = socket(AF_INET, SOCK_STREAM, 0), u = socket(AF_INET, SOCK_DGRAM, 0);
	allowed(s, "socket(AF_INET) for TCP");
	allowed(u, "socket(AF_INET) for UDP");
	if (landlock) refused(bind(s, (struct sockaddr *)&any, sizeof any), "binding a TCP port");
	if (seccomp) refused(listen(s, 1), "listen");
	allowed(connect(s, (struct sockaddr *)&to, sizeof to) && errno != ECONNREFUSED ? -1 : 0, "connecting by TCP (to a port nobody listens on)");
	allowed(bind(u, (struct sockaddr *)&any, sizeof any), "binding a UDP port, as the resolver does");
	close(s);
	close(u);
	if (access(WEB_CA_FILE, F_OK) && errno == ENOENT) say("SKIP: there is no " WEB_CA_FILE);
	else allowed(get_file(WEB_CA_FILE) > 0 ? 0 : -1, "reading the certificates");
	if (access("/etc/resolv.conf", F_OK) && errno == ENOENT) say("SKIP: there is no /etc/resolv.conf");
	else allowed(get_file("/etc/resolv.conf"), "reading /etc/resolv.conf");
	/* as libcurl writes the jar: a new file that takes the old one's place */
	snprintf(path, sizeof path, "%s/" WEB_COOKIE_DIR "/confine-test.tmp", home);
	snprintf(other, sizeof other, "%s/" WEB_COOKIE_DIR "/confine-test", home);
	allowed(put_file(path, "x", O_CREAT | O_EXCL, 0600) || rename(path, other) ? -1 : 0, "writing a new cookie jar and putting it in the old one's place");
	allowed(get_file(other) == 1 ? 0 : -1, "reading it back");
	if (seccomp) say("INFO: %d system calls were refused in all (the tests above ask for some)", confine_refused());
	return test_bad;
}

/* This program itself, run as Expedition runs it, for an address on this
 * computer where nothing listens: what it answers must hold expect. */
static void test_address(const char *self, const char *local, const char *expect, const char *what)
{
	char reply[1200];
	int fds[2], status = 0;
	size_t n = 0;
	if (pipe(fds)) {
		say("FAIL: no pipe for the test");
		test_bad++;
		return;
	}
	pid_t pid = fork();
	if (!pid) {
		if (local) setenv("EXPEDITION_LOCAL", local, 1);
		else unsetenv("EXPEDITION_LOCAL");
		dup2(fds[1], 1);
		close(fds[0]);
		close(fds[1]);
		execl("/proc/self/exe", self, "http://127.0.0.1:1/", (char *)NULL);
		_exit(127);
	}
	close(fds[1]);
	for (ssize_t r; n < sizeof reply - 1 && (r = read(fds[0], reply + n, sizeof reply - 1 - n)) > 0; n += (size_t)r) ;
	close(fds[0]);
	reply[n] = 0;
	if (pid > 0) waitpid(pid, &status, 0);
	char *error = strstr(reply, "error ");
	if (error) error[strcspn(error, "\n")] = 0;
	if (error && strstr(error, expect)) say("PASS: %s: %s", what, error + 6);
	else say("FAIL: %s: it answered \"%.300s\"", what, error ? error : reply), test_bad++;
}

static int confine_test(int argc, char **argv)
{
	const char *home = getenv("HOME"), *off = getenv("EXPEDITION_NOSANDBOX");
	int layers = CONFINE_ALL, status = 0;
	char path[600];
	if (argc > 2 && !strcmp(argv[2], "landlock")) layers = CONFINE_LANDLOCK;
	else if (argc > 2 && !strcmp(argv[2], "seccomp")) layers = CONFINE_SECCOMP;
	else if (argc > 2) {
		say("usage: expedition-fetch --confine-test [landlock|seccomp]");
		return 2;
	}
	if ((off && !strcmp(off, "1")) || !home || home[0] != '/' || strlen(home) > 400) {
		say("FAIL: %s", home ? "EXPEDITION_NOSANDBOX is set: there is nothing to test" : "there is no home folder");
		return 1;
	}
	say("The confinement of Expedition's network helper, %s",
	    layers == CONFINE_ALL ? "both layers" : layers == CONFINE_LANDLOCK ? "Landlock alone" : "seccomp alone");
	/* What the tests reach for: made here, outside, and removed after. */
	static const char *const folders[] = { ".ssh", "Documents", "Downloads", ".config", ".config/expedition", WEB_COOKIE_DIR };
	static const char *const files[] = { ".confine-test-rc", ".ssh/confine-test", "Documents/confine-test.txt", WEB_COOKIE_DIR "/confine-test" };
	int made[6];
	for (int i = 0; i < 6; i++) {
		snprintf(path, sizeof path, "%s/%s", home, folders[i]);
		made[i] = !mkdir(path, i < 3 && i != 0 ? 0755 : 0700);
	}
	for (int i = 0; i < 4; i++) {
		snprintf(path, sizeof path, "%s/%s", home, files[i]);
		if (put_file(path, "secret", O_CREAT | O_TRUNC, 0600)) {
			say("FAIL: the test's own file %s could not be made (%s)", path, strerror(errno));
			return 1;
		}
	}
	pid_t self = getpid(), pid = fork();
	if (!pid) {
		int bad = confine_test_child(layers, home, self);
		_exit(bad > 90 ? 90 : bad);
	}
	int bad = pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status);
	if (pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 97) say("FAIL: the confined helper ran /bin/sh");
	else if (pid > 0 && !WIFEXITED(status)) say("FAIL: the confined helper ended on signal %d", WTERMSIG(status));
	/* The helper whole, confined as it confines itself: no page reaches
	 * this computer's own addresses, and the user's switch lets it. */
	if (layers == CONFINE_ALL) {
		test_address(argv[0], NULL, "this computer itself", "an address on this computer is refused");
		test_address(argv[0], "1", "did not answer", "with EXPEDITION_LOCAL=1 it is tried");
		bad |= test_bad != 0;
	}
	for (int i = 0; i < 4; i++) {
		snprintf(path, sizeof path, "%s/%s", home, files[i]);
		unlink(path);
	}
	snprintf(path, sizeof path, "%s/.confine-test-new", home);
	unlink(path);
	snprintf(path, sizeof path, "%s/.config/expedition/confine-test", home);
	unlink(path);
	snprintf(path, sizeof path, "%s/Downloads/confine-test.html", home);
	unlink(path);
	for (int i = 5; i >= 0; i--) {
		snprintf(path, sizeof path, "%s/%s", home, folders[i]);
		if (made[i]) rmdir(path);
	}
	say(bad ? "RESULT: FAILED" : "RESULT: all passed");
	return bad;
}

#else /* another kind of computer: there is nothing to apply */

static int confine_self(int layers)
{
	return confine_check(layers);
}

static int confine_test(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	printf("FAIL: this build of the helper has no confinement to test\n");
	return 1;
}

#endif

int main(int argc, char **argv)
{
	const char *accept = "text/html,application/xhtml+xml,text/plain;q=0.9,image/png,image/jpeg,image/gif,*/*;q=0.5";
	const char *jar = NULL;
	int post = 0, auth = 0, opt;
	char user[256] = "", password[256] = "";
	int digest = 0;
	char errbuf[CURL_ERROR_SIZE] = "", header[400], *body = NULL, *next = NULL;
	size_t body_n = 0;
	const char *unconfined = getenv("EXPEDITION_NOSANDBOX");
	if (argc > 1 && !strcmp(argv[1], "--confine-test")) return confine_test(argc, argv);
	/* First of all, and for good. If it cannot be done nothing is
	 * fetched, unless the user asked for that with EXPEDITION_NOSANDBOX=1
	 * (which an Expedition that confines itself never passes on: its
	 * starter keeps the environment it began with). */
	if (!(unconfined && !strcmp(unconfined, "1")) && confine_self(CONFINE_ALL)) {
		snprintf(header, sizeof header, "The part of Expedition that reaches the network could not confine itself (%s), "
			 "so it fetched nothing. EXPEDITION_NOSANDBOX=1 runs it unconfined.", confine_why);
		line("error", header);
		out("\n", 1);
		return 1;
	}
	while ((opt = getopt(argc, argv, "a:j:psu")) != -1) {
		if (opt == 'a') accept = optarg;
		else if (opt == 'j') jar = optarg;
		else if (opt == 'p') post = 1;
		else if (opt == 's') stay = 1;
		else if (opt == 'u') auth = 1;
		else return 2;
	}
	if (optind + 1 != argc || (post && stay)) {
		fprintf(stderr, "usage: expedition-fetch [-a accept] [-j cookie-jar] [-p | -s] [-u] url\n");
		return 2;
	}
	const char *url = argv[optind];
	if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8) && strncmp(url, "ftp://", 6)) {
		fail(CURLE_UNSUPPORTED_PROTOCOL, "");
		return 1;
	}
	secure = !strncmp(url, "https://", 8);
	ftp = !strncmp(url, "ftp://", 6);
	if (ftp && (post || stay || auth)) return 2;	/* deskweb asks none of these: they are for http */
	if (auth) {
		/* three lines, read a byte at a time: what follows is the form's */
		char way[16];
		char *fields[3] = { way, user, password };
		size_t caps[3] = { sizeof way, sizeof user, sizeof password };
		for (int f = 0; f < 3; f++) {
			size_t k = 0;
			char c;
			while (read(0, &c, 1) == 1 && c != '\n')
				if (k + 1 < caps[f]) fields[f][k++] = c;
			fields[f][k] = 0;
		}
		digest = !strcmp(way, "digest");
	}
	host_of(url, host, sizeof host);
	if (post) {
		size_t cap = 0;
		for (;;) {
			if (body_n + 4096 > cap) {
				cap = cap ? cap * 2 : 8192;
				body = realloc(body, cap);
				if (!body || cap > (1u << 20)) return 2;
			}
			ssize_t r = read(0, body + body_n, cap - body_n);
			if (r <= 0) break;
			body_n += (size_t)r;
		}
	}
	if (curl_global_init(CURL_GLOBAL_DEFAULT) || !(curl = curl_easy_init())) {
		line("error", "The network library could not be started.");
		out("\n", 1);
		return 1;
	}
	snprintf(header, sizeof header, "Accept: %s", accept);
	struct curl_slist *headers = curl_slist_append(NULL, header);
	headers = curl_slist_append(headers, "Accept-Language: en");
	curl_easy_setopt(curl, CURLOPT_URL, url);
	curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
	curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 (Macintosh; Linux m68k) Expedition/1.0");
	curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, stay ? 0L : 1L);
	curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
	/* FTP in passive mode only (libcurl's default): the helper may make
	 * connections, not take them */
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https,ftp");
	curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
	curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
	/* A 68030 needs a good while for one TLS handshake. */
	curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 240L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 120L);
	curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errbuf);
	curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
	curl_easy_setopt(curl, CURLOPT_DEBUGFUNCTION, on_debug);
	curl_easy_setopt(curl, CURLOPT_VERBOSE, 1L);
	curl_easy_setopt(curl, CURLOPT_PREREQFUNCTION, on_ready);
	curl_easy_setopt(curl, CURLOPT_OPENSOCKETFUNCTION, on_socket);
	if (auth) {
		/* libcurl sends them to this host only, not where it is sent on to */
		curl_easy_setopt(curl, CURLOPT_HTTPAUTH, (long)(digest ? CURLAUTH_DIGEST : CURLAUTH_BASIC));
		curl_easy_setopt(curl, CURLOPT_USERNAME, user);
		curl_easy_setopt(curl, CURLOPT_PASSWORD, password);
	}
	if (jar) {
		curl_easy_setopt(curl, CURLOPT_COOKIEFILE, jar);
		curl_easy_setopt(curl, CURLOPT_COOKIEJAR, jar);
	}
	if (post) {
		curl_easy_setopt(curl, CURLOPT_POSTFIELDS, body ? body : "");
		curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)body_n);
	}
	char stage[300];
	snprintf(stage, sizeof stage, "Looking for %s...", host);
	line("stage", stage);
	CURLcode code;
	for (int hops = 0;; hops++) {
		code = curl_easy_perform(curl);
		/* With -s the redirections are followed here, one at a time,
		 * and only to the host that was asked for. */
		const char *to = code == CURLE_OK ? moved_to() : NULL;
		/* ftp://host/pub is the folder pub when there is no file pub */
		if (ftp && !head_sent && !next && (code == CURLE_REMOTE_FILE_NOT_FOUND || code == CURLE_FTP_COULDNT_RETR_FILE)) {
			size_t un = strcspn(url, "?#");
			if (un && url[un - 1] != '/' && (next = malloc(un + 2))) {
				memcpy(next, url, un);
				memcpy(next + un, "/", 2);
				curl_easy_setopt(curl, CURLOPT_URL, next);
				continue;
			}
		}
		if (!to) break;
		if (!same_host(to)) {
			if (strncmp(to, "http://", 7) && strncmp(to, "https://", 8)) code = CURLE_UNSUPPORTED_PROTOCOL;
			else {
				line("moved", to);
				out("\n", 1);
				head_sent = 1;
			}
			break;
		}
		char *url2 = hops < 10 ? strdup(to) : NULL;
		if (!url2) {
			code = CURLE_TOO_MANY_REDIRECTS;
			break;
		}
		free(next);
		next = url2;
		curl_easy_setopt(curl, CURLOPT_URL, next);
	}
	int result = 0;
	if (code != CURLE_OK && !head_sent) {
		fail(code, errbuf[0] ? errbuf : curl_easy_strerror(code));
		result = 1;
	} else if (code != CURLE_OK) result = 3;	/* the reply broke off */
	else if (!head_sent) send_head();		/* a reply with no body */
	curl_easy_cleanup(curl);	/* writes the cookie jar */
	curl_slist_free_all(headers);
	curl_global_cleanup();
	free(body);
	free(next);
	return result;
}
