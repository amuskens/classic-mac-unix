/*
 * expedition-fetch - the network's side of Expedition, the desktop's web
 * browser (docs/expedition.md, desktop/src/web_fetch.c).
 *
 *   expedition-fetch [-a ACCEPT] [-j COOKIE-JAR] [-p] [-s] URL
 *
 * Fetches one http or https address with libcurl and writes the reply to
 * standard output in the form web_fetch.c describes. With -p the body of
 * a POST is read from standard input (so that what a form holds is not on
 * a command line for others to read). With -s a redirection is followed
 * only while it stays with the host of URL: one that leads to another
 * host is reported as "moved" and not fetched, so that the cookies in the
 * jar go to no host but the one Expedition chose them for.
 */
#include <curl/curl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static CURL *curl;
static int head_sent, secure, stay;
static char host[256];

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
	snprintf(num, sizeof num, "%ld", status);
	line("status", num);
	if (url) line("url", url);
	if (type) line("type", type);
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
	switch (code) {
	case CURLE_COULDNT_RESOLVE_HOST:
		snprintf(why, sizeof why, "No server named %s could be found. Check the address and the network.", host);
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
		snprintf(why, sizeof why, "A secure connection to %s could not be made (%s).", host, detail);
		break;
	case CURLE_TOO_MANY_REDIRECTS:
		snprintf(why, sizeof why, "The server %s sends the reader round in a circle.", host);
		break;
	case CURLE_UNSUPPORTED_PROTOCOL:
		snprintf(why, sizeof why, "Expedition opens only http:// and https:// addresses on the network.");
		break;
	default:
		snprintf(why, sizeof why, "%s", detail);
	}
	line("error", why);
	out("\n", 1);
}

int main(int argc, char **argv)
{
	const char *accept = "text/html,application/xhtml+xml,text/plain;q=0.9,image/png,image/jpeg,image/gif,*/*;q=0.5";
	const char *jar = NULL;
	int post = 0, opt;
	char errbuf[CURL_ERROR_SIZE] = "", header[400], *body = NULL, *next = NULL;
	size_t body_n = 0;
	while ((opt = getopt(argc, argv, "a:j:ps")) != -1) {
		if (opt == 'a') accept = optarg;
		else if (opt == 'j') jar = optarg;
		else if (opt == 'p') post = 1;
		else if (opt == 's') stay = 1;
		else return 2;
	}
	if (optind + 1 != argc || (post && stay)) {
		fprintf(stderr, "usage: expedition-fetch [-a accept] [-j cookie-jar] [-p | -s] url\n");
		return 2;
	}
	const char *url = argv[optind];
	if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) {
		fail(CURLE_UNSUPPORTED_PROTOCOL, "");
		return 1;
	}
	secure = !strncmp(url, "https://", 8);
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
	curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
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
