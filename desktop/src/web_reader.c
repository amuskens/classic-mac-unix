/*
 * web_reader.c - what Expedition's reader view and its lean fetching go
 * by (web.h, docs/expedition.md): the names that mark a page's furniture,
 * the words of a page that asks for scripts, the addresses of pictures
 * that only count readers, which hosts are one site, and the address of
 * FrogFind's reader. Each list is one short table here. web_html.c decides
 * with them while it reads the page, web.c and web_app.c when they fetch.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "web.h"

/* The tables are words parted by blanks, with a blank at each end. */
static int listed(const char *list, const char *w, size_t n)
{
	if (!n || memchr(w, ' ', n)) return 0;
	for (const char *p = list; p[1]; p = strchr(p + 1, ' '))
		if (!strncmp(p + 1, w, n) && p[1 + n] == ' ') return 1;
	return 0;
}

/* Does the word begin with one of the list's? */
static int begins(const char *list, const char *w, size_t n)
{
	for (const char *p = list; p[1]; p = strchr(p + 1, ' ')) {
		size_t k = strcspn(p + 1, " ");
		if (k <= n && !memcmp(p + 1, w, k)) return 1;
	}
	return 0;
}

/* ---------------------------------------------------------- furniture */

/*
 * A class or an id is read as words: parted by what is not a letter, and
 * by a capital after a small letter ("site-footer", "cookieNotice").
 *
 * built: parts of a page's frame, which nobody names a text after. A
 *     word that begins with one marks furniture ("footers",
 *     "advertisement"), and so do the whole words nav and navs.
 * topic: words that are as often what a text is about. One marks
 *     furniture only as a whole word, and only where it is what the name
 *     ends in, or is followed by nothing but words of the next table:
 *     "cookie-banner", "related-posts" and "vector-menu" are a banner,
 *     posts and a menu, while "cookie-recipe", "related-work",
 *     "share-price" and "menu-item" are a recipe, work, a price and an
 *     item.
 * with: the words that follow a topic in the names of furniture.
 * about: words that tell of furniture elsewhere, or of the place where a
 *     page's title stands, so that the name marks none ("has-sidebar",
 *     "no-banner", "menu-open", "hero-banner").
 * filed: a name that begins with one of these and goes on says what the
 *     text is filed under, as WordPress writes it ("category-cookies",
 *     "tag-social-media"), and marks none.
 */
static const char built[] = " navbar navbox navigat sidebar footer newsletter advert sponsor sharedaddy sharethis addthis addtoany ";
static const char topic[] = " menu menus menubar cookie cookies consent banner banners share sharing sharebar social socials "
			    "related promo promos ";
static const char with[] = " bar box wrap wrapper container area block widget widgets list links link buttons button btn icons "
			   "icon notice popup modal dialog message overlay law policy info gdpr privacy accept form top bottom "
			   "left right side main site page global primary secondary mobile desktop header title heading "
			   "label text post posts articles stories content items news media tools toolbar panel module inner "
			   "outer inline toggle dropdown mega user follow more reading products videos entries topics group "
			   "grid column sticky fixed floating strip feed embed count counts ad ads ";
static const char about[] = " has no not with without is open opened closed enabled disabled hero ";
static const char filed[] = " category tag type status format term topic ";

int web_furniture(const char *names, size_t n)
{
	size_t i = 0;
	while (i < n) {
		/* one name: has it a built part or a topic, is the topic
		 * followed by a word of the text's own, is it about furniture
		 * elsewhere? */
		int is_built = 0, is_topic = 0, is_about = 0, own = 0, count = 0;
		while (i < n && isspace((unsigned char)names[i])) i++;
		while (i < n && !isspace((unsigned char)names[i])) {
			char w[16];
			size_t k = 0, len = 0;
			if (!isalpha((unsigned char)names[i])) {
				i++;
				continue;
			}
			while (i < n && isalpha((unsigned char)names[i])) {
				if (len && isupper((unsigned char)names[i]) && islower((unsigned char)names[i - 1])) break;
				if (k < sizeof w) w[k++] = (char)tolower((unsigned char)names[i]);
				len++;
				i++;
			}
			int whole = len == k;	/* a longer word is none of the whole words */
			if (!count++ && whole && listed(filed, w, k)) is_about = 2;
			else if (len < 2) continue;
			else if (begins(built, w, k) || (whole && (k == 3 || k == 4) && !memcmp(w, "navs", k))) is_built = 1;
			else if (whole && listed(topic, w, k)) is_topic = 1, own = 0;
			else if (whole && listed(about, w, k)) is_about |= 1;
			else if (!(whole && listed(with, w, k))) own = 1;
		}
		/* "category" alone files nothing */
		if (is_about == 2 && count == 1) is_about = 0;
		if (!is_about && (is_built || (is_topic && !own))) return 1;
	}
	return 0;
}

/* ------------------------------------------------------------ scripts */

/* A short page asks for scripts if it names JavaScript in the same
 * sentence as, and no more than SCRIPT_NEAR characters from, one of
 * these: what the reader is to do before the name ("enable JavaScript",
 * "requires JavaScript", "without JavaScript"), or how things stand after
 * it ("JavaScript is disabled", "JavaScript must be enabled"). The two
 * words anywhere on the page say too little: "You need a text editor to
 * write JavaScript" asks for nothing. A word matches where it begins, so
 * "need" is also "needs". */
enum { SCRIPT_NEAR = 14 };
static const char *const ask_before[] = { "enable", "enabling", "require", "need", "turn on", "switch on", "activate", "without" };
static const char *const ask_after[] = { "disabled", "not available", "unavailable", "required", "enabled", "needed", "turned off",
					 "switched off" };

static int sentence_end(char c) { return c == '.' || c == '!' || c == '?' || c == '\n'; }

int web_wants_scripts(const char *text)
{
	static const char name[] = "javascript";
	size_t len = strlen(text), n = sizeof name - 1;
	for (const char *p = text; (p = strstr(p, name)); p += n) {
		size_t at = (size_t)(p - text), end = at + n, from = at, to = end;
		/* the sentence, as far as a word in reach can begin or end */
		while (from > 0 && at - from < SCRIPT_NEAR + 16 && !sentence_end(text[from - 1])) from--;
		while (to < len && to - end < SCRIPT_NEAR + 16 && !sentence_end(text[to])) to++;
		/* before the name: the word, the letters it goes on in
		 * ("requires"), and no more than SCRIPT_NEAR characters */
		for (size_t w = 0; w < sizeof ask_before / sizeof ask_before[0]; w++) {
			size_t wn = strlen(ask_before[w]);
			for (size_t i = from; i + wn <= at; i++) {
				if (memcmp(text + i, ask_before[w], wn) || (i > 0 && isalpha((unsigned char)text[i - 1]))) continue;
				size_t e = i + wn;
				while (e < at && isalpha((unsigned char)text[e])) e++;
				if (at - e <= SCRIPT_NEAR) return 1;
			}
		}
		/* after it: the word begins within reach */
		for (size_t w = 0; w < sizeof ask_after / sizeof ask_after[0]; w++) {
			size_t wn = strlen(ask_after[w]);
			for (size_t i = end; i + wn <= to && i - end <= SCRIPT_NEAR; i++)
				if (!memcmp(text + i, ask_after[w], wn) && !isalpha((unsigned char)text[i - 1])) return 1;
		}
	}
	return 0;
}

/* -------------------------------------------------------------- hosts */

/* The host in an address: after "//" and a user, before a port. Returns
 * its length and sets *host; 0 if the address names none. */
static size_t host_in(const char *url, const char **host)
{
	const char *p = url;
	if (p[0] != '/' || p[1] != '/') {
		p = strstr(url, "://");
		if (!p || p - url > 12) return 0;
		for (const char *q = url; q < p; q++)
			if (!isalnum((unsigned char)*q)) return 0;	/* no scheme: "://" is further on in a path */
		p++;
	}
	p += 2;
	size_t n = strcspn(p, "/?#"), e = 0;
	for (size_t i = n; i > 0; i--)
		if (p[i - 1] == '@') {
			p += i;
			n -= i;
			break;
		}
	if (n && p[0] == '[') {
		while (e < n && p[e] != ']') e++;
		n = e < n ? e + 1 : n;
	} else {
		while (e < n && p[e] != ':') e++;
		n = e;
	}
	while (n && p[n - 1] == '.') n--;
	*host = p;
	return n;
}

/* The host of an address in lower case, without a user, a port or a last
 * dot. Returns its length, 0 if there is none. */
static size_t host_of(const char *url, char *out, size_t size)
{
	const char *p = NULL;
	size_t n = url[0] == '/' ? 0 : host_in(url, &p);
	out[0] = 0;
	if (!n || n >= size) return 0;
	for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)p[i]);
	out[n] = 0;
	return n;
}

/* ----------------------------------------------------------- trackers */

/* Pictures that are fetched only so that a third party learns who read
 * the page: the hosts that serve them (with the start of the path, if
 * only some of the host's addresses count readers), and the file names
 * they commonly have. Short on purpose: it is no blocker of advertising,
 * and most such pictures are caught by their size (web_html.c). */
static const char *const tracker_hosts[] = {
	"google-analytics.com", "googletagmanager.com", "doubleclick.net", "googlesyndication.com", "facebook.com/tr",
	"scorecardresearch.com", "quantserve.com", "pixel.wp.com", "stats.wp.com", "bat.bing.com", "analytics.twitter.com",
	"px.ads.linkedin.com"
};
static const char *const tracker_names[] = { "/pixel.gif", "/1x1.gif", "/__utm.gif", "/piwik.php", "/matomo.php" };

int web_tracker(const char *src)
{
	const char *host = NULL, *path = src;
	size_t hn = host_in(src, &host);
	if (hn) {
		path = host + strcspn(host, "/?#");
		for (size_t i = 0; i < sizeof tracker_hosts / sizeof tracker_hosts[0]; i++) {
			const char *t = tracker_hosts[i];
			size_t tn = strcspn(t, "/"), pn = strlen(t + tn);
			/* the host or a name under it, and what the path begins with */
			if (hn < tn || strncasecmp(host + hn - tn, t, tn) || (hn > tn && host[hn - tn - 1] != '.')) continue;
			if (!pn || (!strncasecmp(path, t + tn, pn) && !isalnum((unsigned char)path[pn]))) return 1;
		}
	}
	size_t n = strcspn(path, "?#");
	for (size_t i = 0; i < sizeof tracker_names / sizeof tracker_names[0]; i++) {
		size_t tn = strlen(tracker_names[i]);
		if (n >= tn && !strncasecmp(path + n - tn, tracker_names[i], tn)) return 1;
	}
	return 0;
}

/* -------------------------------------------------------------- sites */

/* Names under which others register sites: the second-level names of
 * countries (example.co.uk, example.or.jp), and the commonest hosts that
 * give each of their users a name of their own. */
static const char second[] = " co com org net ac gov edu or ne go me ltd plc sch id ";
static const char shared[] = " github.io gitlab.io blogspot.com wordpress.com tumblr.com amazonaws.com s3.amazonaws.com "
			     "cloudfront.net herokuapp.com netlify.app vercel.app pages.dev workers.dev web.app firebaseapp.com "
			     "appspot.com azurewebsites.net neocities.org ";

/* The part of a host that names its site: the name registered, which is
 * one label more than the suffix it is registered under. */
static const char *site_of(const char *host)
{
	size_t n = strlen(host);
	/* a number is a site by itself */
	if (host[0] == '[' || strspn(host, "0123456789.") == n) return host;
	const char *tail[5] = { NULL, NULL, NULL, NULL, NULL };	/* tail[k]: the last k labels */
	int k = 1;
	for (const char *p = host + n; p > host && k < 5; p--)
		if (p[-1] == '.') tail[k++] = p;
	if (k < 5) tail[k] = host;
	if (!tail[2]) return host;
	int suffix = 1;
	if (strlen(tail[1]) == 2 && listed(second, tail[2], (size_t)(tail[1] - 1 - tail[2]))) suffix = 2;
	for (int j = 3; j > suffix; j--)
		if (tail[j] && listed(shared, tail[j], strlen(tail[j]))) suffix = j;
	return tail[suffix + 1] ? tail[suffix + 1] : host;
}

int web_same_site(const char *a, const char *b)
{
	char ha[256], hb[256];
	if (!host_of(a, ha, sizeof ha) || !host_of(b, hb, sizeof hb)) return 0;
	return !strcmp(site_of(ha), site_of(hb));
}

/* ----------------------------------------------------------- FrogFind */

/* The last labels of hosts that are not of the public network: FrogFind
 * could not fetch a page there, and would only learn its address. */
static const char private_tld[] = " local localhost localdomain lan internal intranet home corp arpa test invalid example ";

int web_frogfind(const char *url, char *out, size_t size)
{
	static const char hex[] = "0123456789ABCDEF";
	char host[256];
	int scheme = web_url_scheme(url);
	if ((scheme != WEB_HTTP && scheme != WEB_HTTPS) || !host_of(url, host, sizeof host) || web_same_site(url, WEB_SEARCH)) return -1;
	/* a number, a name of the local network */
	const char *dot = strrchr(host, '.');
	if (!dot || host[0] == '[' || strspn(host, "0123456789.") == strlen(host) || listed(private_tld, dot + 1, strlen(dot + 1))) return -1;
	/* as the page came: the address of a page fetched over TLS is not
	 * to be read on the way to FrogFind either */
	int n = snprintf(out, size, "%s" WEB_FROGFIND_READ, scheme == WEB_HTTPS ? "https" : "http");
	if (n < 0 || (size_t)n + 4 > size) return -1;
	/* without a name and password in it */
	const char *from = strstr(url, "://") + 3, *slash = from + strcspn(from, "/?#"), *user = NULL;
	for (const char *p = from; p < slash; p++)
		if (*p == '@') user = p;
	/* the page, not a place on it */
	for (const unsigned char *p = (const unsigned char *)url; *p && *p != '#'; p++) {
		if (user && p == (const unsigned char *)from) p = (const unsigned char *)user + 1;
		if ((size_t)n + 4 > size) return -1;
		if (isalnum(*p) || strchr("-._~", *p)) out[n++] = (char)*p;
		else {
			out[n++] = '%';
			out[n++] = hex[*p >> 4];
			out[n++] = hex[*p & 15];
		}
	}
	out[n] = 0;
	return 0;
}
