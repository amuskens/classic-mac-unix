/*
 * web_url.c - addresses for Expedition (web.h): making a link's address
 * whole, and reading what the user typed.
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include "doc.h"
#include "web.h"

/* The length of "scheme:" at the start of s, or 0. */
static size_t scheme_len(const char *s)
{
	if (!isalpha((unsigned char)s[0])) return 0;
	size_t i = 1;
	while (isalnum((unsigned char)s[i]) || s[i] == '+' || s[i] == '-' || s[i] == '.') i++;
	return s[i] == ':' ? i + 1 : 0;
}

int web_url_scheme(const char *url)
{
	size_t n = scheme_len(url);
	if (!n) return WEB_SCHEME_NONE;
	if (n == 5 && !strncasecmp(url, "http:", 5)) return WEB_HTTP;
	if (n == 6 && !strncasecmp(url, "https:", 6)) return WEB_HTTPS;
	if (n == 5 && !strncasecmp(url, "file:", 5)) return WEB_FILE;
	if (n == 6 && !strncasecmp(url, "about:", 6)) return WEB_ABOUT;
	return WEB_SCHEME_OTHER;
}

const char *web_url_fragment(const char *url)
{
	const char *f = strchr(url, '#');
	return f ? f + 1 : NULL;
}

int web_url_same_page(const char *a, const char *b)
{
	size_t na = strcspn(a, "#"), nb = strcspn(b, "#");
	return na == nb && !memcmp(a, b, na);
}

typedef struct {
	char *s;
	size_t n, size;
	int over;
} Out;

static void put(Out *o, int c)
{
	if (o->n + 1 < o->size) o->s[o->n++] = (char)c;
	else o->over = 1;
}

static void put_n(Out *o, const char *s, size_t n)
{
	while (n--) put(o, *s++);
}

/* A character of an address as it may be sent: blanks and whatever is
 * not ASCII are escaped, control characters are left out. */
static void put_escaped(Out *o, unsigned char c)
{
	static const char hex[] = "0123456789ABCDEF";
	if (c < 32 || c == 127) return;
	if (c > 126 || strchr(" \"<>\\^`{|}", c)) {
		put(o, '%');
		put(o, hex[c >> 4]);
		put(o, hex[c & 15]);
	} else put(o, c);
}

/* Take "." and ".." out of the path that starts at o->s + from. */
static void remove_dots(Out *o, size_t from)
{
	char *s = o->s + from;
	size_t n = o->n - from, r = 0, w = 0;
	if (!n || s[0] != '/') return;
	while (r < n) {
		/* s[r] is a '/': look at the segment after it */
		size_t e = r + 1;
		while (e < n && s[e] != '/') e++;
		size_t len = e - r - 1;
		if (len == 1 && s[r + 1] == '.') {
			if (e == n) s[w++] = '/';
		} else if (len == 2 && s[r + 1] == '.' && s[r + 2] == '.') {
			while (w && s[--w] != '/') ;
			if (e == n) s[w++] = '/';
		} else {
			memmove(s + w, s + r, e - r);
			w += e - r;
		}
		r = e;
	}
	if (!w) s[w++] = '/';
	o->n = from + w;
}

int web_url_resolve(const char *base, const char *ref, char *out, size_t size)
{
	Out o = { out, 0, size, 0 };
	if (!size) return -1;
	while (*ref && (unsigned char)*ref <= 32) ref++;
	size_t rn = strlen(ref);
	while (rn && (unsigned char)ref[rn - 1] <= 32) rn--;
	size_t sl = scheme_len(ref);
	if (sl > rn) sl = 0;
	const char *rest = ref;	/* what of ref is still to be copied */
	size_t path = 0;		/* where the path starts in out */
	int hier = 0;
	if (sl) {
		int kind = web_url_scheme(ref);
		for (size_t i = 0; i < sl; i++) put(&o, tolower((unsigned char)ref[i]));
		rest = ref + sl;
		if (kind == WEB_HTTP || kind == WEB_HTTPS || kind == WEB_FILE) {
			/* "http:page" and "http:/page" are written by nobody on purpose */
			if (strncmp(rest, "//", 2)) return -1;
			hier = 1;
		}
	} else {
		if (!base) return -1;
		size_t bs = scheme_len(base);
		int kind = web_url_scheme(base);
		if (kind != WEB_HTTP && kind != WEB_HTTPS && kind != WEB_FILE) {
			/* about: pages: only a whole address or a #place leads on */
			if (rn && ref[0] == '#') {
				put_n(&o, base, strcspn(base, "#"));
				for (size_t i = 0; i < rn; i++) put_escaped(&o, ref[i]);
				out[o.n] = 0;
				return o.over ? -1 : 0;
			}
			return -1;
		}
		if (strncmp(base + bs, "//", 2)) return -1;
		const char *auth = base + bs + 2;
		size_t an = strcspn(auth, "/?#");
		const char *bpath = auth + an;
		size_t pn = strcspn(bpath, "?#"), qn = strcspn(bpath, "#");
		hier = 1;
		if (rn >= 2 && ref[0] == '/' && ref[1] == '/') {
			put_n(&o, base, bs);
		} else if (rn && ref[0] == '/') {
			put_n(&o, base, bs + 2 + an);
			path = o.n;
			hier = 2;
		} else if (rn && ref[0] == '?') {
			put_n(&o, base, bs + 2 + an);
			if (!pn) put(&o, '/');
			put_n(&o, bpath, pn);
			hier = 0;
		} else if (!rn || ref[0] == '#') {
			put_n(&o, base, bs + 2 + an);
			if (!pn) put(&o, '/');
			put_n(&o, bpath, qn ? qn : 0);
			hier = 0;
		} else {
			put_n(&o, base, bs + 2 + an);
			path = o.n;
			size_t dir = pn;
			while (dir && bpath[dir - 1] != '/') dir--;
			if (dir) put_n(&o, bpath, dir);
			else put(&o, '/');
			hier = 2;
		}
	}
	size_t i = 0, restn = rn - (size_t)(rest - ref);
	if (hier == 1) {
		/* //host[:port], in small letters, then the path */
		put_n(&o, "//", 2);
		i = 2;
		while (i < restn && !strchr("/?#", rest[i])) {
			unsigned char c = rest[i++];
			if (c > 32 && c < 127) put(&o, tolower(c));
		}
		if (o.n < 3 || o.s[o.n - 1] == '/') {
			/* no host: only a file has none */
			if (web_url_scheme(o.s) != WEB_FILE) return -1;
		}
		path = o.n;
		if (i >= restn || rest[i] != '/') put(&o, '/');
	}
	/* the path */
	if (hier) {
		while (i < restn && rest[i] != '?' && rest[i] != '#') put_escaped(&o, rest[i++]);
		if (!o.over) remove_dots(&o, path);
	}
	while (i < restn) put_escaped(&o, rest[i++]);
	out[o.n] = 0;
	return o.over ? -1 : 0;
}

int web_url_file(const char *path, char *out, size_t size)
{
	static const char hex[] = "0123456789ABCDEF";
	Out o = { out, 0, size, 0 };
	if (!size) return -1;
	out[0] = 0;
	if (path[0] != '/') return -1;
	put_n(&o, "file://", 7);
	for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
		if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') ||
		    strchr("/-._~!$&'()*+,;=:@", *p))
			put(&o, *p);
		else {
			put(&o, '%');
			put(&o, hex[*p >> 4]);
			put(&o, hex[*p & 15]);
		}
	}
	out[o.n] = 0;
	if (o.over) out[0] = 0;
	return o.over ? -1 : 0;
}

size_t web_url_escape(const char *text, char *out, size_t size)
{
	static const char hex[] = "0123456789ABCDEF";
	Out o = { out, 0, size, 0 };
	if (!size) return 0;
	for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
		unsigned c = doc_unicode(*p);
		unsigned char u[4];
		int n = 0;
		if (c == ' ') {
			put(&o, '+');
			continue;
		}
		if (c < 128 && (isalnum(c) || strchr("-_.~", (int)c))) {
			put(&o, (int)c);
			continue;
		}
		if (c < 0x80) u[n++] = c;
		else if (c < 0x800) {
			u[n++] = 0xc0 | c >> 6;
			u[n++] = 0x80 | (c & 63);
		} else {
			u[n++] = 0xe0 | c >> 12;
			u[n++] = 0x80 | (c >> 6 & 63);
			u[n++] = 0x80 | (c & 63);
		}
		for (int i = 0; i < n; i++) {
			put(&o, '%');
			put(&o, hex[u[i] >> 4]);
			put(&o, hex[u[i] & 15]);
		}
	}
	out[o.n] = 0;
	return o.n;
}

void web_url_typed(const char *typed, char *out, size_t size, int *guessed)
{
	char t[WEB_URL_MAX];
	if (guessed) *guessed = 0;
	while (*typed == ' ') typed++;
	size_t n = strlen(typed);
	while (n && typed[n - 1] == ' ') n--;
	if (n >= sizeof t) n = sizeof t - 1;
	memcpy(t, typed, n);
	t[n] = 0;
	out[0] = 0;
	if (!n) return;
	if (!strncasecmp(t, "view-source:", 12) && t[12]) {
		/* the address it is the source of, as if typed */
		char inner[WEB_URL_MAX];
		web_url_typed(t + 12, inner, sizeof inner, NULL);
		if (inner[0] && strlen(inner) + 12 < size) snprintf(out, size, "view-source:%s", inner);
		return;
	}
	int kind = web_url_scheme(t);
	/* "localhost:8080" has no scheme, whatever it looks like */
	if (kind == WEB_SCHEME_OTHER && isdigit((unsigned char)t[scheme_len(t)])) kind = WEB_SCHEME_NONE;
	if (kind == WEB_ABOUT) {
		snprintf(out, size, "%s", t);
		return;
	}
	if (kind != WEB_SCHEME_NONE) {
		if (web_url_resolve(NULL, t, out, size)) out[0] = 0;
		if (out[0]) return;
	}
	char u[WEB_URL_MAX + 64];
	if (t[0] == '/') {
		snprintf(u, sizeof u, "file://%s", t);
		if (web_url_resolve(NULL, u, out, size)) out[0] = 0;
		return;
	}
	/* A name: no blanks, and a dot, a port or "localhost". */
	size_t host = strcspn(t, "/?#");
	int name = !strchr(t, ' ') && host && kind == WEB_SCHEME_NONE &&
		   (memchr(t, '.', host) || memchr(t, ':', host) || (host == 9 && !strncasecmp(t, "localhost", 9)));
	if (name && t[0] != '.' && t[host - 1] != '.') {
		snprintf(u, sizeof u, "https://%s", t);
		if (!web_url_resolve(NULL, u, out, size)) {
			if (guessed) *guessed = 1;
			return;
		}
	}
	/* Words: look them up. */
	int at = snprintf(out, size, WEB_SEARCH "?q=");
	if (at > 0 && (size_t)at < size) web_url_escape(t, out + at, size - at);
}
