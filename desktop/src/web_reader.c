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
#include <string.h>
#include <strings.h>
#include "web.h"

/* ---------------------------------------------------------- furniture */

/* The words of a class or an id (parted by what is not a letter, and by
 * a capital after a small letter). A word that begins with a W_BEGINS
 * name marks furniture ("site-footer", "cookieNotice", "menus"); with a
 * W_WHOLE name only the whole word does ("nav", not "naval"). A W_ABOUT
 * word tells of furniture elsewhere, and its name marks none
 * ("has-sidebar", "no-banner", "menu-open"). */
enum { W_BEGINS, W_WHOLE, W_ABOUT };
#define W(word, how) { word, sizeof word - 1, how }
static const struct { const char *word; uint8_t n, how; } words[] = {
	W("menu", W_BEGINS), W("nav", W_WHOLE), W("navs", W_WHOLE), W("navbar", W_BEGINS), W("navbox", W_BEGINS),
	W("navigat", W_BEGINS), W("sidebar", W_BEGINS), W("footer", W_BEGINS), W("cookie", W_BEGINS), W("consent", W_BEGINS),
	W("banner", W_BEGINS), W("share", W_BEGINS), W("sharing", W_BEGINS), W("social", W_BEGINS), W("related", W_BEGINS),
	W("promo", W_BEGINS), W("newsletter", W_BEGINS), W("advert", W_BEGINS), W("sponsor", W_BEGINS),
	W("has", W_ABOUT), W("no", W_ABOUT), W("not", W_ABOUT), W("with", W_ABOUT), W("without", W_ABOUT), W("is", W_ABOUT),
	W("open", W_ABOUT), W("opened", W_ABOUT), W("closed", W_ABOUT), W("enabled", W_ABOUT), W("disabled", W_ABOUT)
};

/* What a word in lower case says: W_BEGINS for furniture, W_ABOUT, or -1. */
static int word_says(const char *w, size_t n)
{
	for (size_t i = 0; i < sizeof words / sizeof words[0]; i++) {
		if (words[i].word[0] != w[0] || n < words[i].n || memcmp(w, words[i].word, words[i].n)) continue;
		if (words[i].how == W_BEGINS) return W_BEGINS;
		if (n == words[i].n) return words[i].how == W_WHOLE ? W_BEGINS : W_ABOUT;
	}
	return -1;
}

int web_furniture(const char *names, size_t n)
{
	size_t i = 0;
	while (i < n) {
		/* one name: its words are runs of letters, and a capital after a
		 * small letter starts a new one */
		int found = 0, other = 0;
		while (i < n && isspace((unsigned char)names[i])) i++;
		while (i < n && !isspace((unsigned char)names[i])) {
			char w[16];
			size_t k = 0;
			if (!isalpha((unsigned char)names[i])) {
				i++;
				continue;
			}
			while (i < n && isalpha((unsigned char)names[i])) {
				if (k && isupper((unsigned char)names[i]) && islower((unsigned char)names[i - 1])) break;
				if (k < sizeof w) w[k++] = (char)tolower((unsigned char)names[i]);
				i++;
			}
			int says = k > 1 ? word_says(w, k) : -1;
			if (says == W_ABOUT) other = 1;
			else if (says == W_BEGINS) found = 1;
		}
		if (found && !other) return 1;
	}
	return 0;
}

/* ------------------------------------------------------------ scripts */

/* A short page that names JavaScript with one of these says that it is
 * of no use without it. */
static const char *const asks[] = {
	"enable", "disabled", "require", "not available", "turn on", "switch on", "activate", "need", "without javascript"
};

int web_wants_scripts(const char *text)
{
	if (!strstr(text, "javascript")) return 0;
	for (size_t i = 0; i < sizeof asks / sizeof asks[0]; i++)
		if (strstr(text, asks[i])) return 1;
	return 0;
}

/* ----------------------------------------------------------- trackers */

/* Parts of the addresses of pictures that are fetched only so that a
 * third party learns who read the page. Short on purpose: it is no
 * blocker of advertising, and most such pictures are caught by their
 * size (web_html.c). */
static const char *const trackers[] = {
	"google-analytics.com/", "googletagmanager.com/", "doubleclick.net/", "googlesyndication.com/",
	"facebook.com/tr?", "scorecardresearch.com/", "quantserve.com/", "pixel.wp.com/", "stats.wp.com/",
	"bat.bing.com/", "analytics.twitter.com/", "px.ads.linkedin.com/",
	"/pixel.gif", "/1x1.gif", "/__utm.gif", "/piwik.php", "/matomo.php"
};

int web_tracker(const char *src)
{
	for (size_t i = 0; i < sizeof trackers / sizeof trackers[0]; i++)
		if (strcasestr(src, trackers[i])) return 1;
	return 0;
}

/* -------------------------------------------------------------- sites */

/* The host of an address in lower case, without a user, a port or a last
 * dot. Returns its length, 0 if there is none. */
static size_t host_of(const char *url, char *out, size_t size)
{
	const char *p = strstr(url, "://");
	out[0] = 0;
	if (!p || p - url > 12) return 0;
	p += 3;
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
	if (!n || n >= size) return 0;
	for (size_t i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)p[i]);
	out[n] = 0;
	return n;
}

/* Second-level names under which a country registers sites. */
static const char *const second[] = { "co", "com", "org", "net", "ac", "gov", "edu" };

/* The part of a host that names its site. */
static const char *site_of(const char *host)
{
	size_t n = strlen(host);
	/* a number is a site by itself */
	if (host[0] == '[' || strspn(host, "0123456789.") == n) return host;
	const char *label[3] = { NULL, NULL, NULL };	/* the last, the one before, and the one before that */
	for (const char *p = host + n; p > host; p--)
		if (p[-1] == '.') {
			if (!label[0]) label[0] = p;
			else if (!label[1]) label[1] = p;
			else if (!label[2]) {
				label[2] = p;
				break;
			}
		}
	if (!label[0]) return host;
	if (!label[1]) label[1] = host;
	else if (!label[2]) label[2] = host;
	size_t sn = (size_t)(label[0] - 1 - label[1]);
	for (size_t i = 0; label[2] && strlen(label[0]) == 2 && i < sizeof second / sizeof second[0]; i++)
		if (strlen(second[i]) == sn && !memcmp(label[1], second[i], sn)) return label[2];
	return label[1];
}

int web_same_site(const char *a, const char *b)
{
	char ha[256], hb[256];
	if (!host_of(a, ha, sizeof ha) || !host_of(b, hb, sizeof hb)) return 0;
	return !strcmp(site_of(ha), site_of(hb));
}

/* ----------------------------------------------------------- FrogFind */

int web_frogfind(const char *url, char *out, size_t size)
{
	static const char hex[] = "0123456789ABCDEF";
	int scheme = web_url_scheme(url);
	if ((scheme != WEB_HTTP && scheme != WEB_HTTPS) || web_same_site(url, WEB_SEARCH)) return -1;
	size_t n = sizeof WEB_FROGFIND_READ - 1;
	if (size < n + 4) return -1;
	memcpy(out, WEB_FROGFIND_READ, n);
	/* the page, not a place on it */
	for (const unsigned char *p = (const unsigned char *)url; *p && *p != '#'; p++) {
		if (n + 4 > size) return -1;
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
