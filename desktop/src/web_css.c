/*
 * web_css.c - reading style sheets and matching their rules (web_css.h).
 *
 * A sheet is read once into rules of compound selectors and the few
 * declarations Expedition can show. Each rule is filed under the most
 * particular part of its last compound (an id, a class or an element
 * name), so that an element is tested only against the rules that could
 * be about it. Integer arithmetic only: a 68LC040 or a Duo has no FPU.
 * Every sheet is untrusted: lengths, nesting and work are bounded.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "gfx.h"
#include "web.h"
#include "web_css.h"

/* A part of a compound beyond its element name, id and classes: an
 * attribute, a place among siblings, or what :not() and :is() hold. */
enum { X_ATTR, X_NTH, X_TAG, X_ID, X_CLASS, X_LINK, X_NEVER, X_ALWAYS };
enum { R_REQ, R_NOT, R_ANY };
enum { ATTR_HAS = 1, ATTR_EQ, ATTR_PRE, ATTR_SUF, ATTR_SUB, ATTR_DASH, ATTR_WORD };
typedef struct {
	uint8_t kind, role, op, group;
	uint32_t a, b;		/* X_ATTR: the name's hash, and the value's hash (ATTR_EQ) or the value in str; X_NTH: a and b of an+b */
} CssX;

typedef struct {
	uint32_t id, cls[3];
	uint32_t x;		/* its first CssX */
	uint16_t tag;
	uint8_t ncls, comb, link, nx;
} CssComp;

enum { COMB_DESC = 1, COMB_CHILD, COMB_ADJ, COMB_SIB };

typedef struct {
	uint32_t comp, decl, spec;
	uint16_t ndecl;
	int16_t min_w, max_w;	/* @media: the window's width must lie between, or -1 */
	uint8_t ncomp, root;	/* root: :root, html, body or * alone (their var()s count everywhere) */
} CssRule;

typedef struct { uint32_t key, rule; } CssKey;

enum { F_IMP = 1, F_BGSHORT = 2 };
typedef struct {
	uint8_t prop, flags;
	int16_t v;
	uint32_t raw;		/* a value with var() in it, to resolve when used */
	uint32_t name;		/* CP_VAR: the hash of --name */
} CssDecl;

enum { IMPORTS = 8, VALUE = 400, MAX_COMP = 8, NEST = 8 };
/* Compounds tested against elements: at most this many for one element,
 * for all the rules about it, and for a whole page. Past the page's share
 * only rules of one compound are tried (they cost one test each, and most
 * of what hides things is such a rule); past twice that, none. A test of
 * [a*=b] or [a~=b] counts for more, by the text it has to go through. */
enum { MATCH_ELEMENT = 20000 };
#define MATCH_PAGE 4000000L

/* What encloses an element, as a filter: a bit or two for each tag, id
 * and class among them. A rule that asks for an enclosing element whose
 * tag, id or class is in none of them is turned down by this alone, and
 * most rules that do not apply are of that kind. */
enum { FILTER_WORDS = 16 };
typedef struct { uint32_t w[FILTER_WORDS]; } Filter;

static inline void filter_add(Filter *f, uint32_t h)
{
	h *= 0x9e3779b1u;
	f->w[h >> 28] |= 1u << (h >> 23 & 31);
	f->w[h >> 9 & 15] |= 1u << (h >> 4 & 31);
}

static inline int filter_has(const Filter *f, uint32_t h)
{
	h *= 0x9e3779b1u;
	return (f->w[h >> 28] >> (h >> 23 & 31) & 1) && (f->w[h >> 9 & 15] >> (h >> 4 & 31) & 1);
}

/* Tags, ids and classes are hashed apart: a tag's number is small. */
#define F_TAG(t) ((uint32_t)(t) + 0x51ed270bu)
#define F_ID(i) ((uint32_t)(i) ^ 0x2545f491u)

struct CssSheet {
	char *url;
	char *str;
	size_t str_n, str_cap;
	CssComp *comp;
	int n_comp, cap_comp;
	CssX *x;
	int n_x, cap_x;
	CssRule *rule;
	int n_rule, cap_rule;
	CssDecl *decl;
	int n_decl, cap_decl;
	CssKey *key;
	uint32_t imp[IMPORTS];
	int n_imp;
	long bytes, max;
	int failed, full;
};

/* --------------------------------------------------------------- basics */

uint32_t css_hash(const char *s, size_t n)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)s[i]) * 16777619u;
	return h ? h : 1;
}

uint32_t css_hash_lower(const char *s, size_t n)
{
	uint32_t h = 2166136261u;
	for (size_t i = 0; i < n; i++) h = (h ^ (unsigned char)tolower((unsigned char)s[i])) * 16777619u;
	return h ? h : 1;
}

static int grow_(CssSheet *s, void *arr, int *cap, int n, size_t size)
{
	if (n < *cap) return 1;
	int nc = *cap ? *cap * 2 : 64;
	long more = (long)(nc - *cap) * (long)size;
	void *p;
	memcpy(&p, arr, sizeof p);
	if (s->full || s->bytes + more > s->max || !(p = realloc(p, (size_t)nc * size))) {
		s->full = 1;
		return 0;
	}
	memcpy(arr, &p, sizeof p);
	s->bytes += more;
	*cap = nc;
	return 1;
}
#define GROW(s, arr, n, cap) grow_(s, &(arr), &(cap), n, sizeof *(arr))

static uint32_t str_add(CssSheet *s, const char *t, size_t n)
{
	if (s->str_n + n + 1 > s->str_cap) {
		size_t nc = s->str_cap ? s->str_cap * 2 : 1024;
		while (nc < s->str_n + n + 1) nc *= 2;
		char *p;
		if (s->full || s->bytes + (long)(nc - s->str_cap) > s->max || !(p = realloc(s->str, nc))) {
			s->full = 1;
			return 0;
		}
		s->bytes += (long)(nc - s->str_cap);
		s->str = p;
		s->str_cap = nc;
	}
	uint32_t at = (uint32_t)s->str_n;
	memcpy(s->str + at, t, n);
	s->str[at + n] = 0;
	s->str_n += n + 1;
	return at;
}

static CssSheet *sheet_new(const char *url, long max)
{
	CssSheet *s = calloc(1, sizeof *s);
	if (!s) return NULL;
	s->url = strdup(url ? url : "");
	s->max = max < 8192 ? 8192 : max;
	s->bytes = (long)sizeof *s + (long)strlen(s->url);
	str_add(s, "", 0);	/* offset 0: none */
	return s;
}

void css_free(CssSheet *s)
{
	if (!s) return;
	free(s->url);
	free(s->str);
	free(s->comp);
	free(s->x);
	free(s->rule);
	free(s->decl);
	free(s->key);
	free(s);
}

CssSheet *css_failed(const char *url)
{
	CssSheet *s = sheet_new(url, 0);
	if (s) s->failed = 1;
	return s;
}

const char *css_url(const CssSheet *s) { return s->url; }
long css_bytes(const CssSheet *s) { return s->bytes; }
int css_rules(const CssSheet *s) { return s->n_rule; }
int css_is_failed(const CssSheet *s) { return s->failed; }
int css_imports(const CssSheet *s) { return s->n_imp; }
const char *css_import(const CssSheet *s, int i) { return i >= 0 && i < s->n_imp ? s->str + s->imp[i] : ""; }

static int is_ident(int c) { return isalnum(c) || c == '-' || c == '_' || c >= 0x80 || c == '\\'; }

/* Comments, blanks, and the <!-- --> of sheets in old pages. */
static const char *skip(const char *p, const char *end)
{
	for (;;) {
		while (p < end && isspace((unsigned char)*p)) p++;
		if (end - p >= 2 && p[0] == '/' && p[1] == '*') {
			const char *e = p + 2;
			while (end - e >= 2 && !(e[0] == '*' && e[1] == '/')) e++;
			p = end - e >= 2 ? e + 2 : end;
		} else if (end - p >= 4 && !memcmp(p, "<!--", 4)) p += 4;
		else if (end - p >= 3 && !memcmp(p, "-->", 3)) p += 3;
		else return p;
	}
}

/* Past a string that starts at p (a quote). */
static const char *past_string(const char *p, const char *end)
{
	char q = *p++;
	while (p < end && *p != q && *p != '\n') p += *p == '\\' && p + 1 < end ? 2 : 1;
	return p < end ? p + 1 : end;
}

/* The first of `stop` outside strings, comments and brackets. */
static const char *scan_to(const char *p, const char *end, const char *stop)
{
	int depth = 0;
	while (p < end) {
		char c = *p;
		if (c == '"' || c == '\'') {
			p = past_string(p, end);
			continue;
		}
		if (c == '/' && p + 1 < end && p[1] == '*') {
			p = skip(p, end);
			continue;
		}
		if (c == '\\') {
			p += 2;
			continue;
		}
		if (c == '(' || c == '[') depth++;
		else if ((c == ')' || c == ']') && depth) depth--;
		else if (!depth && strchr(stop, c)) return p;
		p++;
	}
	return end;
}

/* The } that closes the block whose { is just before p. */
static const char *block_end(const char *p, const char *end)
{
	int depth = 1;
	while (p < end) {
		char c = *p;
		if (c == '"' || c == '\'') {
			p = past_string(p, end);
			continue;
		}
		if (c == '/' && p + 1 < end && p[1] == '*') {
			p = skip(p, end);
			continue;
		}
		if (c == '\\') {
			p += 2;
			continue;
		}
		if (c == '{') depth++;
		else if (c == '}' && !--depth) return p;
		p++;
	}
	return end;
}

/* An identifier, its escapes undone, as UTF-8. */
static const char *ident(const char *p, const char *end, char *out, int size, int lower)
{
	int n = 0;
	while (p < end && is_ident((unsigned char)*p)) {
		unsigned c = (unsigned char)*p++;
		if (c == '\\') {
			if (p >= end) break;
			if (isxdigit((unsigned char)*p)) {
				unsigned u = 0;
				for (int k = 0; k < 6 && p < end && isxdigit((unsigned char)*p); k++, p++)
					u = u * 16 + (isdigit((unsigned char)*p) ? *p - '0' : (tolower((unsigned char)*p) - 'a' + 10));
				if (p < end && *p == ' ') p++;
				if (u < 0x80) c = u;
				else {
					if (n + 4 < size) {
						if (u < 0x800) {
							out[n++] = (char)(0xc0 | u >> 6);
						} else {
							if (u > 0xffff) u = 0xfffd;
							out[n++] = (char)(0xe0 | u >> 12);
							out[n++] = (char)(0x80 | (u >> 6 & 63));
						}
						out[n++] = (char)(0x80 | (u & 63));
					}
					continue;
				}
			} else c = (unsigned char)*p++;
		}
		if (n < size - 1) out[n++] = (char)(lower ? tolower((int)c) : (int)c);
	}
	out[n] = 0;
	return p;
}

/* -------------------------------------------------------------- values */

/* A number at *pp, times 100. Its size stops at 10000000, so that the
 * result fits a 32-bit long (m68k) with room for a difference of two. */
static int num100(const char **pp, long *out)
{
	const char *p = *pp;
	int neg = 0, digits = 0;
	long v = 0, frac = 0, scale = 100;
	if (*p == '+' || *p == '-') neg = *p++ == '-';
	while (isdigit((unsigned char)*p)) {
		v = v < 1000000 ? v * 10 + (*p - '0') : 10000000;
		p++;
		digits++;
	}
	if (*p == '.' && isdigit((unsigned char)p[1])) {
		p++;
		while (isdigit((unsigned char)*p)) {
			if (scale > 1) {
				scale /= 10;
				frac += (*p - '0') * scale;
			}
			p++;
			digits++;
		}
	}
	if (!digits) return 0;
	if ((*p | 32) == 'e' && (isdigit((unsigned char)p[1]) || p[1] == '-')) {
		/* 1e3: rare, and only ever big or small */
		p++;
		long ex = strtol(p, (char **)&p, 10);
		v = ex > 0 ? 10000000 : 0;
		frac = 0;
	}
	*out = (neg ? -1 : 1) * (v * 100 + frac);
	*pp = p;
	return 1;
}

enum { K_BAD = -1, K_ZERO, K_PX, K_EM, K_PCT, K_OTHER };

/* A length: *px is its size in pixels (an em being 16), or for K_EM and
 * K_PCT a percentage of what encloses it. */
static int length(const char *v, int *px)
{
	long n;
	const char *p = v;
	*px = 0;
	while (isspace((unsigned char)*p)) p++;
	if (!num100(&p, &n)) return K_BAD;
	/* Past 30000px in every unit (an em is 16px), as the result is
	 * clamped to: the products below then fit a 32-bit long. */
	if (n > 3000100) n = 3000100;
	if (n < -3000100) n = -3000100;
	char unit[8];
	int u = 0;
	while (isalpha((unsigned char)*p) && u < 7) unit[u++] = (char)tolower((unsigned char)*p++);
	unit[u] = 0;
	if (*p == '%') {
		*px = (int)(n / 100);
		return K_PCT;
	}
	if (!u) {
		*px = (int)(n / 100);
		return n ? K_OTHER : K_ZERO;
	}
	long r;
	if (!strcmp(unit, "px")) r = n;
	else if (!strcmp(unit, "em")) {
		*px = (int)n;	/* 1.5em: 150% */
		return K_EM;
	} else if (!strcmp(unit, "rem")) r = n * 16;
	else if (!strcmp(unit, "pt")) r = n * 4 / 3;
	else if (!strcmp(unit, "pc")) r = n * 16;
	else if (!strcmp(unit, "ex") || !strcmp(unit, "ch")) r = n * 8;
	else if (!strcmp(unit, "in")) r = n * 96;
	else if (!strcmp(unit, "cm")) r = n * 378 / 10;
	else if (!strcmp(unit, "mm")) r = n * 378 / 100;
	else return K_OTHER;
	r /= 100;
	*px = r > 30000 ? 30000 : r < -30000 ? -30000 : (int)r;
	return *px ? K_PX : K_ZERO;
}

static const struct { const char *name; uint8_t r, g, b; } names[] = {
	{ "aqua", 0, 255, 255 }, { "beige", 245, 245, 220 }, { "black", 0, 0, 0 }, { "blue", 0, 0, 255 },
	{ "brown", 165, 42, 42 }, { "crimson", 220, 20, 60 }, { "cyan", 0, 255, 255 }, { "darkblue", 0, 0, 139 },
	{ "darkgray", 169, 169, 169 }, { "darkgreen", 0, 100, 0 }, { "darkgrey", 169, 169, 169 },
	{ "darkred", 139, 0, 0 }, { "darkslategray", 47, 79, 79 }, { "dimgray", 105, 105, 105 },
	{ "dimgrey", 105, 105, 105 }, { "firebrick", 178, 34, 34 }, { "fuchsia", 255, 0, 255 },
	{ "gainsboro", 220, 220, 220 }, { "gold", 255, 215, 0 }, { "goldenrod", 218, 165, 32 },
	{ "gray", 128, 128, 128 }, { "green", 0, 128, 0 }, { "grey", 128, 128, 128 }, { "indigo", 75, 0, 130 },
	{ "ivory", 255, 255, 240 }, { "khaki", 240, 230, 140 }, { "lavender", 230, 230, 250 },
	{ "lightblue", 173, 216, 230 }, { "lightgray", 211, 211, 211 }, { "lightgreen", 144, 238, 144 },
	{ "lightgrey", 211, 211, 211 }, { "lightyellow", 255, 255, 224 }, { "lime", 0, 255, 0 },
	{ "linen", 250, 240, 230 }, { "magenta", 255, 0, 255 }, { "maroon", 128, 0, 0 }, { "navy", 0, 0, 128 },
	{ "olive", 128, 128, 0 }, { "orange", 255, 165, 0 }, { "orangered", 255, 69, 0 }, { "pink", 255, 192, 203 },
	{ "purple", 128, 0, 128 }, { "red", 255, 0, 0 }, { "royalblue", 65, 105, 225 },
	{ "seagreen", 46, 139, 87 }, { "silver", 192, 192, 192 }, { "skyblue", 135, 206, 235 },
	{ "slategray", 112, 128, 144 }, { "steelblue", 70, 130, 180 }, { "tan", 210, 180, 140 },
	{ "teal", 0, 128, 128 }, { "tomato", 255, 99, 71 }, { "violet", 238, 130, 238 }, { "wheat", 245, 222, 179 },
	{ "white", 255, 255, 255 }, { "whitesmoke", 245, 245, 245 }, { "yellow", 255, 255, 0 },
};

static int hexval(char c) { return isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10); }

/* Numbers in rgb() or hsl(): up to four, by commas, blanks or a slash. */
static int args(const char *p, long *v, int *pct)
{
	int n = 0;
	while (*p && *p != ')' && n < 4) {
		while (*p == ' ' || *p == ',' || *p == '/') p++;
		if (!num100(&p, &v[n])) {
			/* "none", or degrees written out: give up */
			return n;
		}
		pct[n] = *p == '%';
		while (*p && *p != ' ' && *p != ',' && *p != '/' && *p != ')') p++;
		n++;
	}
	return n;
}

static long clampl(long v, long lo, long hi) { return v < lo ? lo : v > hi ? hi : v; }
static int clamp255(long v) { return (int)clampl(v, 0, 255); }
/* An alpha of rgb() or hsl(): 0.5 or 50%. */
static int alpha(long x, int pct) { return pct ? (int)(clampl(x, 0, 10000) * 255 / 10000) : (int)(clampl(x, 0, 100) * 255 / 100); }

/* A colour: a palette entry, CSS_TRANSPARENT, or -2 if it is none. A
 * colour that shows through is mixed with white, as it is mostly seen. */
static int color(const char *v)
{
	int r, g, b, a = 255;
	while (isspace((unsigned char)*v)) v++;
	if (*v == '#') {
		size_t n = 0;
		while (isxdigit((unsigned char)v[1 + n])) n++;
		const char *h = v + 1;
		if (n == 3 || n == 4) {
			r = hexval(h[0]) * 17;
			g = hexval(h[1]) * 17;
			b = hexval(h[2]) * 17;
			if (n == 4) a = hexval(h[3]) * 17;
		} else if (n == 6 || n == 8) {
			r = hexval(h[0]) * 16 + hexval(h[1]);
			g = hexval(h[2]) * 16 + hexval(h[3]);
			b = hexval(h[4]) * 16 + hexval(h[5]);
			if (n == 8) a = hexval(h[6]) * 16 + hexval(h[7]);
		} else return -2;
	} else if (!strncasecmp(v, "rgb", 3)) {
		const char *p = strchr(v, '(');
		long x[4];
		int pct[4];
		if (!p || args(p + 1, x, pct) < 3) return -2;
		int c[3];
		for (int i = 0; i < 3; i++) c[i] = clamp255(pct[i] ? clampl(x[i], 0, 10000) * 255 / 10000 : x[i] / 100);
		r = c[0], g = c[1], b = c[2];
		if (args(p + 1, x, pct) == 4) a = alpha(x[3], pct[3]);
	} else if (!strncasecmp(v, "hsl", 3)) {
		const char *p = strchr(v, '(');
		long x[4];
		int pct[4];
		if (!p || args(p + 1, x, pct) < 3) return -2;
		long h = ((x[0] / 100) % 360 + 360) % 360, s = clampl(x[1] / 100, 0, 100), l = clampl(x[2] / 100, 0, 100);
		long L = l * 255 / 100, C = (255 - labs(2 * L - 255)) * s / 100;
		long X = C * (60 - labs(h % 120 - 60)) / 60, m = L - C / 2;
		long rr, gg, bb;
		switch (h / 60) {
		case 0: rr = C, gg = X, bb = 0; break;
		case 1: rr = X, gg = C, bb = 0; break;
		case 2: rr = 0, gg = C, bb = X; break;
		case 3: rr = 0, gg = X, bb = C; break;
		case 4: rr = X, gg = 0, bb = C; break;
		default: rr = C, gg = 0, bb = X;
		}
		r = clamp255(rr + m), g = clamp255(gg + m), b = clamp255(bb + m);
		if (args(p + 1, x, pct) == 4) a = alpha(x[3], pct[3]);
	} else {
		char w[24];
		int n = 0;
		while (isalpha((unsigned char)v[n]) && n < 23) {
			w[n] = (char)tolower((unsigned char)v[n]);
			n++;
		}
		w[n] = 0;
		if (!strcmp(w, "transparent")) return CSS_TRANSPARENT;
		int lo = 0, hi = (int)(sizeof names / sizeof names[0]) - 1, found = -1;
		while (lo <= hi) {
			int mid = (lo + hi) / 2, c = strcmp(w, names[mid].name);
			if (!c) {
				found = mid;
				break;
			}
			if (c < 0) hi = mid - 1;
			else lo = mid + 1;
		}
		if (found < 0) return -2;
		r = names[found].r, g = names[found].g, b = names[found].b;
	}
	if (a < 24) return CSS_TRANSPARENT;
	if (a < 255) {
		r = (r * a + 255 * (255 - a)) / 255;
		g = (g * a + 255 * (255 - a)) / 255;
		b = (b * a + 255 * (255 - a)) / 255;
	}
	return palette_nearest(r, g, b);
}

int css_color_attr(const char *text)
{
	char buf[16];
	size_t n = strlen(text);
	if (n == 6 && strspn(text, "0123456789abcdefABCDEF") == 6) {
		snprintf(buf, sizeof buf, "#%s", text);
		text = buf;
	}
	int c = color(text);
	return c < 0 ? -1 : c;
}

static int word_is(const char *v, const char *w) { return !strcasecmp(v, w); }

/* The words of a value, split at blanks outside brackets. */
static int words(char *v, char **w, int max)
{
	int n = 0;
	char *p = v;
	while (*p && n < max) {
		while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
		if (!*p) break;
		w[n++] = p;
		int depth = 0;
		while (*p && (depth || !(*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r'))) {
			if (*p == '(') depth++;
			else if (*p == ')' && depth) depth--;
			p++;
		}
		if (*p) *p++ = 0;
	}
	return n;
}

static int size_value(const char *v, int16_t *out)
{
	static const struct { const char *k; int16_t pct; } kw[] = {
		{ "xx-small", 60 }, { "x-small", 75 }, { "small", 89 }, { "medium", 100 }, { "large", 120 },
		{ "x-large", 150 }, { "xx-large", 200 }, { "xxx-large", 300 }, { "smaller", -83 }, { "larger", -120 }
	};
	for (unsigned i = 0; i < sizeof kw / sizeof kw[0]; i++)
		if (word_is(v, kw[i].k)) {
			*out = kw[i].pct;
			return 1;
		}
	int px, k = length(v, &px);
	switch (k) {
	case K_ZERO: *out = 0; return 1;
	case K_PX: *out = (int16_t)(px < 0 ? 0 : px > 160 ? 1000 : px * 100 / 16); return 1;
	case K_EM: case K_PCT:
		if (px <= 0) *out = 0;
		else *out = (int16_t)-(px > 1000 ? 1000 : px);
		return 1;
	}
	if (!strncasecmp(v, "calc(", 5) || !strncasecmp(v, "clamp(", 6) || !strncasecmp(v, "min(", 4) || !strncasecmp(v, "max(", 4)) {
		/* the first length in it is a fair guess */
		const char *p = v;
		while (*p && !isdigit((unsigned char)*p)) p++;
		if (*p) return size_value(p, out);
	}
	return 0;
}

/* The families pages ask for most, by the three that Expedition has.
 * Names not listed go by what they say of themselves (Fira Code, Noto
 * Serif, Source Sans Pro). */
static const struct { const char *name; uint8_t fam; } families[] = {
	{ "serif", FAM_SERIF }, { "ui-serif", FAM_SERIF }, { "times", FAM_SERIF }, { "times new roman", FAM_SERIF },
	{ "georgia", FAM_SERIF }, { "garamond", FAM_SERIF }, { "palatino", FAM_SERIF }, { "palatino linotype", FAM_SERIF },
	{ "book antiqua", FAM_SERIF }, { "cambria", FAM_SERIF }, { "baskerville", FAM_SERIF }, { "new york", FAM_SERIF },
	{ "charter", FAM_SERIF }, { "constantia", FAM_SERIF }, { "didot", FAM_SERIF }, { "bodoni", FAM_SERIF },
	{ "tinos", FAM_SERIF }, { "merriweather", FAM_SERIF }, { "lora", FAM_SERIF },
	{ "monospace", FAM_MONO }, { "ui-monospace", FAM_MONO }, { "courier", FAM_MONO }, { "courier new", FAM_MONO },
	{ "consolas", FAM_MONO }, { "menlo", FAM_MONO }, { "monaco", FAM_MONO }, { "lucida console", FAM_MONO },
	{ "andale mono", FAM_MONO }, { "sfmono-regular", FAM_MONO }, { "cousine", FAM_MONO }, { "inconsolata", FAM_MONO },
	{ "sans-serif", FAM_SANS }, { "ui-sans-serif", FAM_SANS }, { "system-ui", FAM_SANS }, { "-apple-system", FAM_SANS },
	{ "blinkmacsystemfont", FAM_SANS }, { "arial", FAM_SANS }, { "helvetica", FAM_SANS }, { "helvetica neue", FAM_SANS },
	{ "verdana", FAM_SANS }, { "tahoma", FAM_SANS }, { "geneva", FAM_SANS }, { "chicago", FAM_SANS },
	{ "lucida grande", FAM_SANS }, { "segoe ui", FAM_SANS }, { "roboto", FAM_SANS }, { "calibri", FAM_SANS },
	{ "trebuchet ms", FAM_SANS }, { "arimo", FAM_SANS }, { "inter", FAM_SANS }, { "lato", FAM_SANS },
	{ "futura", FAM_SANS }, { "frutiger", FAM_SANS }, { "ubuntu", FAM_SANS }, { "cantarell", FAM_SANS },
};

int css_family(const char *list)
{
	const char *p = list;
	while (*p) {
		char name[48];
		int n = 0;
		while (*p == ' ' || *p == '"' || *p == '\'') p++;
		while (*p && *p != ',') {
			if (*p != '"' && *p != '\'' && n < (int)sizeof name - 1) name[n++] = (char)tolower((unsigned char)*p);
			p++;
		}
		while (n && name[n - 1] == ' ') n--;
		name[n] = 0;
		if (*p == ',') p++;
		if (!n) continue;
		for (unsigned i = 0; i < sizeof families / sizeof families[0]; i++)
			if (!strcmp(name, families[i].name)) return families[i].fam;
		if (strstr(name, "mono") || strstr(name, "code") || strstr(name, "courier") || strstr(name, "typewriter"))
			return FAM_MONO;
		if (strstr(name, "sans")) return FAM_SANS;
		if (strstr(name, "serif")) return FAM_SERIF;
	}
	return -1;
}

static int display_value(const char *v, int16_t *out)
{
	char w[24];
	int n = 0;
	while (v[n] && v[n] != ' ' && n < 23) {
		w[n] = (char)tolower((unsigned char)v[n]);
		n++;
	}
	w[n] = 0;
	if (!strcmp(w, "none")) *out = D_NONE;
	else if (!strcmp(w, "list-item")) *out = D_LIST;
	else if (!strncmp(w, "inline", 6) || !strcmp(w, "contents") || !strcmp(w, "ruby")) *out = D_INLINE;
	else if (!strcmp(w, "block") || !strcmp(w, "flex") || !strcmp(w, "grid") || !strncmp(w, "table", 5) ||
		 !strcmp(w, "flow-root") || !strcmp(w, "-webkit-box") || !strcmp(w, "-ms-flexbox") || !strcmp(w, "-webkit-flex"))
		*out = D_BLOCK;
	else return 0;
	return 1;
}

/* A property with one value, as `prop` reads it. 1 if it was understood. */
static int single(int prop, const char *v, int16_t *out)
{
	int px, k, c;
	switch (prop) {
	case CP_DISPLAY: return display_value(v, out);
	case CP_VIS:
		if (word_is(v, "hidden") || word_is(v, "collapse")) *out = 1;
		else if (word_is(v, "visible")) *out = 0;
		else return 0;
		return 1;
	case CP_COLOR: case CP_BG:
		c = color(v);
		if (c == -2) return 0;
		*out = (int16_t)c;
		return 1;
	case CP_WEIGHT:
		if (word_is(v, "bold") || word_is(v, "bolder")) *out = 1;
		else if (word_is(v, "normal") || word_is(v, "lighter")) *out = 0;
		else if (isdigit((unsigned char)v[0])) *out = atoi(v) >= 600;
		else return 0;
		return 1;
	case CP_SLANT:
		if (!strncasecmp(v, "italic", 6) || !strncasecmp(v, "oblique", 7)) *out = 1;
		else if (word_is(v, "normal")) *out = 0;
		else return 0;
		return 1;
	case CP_SIZE: return size_value(v, out);
	case CP_FAMILY:
		if ((c = css_family(v)) < 0) return 0;
		*out = (int16_t)c;
		return 1;
	case CP_ALIGN:
		if (word_is(v, "center") || word_is(v, "-webkit-center") || word_is(v, "-moz-center")) *out = A_CENTER;
		else if (word_is(v, "right") || word_is(v, "end") || word_is(v, "-webkit-right")) *out = A_RIGHT;
		else if (word_is(v, "left") || word_is(v, "start") || word_is(v, "justify") || word_is(v, "-webkit-left")) *out = A_LEFT;
		else return 0;
		return 1;
	case CP_WHITE:
		if (word_is(v, "pre") || word_is(v, "pre-wrap") || word_is(v, "break-spaces") || word_is(v, "preserve")) *out = 1;
		else if (word_is(v, "normal") || word_is(v, "nowrap") || word_is(v, "pre-line") || word_is(v, "collapse")) *out = 0;
		else return 0;
		return 1;
	case CP_TRANSFORM:
		if (word_is(v, "uppercase")) *out = 1;
		else if (word_is(v, "lowercase")) *out = 2;
		else if (word_is(v, "none") || word_is(v, "capitalize")) *out = 0;
		else return 0;
		return 1;
	case CP_POS:
		if (word_is(v, "absolute") || word_is(v, "fixed")) *out = 1;
		else if (word_is(v, "static") || word_is(v, "relative") || word_is(v, "sticky") || word_is(v, "-webkit-sticky")) *out = 0;
		else return 0;
		return 1;
	case CP_TINY_W: case CP_TINY_H:
		k = length(v, &px);
		if (k == K_BAD) {
			if (word_is(v, "auto") || word_is(v, "none") || !strncasecmp(v, "fit-content", 11) || !strncasecmp(v, "max-content", 11) ||
			    !strncasecmp(v, "min-content", 11) || !strncasecmp(v, "calc(", 5)) {
				*out = 0;
				return 1;
			}
			return 0;
		}
		*out = k == K_ZERO || (k == K_PX && px <= 1);
		return 1;
	case CP_OVERFLOW:
		if (!strncasecmp(v, "hidden", 6) || !strncasecmp(v, "clip", 4)) *out = 1;
		else *out = 0;
		return 1;
	case CP_OFF: case CP_INDENT_OFF:
		k = length(v, &px);
		if (k == K_BAD) {
			*out = 0;
			return word_is(v, "auto");
		}
		*out = (k == K_PX || k == K_EM) && (k == K_EM ? px <= -6000 : px <= -999);
		return 1;
	case CP_MARGIN: case CP_PADDING:
		k = length(v, &px);
		if (k == K_EM) px = px * 16 / 100;
		else if (k == K_PCT || k == K_OTHER) px = 0;
		else if (k == K_BAD) {
			if (!word_is(v, "auto")) return 0;
			px = 0;
		}
		*out = (int16_t)(px > 400 ? 400 : px < -400 ? -400 : px);
		return 1;
	}
	return 0;
}

/* background: the colour among its words, if there is one. */
static int bg_short(const char *v, int16_t *out)
{
	char buf[VALUE];
	char *w[12];
	snprintf(buf, sizeof buf, "%s", v);
	int n = words(buf, w, 12);
	for (int i = 0; i < n; i++) {
		int c = color(w[i]);
		if (c != -2) {
			*out = (int16_t)c;
			return 1;
		}
	}
	if (n == 1 && word_is(w[0], "none")) {
		*out = CSS_TRANSPARENT;
		return 1;
	}
	return 0;
}

/* ---------------------------------------------------------------- reading */

typedef struct {
	CssSheet *s;		/* NULL for a style attribute */
	const CssCascade *c;	/* for var() in a style attribute */
	int min_w, max_w;
	int nest;
} Rd;

typedef struct {
	CssDecl d[24];
	int n;
} Decls;

static void add_decl(Decls *D, int prop, int16_t v, int flags)
{
	if (D->n >= (int)(sizeof D->d / sizeof D->d[0])) return;
	CssDecl *d = &D->d[D->n++];
	memset(d, 0, sizeof *d);
	d->prop = (uint8_t)prop;
	d->v = v;
	d->flags = (uint8_t)flags;
}

static int resolve(const CssCascade *c, const char *in, char *out, size_t size);

static const struct { const char *name; uint8_t prop; } props[] = {
	{ "clip", CP_CLIP }, { "clip-path", CP_CLIP }, { "color", CP_COLOR }, { "display", CP_DISPLAY },
	{ "font-family", CP_FAMILY }, { "font-size", CP_SIZE }, { "font-style", CP_SLANT }, { "font-weight", CP_WEIGHT }, { "height", CP_TINY_H },
	{ "left", CP_OFF }, { "list-style-type", CP_LIST }, { "margin-inline-start", CP_MARGIN },
	{ "margin-left", CP_MARGIN }, { "max-height", CP_TINY_H }, { "overflow", CP_OVERFLOW },
	{ "overflow-y", CP_OVERFLOW }, { "padding-inline-start", CP_PADDING }, { "padding-left", CP_PADDING },
	{ "position", CP_POS }, { "text-align", CP_ALIGN }, { "text-decoration", CP_DECO },
	{ "text-decoration-line", CP_DECO }, { "text-indent", CP_INDENT_OFF }, { "text-transform", CP_TRANSFORM },
	{ "top", CP_OFF }, { "visibility", CP_VIS }, { "white-space", CP_WHITE }, { "white-space-collapse", CP_WHITE },
	{ "width", CP_TINY_W },
};

/* One declaration, name: value. */
static void declaration(Rd *R, const char *name, char *v, int imp, Decls *D)
{
	int flags = imp ? F_IMP : 0, at = D->n;
	int16_t x;
	if (name[0] == '-' && name[1] == '-') {
		if (!R->s) return;
		add_decl(D, CP_VAR, 0, 0);
		if (D->n > at) {
			D->d[at].prop = CP_VAR;
			D->d[at].name = css_hash(name, strlen(name));
			D->d[at].raw = str_add(R->s, v, strlen(v));
			if (!D->d[at].raw && v[0]) D->n--;
		}
		return;
	}
	if (word_is(v, "inherit") || word_is(v, "initial") || word_is(v, "unset") || word_is(v, "revert") ||
	    word_is(v, "revert-layer") || word_is(v, "currentcolor")) return;
	if (strstr(v, "var(")) {
		char buf[VALUE];
		if (!R->s) {
			/* a style attribute: the cascade is known now */
			if (R->c && resolve(R->c, v, buf, sizeof buf)) declaration(R, name, buf, imp, D);
			return;
		}
		int prop = -1;
		if (!strcmp(name, "background")) prop = CP_BG, flags |= F_BGSHORT;
		else if (!strcmp(name, "background-color")) prop = CP_BG;
		else
			for (unsigned i = 0; i < sizeof props / sizeof props[0]; i++)
				if (!strcmp(name, props[i].name)) prop = props[i].prop;
		if (prop < 0 || prop == CP_DECO || prop == CP_LIST || prop == CP_CLIP) return;
		add_decl(D, prop, 0, flags);
		if (D->n > at && !(D->d[at].raw = str_add(R->s, v, strlen(v)))) D->n--;
		return;
	}
	char buf[VALUE];
	char *w[12];
	int n;
	if (!strcmp(name, "background-color")) {
		if (single(CP_BG, v, &x)) add_decl(D, CP_BG, x, flags);
		return;
	}
	if (!strcmp(name, "background")) {
		if (bg_short(v, &x)) add_decl(D, CP_BG, x, flags);
		return;
	}
	if (!strcmp(name, "font")) {
		snprintf(buf, sizeof buf, "%s", v);
		n = words(buf, w, 12);
		int weight = 0, slant = 0, sized = 0, i;
		for (i = 0; i < n && !sized; i++) {
			char *slash = strchr(w[i], '/');
			if (slash) *slash = 0;
			if (word_is(w[i], "italic") || word_is(w[i], "oblique")) slant = 1;
			else if (word_is(w[i], "bold") || word_is(w[i], "bolder") || (isdigit((unsigned char)w[i][0]) && !w[i][3] && atoi(w[i]) >= 600 && !strchr(w[i], 'p')))
				weight = 1;
			else if (size_value(w[i], &x)) sized = 1;
		}
		if (!sized) return;
		add_decl(D, CP_SIZE, x, flags);
		add_decl(D, CP_WEIGHT, (int16_t)weight, flags);
		add_decl(D, CP_SLANT, (int16_t)slant, flags);
		/* The families come last, after the size and its line height
		 * (12px/1.5, 12px /1.5, 12px / 1.5), at the same place in v as
		 * in buf. One that Expedition does not know is its own font. */
		if (i < n && w[i][0] == '/') i += w[i][1] ? 1 : 2;
		if (i < n) {
			int fam = css_family(v + (w[i] - buf));
			add_decl(D, CP_FAMILY, (int16_t)(fam < 0 ? FAM_SANS : fam), flags);
		}
		return;
	}
	if (!strcmp(name, "margin") || !strcmp(name, "padding") || !strcmp(name, "margin-inline") || !strcmp(name, "padding-inline")) {
		snprintf(buf, sizeof buf, "%s", v);
		n = words(buf, w, 4);
		if (!n) return;
		int inl = strchr(name, '-') != NULL;
		const char *left = inl ? w[0] : n == 4 ? w[3] : n >= 2 ? w[1] : w[0];
		int prop = name[0] == 'm' ? CP_MARGIN : CP_PADDING;
		if (single(prop, left, &x)) add_decl(D, prop, x, flags);
		return;
	}
	if (!strcmp(name, "list-style") || !strcmp(name, "list-style-type")) {
		snprintf(buf, sizeof buf, "%s", v);
		n = words(buf, w, 4);
		int none = 0;
		for (int i = 0; i < n; i++) none |= word_is(w[i], "none");
		if (n) add_decl(D, CP_LIST, (int16_t)none, flags);
		return;
	}
	if (!strcmp(name, "text-decoration") || !strcmp(name, "text-decoration-line")) {
		snprintf(buf, sizeof buf, "%s", v);
		n = words(buf, w, 6);
		int deco = 0, known = 0;
		for (int i = 0; i < n; i++) {
			if (word_is(w[i], "underline")) deco |= DECO_UNDER, known = 1;
			else if (word_is(w[i], "line-through")) deco |= DECO_STRIKE, known = 1;
			else if (word_is(w[i], "none")) known = 1;
		}
		if (known) add_decl(D, CP_DECO, (int16_t)deco, flags);
		return;
	}
	if (!strcmp(name, "clip") || !strcmp(name, "clip-path")) {
		int hide = 0;
		if (!strncasecmp(v, "rect(", 5)) {
			/* rect(0 0 0 0), rect(1px, 1px, 1px, 1px): nothing shows */
			long a[4];
			int pct[4];
			char b2[VALUE];
			snprintf(b2, sizeof b2, "%s", v + 5);
			for (char *p = b2; *p; p++)
				if (isalpha((unsigned char)*p)) *p = ' ';
			hide = args(b2, a, pct) == 4 && labs(a[0] - a[2]) <= 100 && labs(a[1] - a[3]) <= 100;
		} else if (!strncasecmp(v, "inset(", 6)) hide = atoi(v + 6) >= 50;
		else if (!strncasecmp(v, "circle(0", 8) || !strncasecmp(v, "polygon(0 0, 0 0", 16) || !strncasecmp(v, "polygon(0px 0px, 0px 0px", 24)) hide = 1;
		else if (!word_is(v, "none") && !word_is(v, "auto")) return;
		add_decl(D, CP_CLIP, (int16_t)hide, flags);
		return;
	}
	for (unsigned i = 0; i < sizeof props / sizeof props[0]; i++)
		if (!strcmp(name, props[i].name)) {
			if (single(props[i].prop, v, &x)) add_decl(D, props[i].prop, x, flags);
			return;
		}
}

/* The declarations of a block, [p, end). */
static void declarations(Rd *R, const char *p, const char *end, Decls *D)
{
	while (p < end) {
		p = skip(p, end);
		if (p >= end) break;
		if (*p == ';') {
			p++;
			continue;
		}
		const char *e = scan_to(p, end, ";{}");
		if (e < end && *e == '{') {
			/* a rule nested in this one (&:hover {...}): not for us */
			const char *b = block_end(e + 1, end);
			p = b < end ? b + 1 : end;
			continue;
		}
		const char *colon = scan_to(p, e, ":");
		if (colon >= e) {
			p = e < end ? e + 1 : end;
			continue;
		}
		char name[64], val[VALUE];
		int nn = 0, custom = colon - p >= 2 && p[0] == '-' && p[1] == '-';
		for (const char *q = p; q < colon && nn < 63; q++)
			if (!isspace((unsigned char)*q)) name[nn++] = custom ? *q : (char)tolower((unsigned char)*q);
		name[nn] = 0;
		/* the value, without comments, blanks at its ends or !important */
		int vn = 0;
		const char *q = colon + 1;
		while (q < e) {
			if (*q == '/' && q + 1 < e && q[1] == '*') {
				const char *z = skip(q, e);
				q = z > q ? z : q + 1;
				if (vn && vn < VALUE - 1 && val[vn - 1] != ' ') val[vn++] = ' ';
				continue;
			}
			if (vn < VALUE - 1) val[vn++] = (char)(*q == '\n' || *q == '\t' || *q == '\r' ? ' ' : *q);
			q++;
		}
		val[vn] = 0;
		char *v = val;
		while (*v == ' ') v++;
		vn = (int)strlen(v);
		while (vn && v[vn - 1] == ' ') v[--vn] = 0;
		int imp = 0;
		char *bang = strrchr(v, '!');
		if (bang && !strncasecmp(bang + 1 + strspn(bang + 1, " "), "important", 9)) {
			imp = 1;
			*bang = 0;
			vn = (int)strlen(v);
			while (vn && v[vn - 1] == ' ') v[--vn] = 0;
		}
		if (nn && (vn || custom)) declaration(R, name, v, imp, D);
		p = e < end ? e + 1 : end;
	}
}

/* The attribute test between [ and ] (p to e). */
static int attr_sel(CssSheet *s, const char *p, const char *e, CssX *x)
{
	char name[128], val[128];
	memset(x, 0, sizeof *x);
	p = skip(p, e);
	p = ident(p, e, name, sizeof name, 1);
	if (!name[0]) return 0;
	p = skip(p, e);
	x->kind = X_ATTR;
	x->a = css_hash_lower(name, strlen(name));
	if (p >= e) {
		x->op = ATTR_HAS;
		return 1;
	}
	switch (*p) {
	case '=': x->op = ATTR_EQ; break;
	case '^': x->op = ATTR_PRE; break;
	case '$': x->op = ATTR_SUF; break;
	case '*': x->op = ATTR_SUB; break;
	case '|': x->op = ATTR_DASH; break;
	case '~': x->op = ATTR_WORD; break;
	default: return 0;
	}
	if (*p != '=') p++;
	if (p >= e || *p != '=') return 0;
	p = skip(p + 1, e);
	int vn = 0;
	if (p < e && (*p == '"' || *p == '\'')) {
		char q = *p++;
		while (p < e && *p != q && vn < 127) val[vn++] = (char)tolower((unsigned char)*p++);
	} else
		while (p < e && !isspace((unsigned char)*p) && vn < 127) val[vn++] = (char)tolower((unsigned char)*p++);
	val[vn] = 0;
	if (x->op == ATTR_WORD && !strcmp(name, "class")) {
		x->kind = X_CLASS;
		x->a = css_hash(val, (size_t)vn);
		return 1;
	}
	if (x->op == ATTR_EQ) x->b = css_hash(val, (size_t)vn);
	else if (!vn) x->kind = X_NEVER;	/* [a^=""] matches nothing */
	else if (!(x->b = str_add(s, val, (size_t)vn))) return 0;
	return 1;
}

/* A number of an+b, kept within 32 bits whatever the size of a long. */
static int nth_num(const char *q, char **z)
{
	long v = strtol(q, z, 10);
	return (int)clampl(v, -2147483647L, 2147483647L);
}

/* an+b: odd, even, 3, 2n+1, -n+3 */
static int nth(const char *p, const char *e, int *a, int *b)
{
	char t[32];
	int n = 0;
	for (; p < e && n < 31; p++)
		if (!isspace((unsigned char)*p)) t[n++] = (char)tolower((unsigned char)*p);
	t[n] = 0;
	if (!strcmp(t, "odd")) return *a = 2, *b = 1, 1;
	if (!strcmp(t, "even")) return *a = 2, *b = 0, 1;
	if (strstr(t, "of")) return 0;
	char *q = t, *z;
	char *nn = strchr(t, 'n');
	if (!nn) {
		*a = 0;
		*b = nth_num(t, &z);
		return !*z && z != t;
	}
	if (q == nn) *a = 1;
	else if (nn - q == 1 && (*q == '+' || *q == '-')) *a = *q == '-' ? -1 : 1;
	else {
		*a = nth_num(q, &z);
		if (z != nn) return 0;
	}
	q = nn + 1;
	*b = *q ? nth_num(q, &z) : 0;
	return !*q || !*z;
}

/* A simple selector inside :not() or :is(): an element name, #id,
 * .class, [attribute], or a pseudo-class Expedition knows. */
static int simple(CssSheet *s, const char *p, const char *e, CssX *x, uint32_t *spec)
{
	char name[128];
	memset(x, 0, sizeof *x);
	p = skip(p, e);
	while (e > p && isspace((unsigned char)e[-1])) e--;
	if (p >= e) return 0;
	const char *q;
	if (*p == '.' || *p == '#') {
		q = ident(p + 1, e, name, sizeof name, 0);
		x->kind = *p == '.' ? X_CLASS : X_ID;
		x->a = css_hash(name, strlen(name));
		*spec += *p == '#' ? 1 << 16 : 1 << 8;
	} else if (*p == '[') {
		q = scan_to(p + 1, e, "]");
		if (q >= e || !attr_sel(s, p + 1, q, x)) return 0;
		q++;
		*spec += 1 << 8;
	} else if (*p == ':') {
		q = ident(p + 1, e, name, sizeof name, 1);
		*spec += 1 << 8;
		if (!strcmp(name, "first-child")) x->kind = X_NTH, x->a = 0, x->b = 1;
		else if (!strcmp(name, "link") || !strcmp(name, "any-link")) x->kind = X_LINK;
		else if (!strcmp(name, "hover") || !strcmp(name, "focus") || !strcmp(name, "active") || !strcmp(name, "visited") ||
			 !strcmp(name, "focus-visible") || !strcmp(name, "focus-within") || !strcmp(name, "target") ||
			 !strcmp(name, "checked") || !strcmp(name, "disabled") || !strcmp(name, "placeholder-shown"))
			x->kind = X_NEVER;
		else if (!strcmp(name, "enabled")) x->kind = X_ALWAYS;
		else return 0;
	} else if (*p == '*') {
		q = p + 1;
		x->kind = X_ALWAYS;
	} else if (is_ident((unsigned char)*p)) {
		q = ident(p, e, name, sizeof name, 1);
		x->kind = X_TAG;
		x->a = (uint32_t)web_tag_id(name);
		*spec += 1;
	} else return 0;
	return skip(q, e) >= e;
}

/* One selector (no commas): its compounds, last first, and the parts they
 * have beyond names, ids and classes. 0 if Expedition cannot test it. */
static int selector(CssSheet *s, const char *p, const char *end, CssComp *out, int *nout, CssX *xs, int *nxs, uint32_t *spec)
{
	CssComp L[MAX_COMP];
	uint8_t rel[MAX_COMP];
	int n = 0, nx = 0, groups = 0;
	uint32_t sp = 0;
	char name[128];
	p = skip(p, end);
	while (p < end) {
		if (n == MAX_COMP) return 0;
		CssComp *k = &L[n];
		memset(k, 0, sizeof *k);
		k->x = (uint32_t)nx;
		int any = 0;
		while (p < end) {
			char c = *p;
			if (c == '*') {
				p++;
				any = 1;
				if (p < end && *p == '|') return 0;
			} else if (is_ident((unsigned char)c) && !any && !k->tag) {
				p = ident(p, end, name, sizeof name, 1);
				if (p < end && *p == '|') return 0;
				k->tag = (uint16_t)web_tag_id(name);
				sp += 1;
				any = 1;
			} else if (c == '.' || c == '#') {
				p = ident(p + 1, end, name, sizeof name, 0);
				if (!name[0]) return 0;
				uint32_t h = css_hash(name, strlen(name));
				if (c == '#') {
					if (k->id && k->id != h) return 0;
					k->id = h;
					sp += 1 << 16;
				} else if (k->ncls < 3) {
					k->cls[k->ncls++] = h;
					sp += 1 << 8;
				} else {
					if (nx == 32) return 0;
					xs[nx++] = (CssX){ .kind = X_CLASS, .a = h };
					sp += 1 << 8;
				}
				any = 1;
			} else if (c == '[') {
				const char *e = scan_to(p + 1, end, "]");
				if (e >= end || nx == 32 || !attr_sel(s, p + 1, e, &xs[nx])) return 0;
				nx++;
				sp += 1 << 8;
				p = e + 1;
				any = 1;
			} else if (c == ':') {
				if (p + 1 < end && p[1] == ':') return 0;	/* ::before and the like */
				p = ident(p + 1, end, name, sizeof name, 1);
				any = 1;
				const char *arg = NULL, *arg_end = NULL;
				if (p < end && *p == '(') {
					arg = p + 1;
					arg_end = scan_to(arg, end, ")");
					if (arg_end >= end) return 0;
					p = arg_end + 1;
				}
				if (!arg && (!strcmp(name, "link") || !strcmp(name, "any-link"))) {
					k->link = 1;
					sp += 1 << 8;
				} else if (!arg && !strcmp(name, "root")) {
					k->tag = (uint16_t)web_tag_id("html");
					sp += 1 << 8;
				} else if (!arg && !strcmp(name, "first-child")) {
					if (nx == 32) return 0;
					xs[nx++] = (CssX){ .kind = X_NTH, .a = 0, .b = 1 };
					sp += 1 << 8;
				} else if (arg && !strcmp(name, "nth-child")) {
					int a, b;
					if (nx == 32 || !nth(arg, arg_end, &a, &b)) return 0;
					xs[nx++] = (CssX){ .kind = X_NTH, .a = (uint32_t)a, .b = (uint32_t)b };
					sp += 1 << 8;
				} else if (!arg && (!strcmp(name, "enabled") || !strcmp(name, "defined"))) {
				} else if (arg && (!strcmp(name, "not") || !strcmp(name, "is") || !strcmp(name, "where") ||
						   !strcmp(name, "matches") || !strcmp(name, "-webkit-any") || !strcmp(name, "-moz-any"))) {
					/* A list of simple selectors: none of them, or one of them. */
					int not = name[0] == 'n', where = name[0] == 'w';
					if (!not && groups == 8) return 0;
					uint32_t most = 0;
					const char *a = arg;
					while (a < arg_end) {
						const char *e = scan_to(a, arg_end, ",");
						uint32_t one = 0;
						if (nx == 32 || !simple(s, a, e, &xs[nx], &one)) return 0;
						xs[nx].role = not ? R_NOT : R_ANY;
						xs[nx].group = (uint8_t)groups;
						nx++;
						if (one > most) most = one;
						a = e < arg_end ? e + 1 : arg_end;
					}
					if (!not) groups++;
					if (!where) sp += most;
				} else return 0;	/* :hover, :checked, :last-child...: not to be had here */
			} else break;
		}
		if (!any) return 0;
		k->nx = (uint8_t)(nx - (int)k->x);
		n++;
		const char *q = p;
		p = skip(p, end);
		if (p >= end) break;
		if (*p == '>' || *p == '+' || *p == '~') {
			rel[n - 1] = *p == '>' ? COMB_CHILD : *p == '+' ? COMB_ADJ : COMB_SIB;
			p = skip(p + 1, end);
		} else if (p > q) rel[n - 1] = COMB_DESC;
		else return 0;
	}
	if (!n) return 0;
	for (int k = 0; k < n; k++) {
		out[k] = L[n - 1 - k];
		out[k].comb = k < n - 1 ? rel[n - 2 - k] : 0;
	}
	*nout = n;
	*nxs = nx;
	uint32_t ids = sp >> 16, cls = sp >> 8 & 255, tags = sp & 255;
	*spec = (ids > 255 ? 255 : ids) << 16 | cls << 8 | tags;
	return 1;
}

static void style_rule(Rd *R, const char *sel, const char *sel_end, const char *body, const char *body_end)
{
	CssSheet *s = R->s;
	Decls D;
	D.n = 0;
	declarations(R, body, body_end, &D);
	if (!D.n) return;
	if (!GROW(s, s->decl, s->n_decl + D.n, s->cap_decl)) return;
	uint32_t first = (uint32_t)s->n_decl;
	memcpy(s->decl + s->n_decl, D.d, (size_t)D.n * sizeof D.d[0]);
	s->n_decl += D.n;
	int real = 0;
	for (int i = 0; i < D.n; i++) real |= D.d[i].prop != CP_VAR;
	const char *p = sel;
	while (p < sel_end) {
		const char *e = scan_to(p, sel_end, ",");
		CssComp comp[MAX_COMP];
		CssX xs[32];
		int n, nx;
		uint32_t spec;
		if (selector(s, p, e, comp, &n, xs, &nx, &spec)) {
			uint16_t html = (uint16_t)web_tag_id("html"), body = (uint16_t)web_tag_id("body");
			int root = n == 1 && !comp[0].id && !comp[0].ncls && !nx &&
				   (!comp[0].tag || comp[0].tag == html || comp[0].tag == body);
			/* var()s are only gathered from :root and its like */
			if ((real || root) && GROW(s, s->comp, s->n_comp + n, s->cap_comp) && GROW(s, s->x, s->n_x + nx, s->cap_x) &&
			    GROW(s, s->rule, s->n_rule, s->cap_rule)) {
				for (int k = 0; k < n; k++) comp[k].x += (uint32_t)s->n_x;
				memcpy(s->x + s->n_x, xs, (size_t)nx * sizeof xs[0]);
				s->n_x += nx;
				CssRule *r = &s->rule[s->n_rule++];
				r->comp = (uint32_t)s->n_comp;
				r->ncomp = (uint8_t)n;
				r->spec = spec;
				r->decl = first;
				r->ndecl = (uint16_t)D.n;
				r->min_w = (int16_t)R->min_w;
				r->max_w = (int16_t)R->max_w;
				r->root = (uint8_t)root;
				memcpy(s->comp + s->n_comp, comp, (size_t)n * sizeof comp[0]);
				s->n_comp += n;
			}
		}
		p = e < sel_end ? e + 1 : sel_end;
	}
}

/* --------------------------------------------------------------- @media */

/* One query: 0 if it can never hold here, else 1 with the widths it needs. */
static int query(char *q, int *lo, int *hi)
{
	int neg = 0, ok = 1, wlo = -1, whi = -1, first = 1;
	char *p = q;
	while (*p) {
		while (*p == ' ') p++;
		if (!*p) break;
		if (*p == '(') {
			char *e = strchr(p, ')');
			if (!e) return 0;
			*e = 0;
			char *f = p + 1, *colon = strchr(f, ':');
			char feat[48];
			int fn = 0;
			for (char *t = f; *t && t != colon && fn < 47; t++)
				if (*t != ' ') feat[fn++] = *t;
			feat[fn] = 0;
			const char *val = colon ? colon + 1 : "";
			while (*val == ' ') val++;
			int px, k = length(val, &px);
			if (k == K_EM) px = px * 16 / 100;
			if (!colon && (strchr(f, '<') || strchr(f, '>'))) {
				/* (width >= 600px), (400px < width < 700px) */
				char *w = strstr(f, "width");
				if (!w) {
					if (!strstr(f, "height")) ok = 0;
				} else {
					char *a = f, *b = w + 5;
					while (*b == ' ') b++;
					/* after width: "op value" */
					if (*b == '<' || *b == '>') {
						int gt = *b == '>';
						b++;
						if (*b == '=') b++;
						int v2, k2 = length(b, &v2);
						if (k2 == K_EM) v2 = v2 * 16 / 100;
						if (k2 != K_BAD) {
							if (gt) wlo = wlo > v2 ? wlo : v2;
							else whi = whi >= 0 && whi < v2 ? whi : v2;
						}
					}
					/* before width: "value op" */
					while (*a == ' ') a++;
					if (a < w && (isdigit((unsigned char)*a) || *a == '.')) {
						int v1, k1 = length(a, &v1);
						if (k1 == K_EM) v1 = v1 * 16 / 100;
						char *op = a;
						while (op < w && *op != '<' && *op != '>') op++;
						if (k1 != K_BAD && op < w) {
							if (*op == '<') wlo = wlo > v1 ? wlo : v1;
							else whi = whi >= 0 && whi < v1 ? whi : v1;
						}
					}
				}
			} else if (!strcmp(feat, "min-width") || !strcmp(feat, "min-device-width")) {
				if (k != K_BAD) wlo = wlo > px ? wlo : px;
			} else if (!strcmp(feat, "max-width") || !strcmp(feat, "max-device-width")) {
				if (k != K_BAD) whi = whi >= 0 && whi < px ? whi : px;
			} else if (!strcmp(feat, "min-height")) ok &= k == K_BAD || px <= 400;
			else if (!strcmp(feat, "max-height")) ok &= k == K_BAD || px >= 400;
			else if (!strcmp(feat, "prefers-color-scheme")) ok &= !strncasecmp(val, "light", 5);
			else if (!strcmp(feat, "orientation")) ok &= !strncasecmp(val, "landscape", 9);
			else if (strstr(feat, "resolution") || strstr(feat, "pixel-ratio"))
				ok &= !strncmp(feat, "max", 3) || strstr(feat, "max-") != NULL || atoi(val) <= 1;
			else if (!strcmp(feat, "hover") || !strcmp(feat, "any-hover")) ok &= !strncasecmp(val, "hover", 5);
			else if (!strcmp(feat, "pointer") || !strcmp(feat, "any-pointer")) ok &= !strncasecmp(val, "fine", 4);
			else if (!strcmp(feat, "scripting")) ok &= !strncasecmp(val, "none", 4);
			else if (!strcmp(feat, "forced-colors") || !strcmp(feat, "prefers-contrast") || !strcmp(feat, "inverted-colors"))
				ok &= !strncasecmp(val, "none", 4) || !strncasecmp(val, "no-pref", 7);
			else if (!strcmp(feat, "display-mode")) ok &= !strncasecmp(val, "browser", 7);
			else if (!strcmp(feat, "monochrome")) ok &= *val == '0';
			p = e + 1;
			first = 0;
			continue;
		}
		char w[24];
		int n = 0;
		while (*p && *p != ' ' && *p != '(' && n < 23) w[n++] = (char)tolower((unsigned char)*p++);
		w[n] = 0;
		if (!strcmp(w, "not") && first) neg = 1;
		else if (!strcmp(w, "only") || !strcmp(w, "and")) {
		} else if (!strcmp(w, "or")) {
			/* (a) or (b): read as if it were (a) */
			break;
		} else if (strcmp(w, "screen") && strcmp(w, "all")) ok = 0;
		first = 0;
	}
	if (neg) {
		if (wlo < 0 && whi < 0) return !ok;
		if (!ok) return 1;
		if (wlo >= 0 && whi >= 0) return 0;
		if (wlo >= 0) {
			whi = wlo - 1;
			wlo = -1;
		} else {
			wlo = whi + 1;
			whi = -1;
		}
	}
	if (!ok) return 0;
	*lo = wlo;
	*hi = whi;
	return 1;
}

/* A media list: 0 if no query can hold, else the widths between which
 * one does (-1: no bound). */
static int media(const char *text, size_t n, int *lo, int *hi)
{
	char buf[VALUE];
	if (n >= sizeof buf) n = sizeof buf - 1;
	memcpy(buf, text, n);
	buf[n] = 0;
	for (char *p = buf; *p; p++)
		if (*p == '\n' || *p == '\t' || *p == '\r') *p = ' ';
	int any = 0, L = 1 << 15, H = -1;
	char *p = buf;
	while (*p == ' ') p++;
	if (!*p) {
		/* no list: every medium */
		*lo = *hi = -1;
		return 1;
	}
	while (*p) {
		char *e = strchr(p, ',');
		if (e) *e = 0;
		int ql = -1, qh = -1;
		char *t = p;
		while (*t == ' ') t++;
		if (!*t || query(t, &ql, &qh)) {
			if (!*t) ql = qh = -1;
			if (!any) L = ql, H = qh;
			else {
				L = L < 0 || ql < 0 ? -1 : L < ql ? L : ql;
				H = H < 0 || qh < 0 ? -1 : H > qh ? H : qh;
			}
			any = 1;
		}
		if (!e) break;
		p = e + 1;
	}
	*lo = L;
	*hi = H;
	return any;
}

static void rules(Rd *R, const char *p, const char *end);

/* Narrow [*lo, *hi] to the widths at which a test for one between L and H
 * (-1: no bound) comes out as it does at width. */
static void narrow(int width, int L, int H, int *lo, int *hi)
{
	if (L >= 0) {
		if (width >= L) *lo = *lo > L ? *lo : L;
		else *hi = *hi < L - 1 ? *hi : L - 1;
	}
	if (H >= 0) {
		if (width <= H) *hi = *hi < H ? *hi : H;
		else *lo = *lo > H + 1 ? *lo : H + 1;
	}
}

int css_media_ok(const char *text, int width, int *lo, int *hi)
{
	int L, H;
	if (!media(text, strlen(text), &L, &H)) return 0;
	if (lo && hi) narrow(width, L, H, lo, hi);
	return (L < 0 || width >= L) && (H < 0 || width <= H);
}

static void at_rule(Rd *R, const char **pp, const char *end)
{
	const char *p = *pp + 1;
	char name[32];
	p = ident(p, end, name, sizeof name, 1);
	const char *pre = p, *q = scan_to(p, end, "{;}");
	if (q >= end || *q != '{') {
		if (!strcmp(name, "import") && R->s->n_imp < IMPORTS && R->s->n_rule == 0) {
			/* @import url("a.css") screen; */
			const char *u = skip(pre, q);
			char url[1024];
			int n = 0;
			const char *rest = u;
			if (!strncasecmp(u, "url(", 4)) {
				u = skip(u + 4, q);
				rest = scan_to(u, q, ")");
			}
			if (u < q && (*u == '"' || *u == '\'')) {
				char qc = *u++;
				while (u < q && *u != qc && n < 1023) url[n++] = *u++;
				if (u < q) u++;
				if (rest < u) rest = u;
			} else
				while (u < q && *u != ')' && !isspace((unsigned char)*u) && n < 1023) url[n++] = *u++;
			url[n] = 0;
			if (rest < q && *rest == ')') rest++;
			int lo, hi;
			if (n && media(rest, (size_t)(q - rest), &lo, &hi) && lo < 0 && hi < 0) {
				uint32_t at = str_add(R->s, url, (size_t)n);
				if (at) R->s->imp[R->s->n_imp++] = at;
			}
		}
		*pp = q < end && *q == ';' ? q + 1 : q;
		return;
	}
	const char *b = block_end(q + 1, end);
	*pp = b < end ? b + 1 : end;
	if (R->nest >= NEST) return;
	if (!strcmp(name, "media")) {
		int lo, hi;
		if (!media(pre, (size_t)(q - pre), &lo, &hi)) return;
		int was_lo = R->min_w, was_hi = R->max_w;
		if (lo >= 0 && (R->min_w < 0 || lo > R->min_w)) R->min_w = lo;
		if (hi >= 0 && (R->max_w < 0 || hi < R->max_w)) R->max_w = hi;
		if (R->min_w > 32000) R->min_w = 32000;
		if (R->max_w > 32000) R->max_w = 32000;
		if (R->min_w >= 0 && R->max_w >= 0 && R->min_w > R->max_w) {
			R->min_w = was_lo;
			R->max_w = was_hi;
			return;
		}
		R->nest++;
		rules(R, q + 1, b);
		R->nest--;
		R->min_w = was_lo;
		R->max_w = was_hi;
	} else if (!strcmp(name, "supports") || !strcmp(name, "layer") || !strcmp(name, "container") ||
		   !strcmp(name, "document") || !strcmp(name, "-moz-document") || !strcmp(name, "scope")) {
		R->nest++;
		rules(R, q + 1, b);
		R->nest--;
	}
}

static void rules(Rd *R, const char *p, const char *end)
{
	while (p < end && !R->s->full) {
		p = skip(p, end);
		if (p >= end) break;
		if (*p == '}' || *p == ';') {
			p++;
			continue;
		}
		if (*p == '@') {
			at_rule(R, &p, end);
			continue;
		}
		const char *q = scan_to(p, end, "{;}");
		if (q >= end) break;
		if (*q != '{') {
			p = q + 1;
			continue;
		}
		const char *b = block_end(q + 1, end);
		style_rule(R, p, q, q + 1, b);
		p = b < end ? b + 1 : end;
	}
}

static int key_cmp(const void *a, const void *b)
{
	const CssKey *x = a, *y = b;
	if (x->key != y->key) return x->key < y->key ? -1 : 1;
	return x->rule < y->rule ? -1 : x->rule > y->rule;
}

enum { KEY_MASK = 0x3fffffff };
static uint32_t key_of(const CssComp *k)
{
	if (k->id) return 3u << 30 | (k->id & KEY_MASK);
	if (k->ncls) return 2u << 30 | (k->cls[0] & KEY_MASK);
	if (k->tag) return 1u << 30 | k->tag;
	return 0;
}

CssSheet *css_parse(const char *url, const char *text, size_t n, long max_bytes)
{
	CssSheet *s = sheet_new(url, max_bytes);
	if (!s) return NULL;
	Rd R = { .s = s, .min_w = -1, .max_w = -1 };
	if (n >= 3 && !memcmp(text, "\xef\xbb\xbf", 3)) text += 3, n -= 3;
	rules(&R, text, text + n);
	s->full = 0;
	if (s->n_rule && s->bytes + (long)s->n_rule * (long)sizeof(CssKey) <= s->max + (s->max >> 2) &&
	    (s->key = malloc((size_t)s->n_rule * sizeof(CssKey)))) {
		s->bytes += (long)s->n_rule * (long)sizeof(CssKey);
		for (int i = 0; i < s->n_rule; i++) {
			s->key[i].key = key_of(&s->comp[s->rule[i].comp]);
			s->key[i].rule = (uint32_t)i;
		}
		qsort(s->key, (size_t)s->n_rule, sizeof(CssKey), key_cmp);
	} else s->n_rule = 0;
	return s;
}

/* -------------------------------------------------------------- matching */

static int has_cls(const CssNode *n, uint32_t c)
{
	for (int j = 0; j < n->ncls; j++)
		if (n->cls[j] == c) return 1;
	return 0;
}

static int word_in(const char *raw, int rawn, const char *w, size_t wn)
{
	for (int i = 0; i < rawn;) {
		while (i < rawn && isspace((unsigned char)raw[i])) i++;
		int j = i;
		while (j < rawn && !isspace((unsigned char)raw[j])) j++;
		if ((size_t)(j - i) == wn && !strncasecmp(raw + i, w, wn)) return 1;
		i = j;
	}
	return 0;
}

/* 1 if the part holds for the element, 0 if not, -1 if that cannot be
 * told (a value test on an element whose values are gone). */
static int x_ok(const CssSheet *s, const CssX *x, const CssNode *n, const CssAttr *a, int na, int *work)
{
	switch (x->kind) {
	case X_TAG: return n->tag == x->a;
	case X_ID: return n->id == x->a;
	case X_CLASS: return has_cls(n, x->a);
	case X_LINK: return n->link;
	case X_NEVER: return 0;
	case X_ALWAYS: return 1;
	case X_NTH: {
		/* i = A*k + B for some k >= 0. A and B are within 32 bits
		 * but not their difference with i, which is done unsigned. */
		int A = (int)x->a, B = (int)x->b, i = n->index;
		if (!i) return -1;
		if (!A) return i == B;
		if (A > 0) return i >= B && ((uint32_t)i - (uint32_t)B) % (uint32_t)A == 0;
		return B >= i && (uint32_t)(B - i) % (uint32_t)-A == 0;
	}
	}
	if (!a) {
		/* what encloses the element: some attributes, hashed */
		if (x->op != ATTR_HAS && x->op != ATTR_EQ) return -1;
		for (int i = 0; i < n->nattr; i++)
			if (n->attr[i].name == x->a) return x->op == ATTR_HAS || n->attr[i].val == x->b;
		return n->nattr < CSS_NODE_ATTRS ? 0 : -1;
	}
	for (int i = 0; i < na; i++) {
		if (a[i].name != x->a) continue;
		if (x->op == ATTR_HAS) return 1;
		if (x->op == ATTR_EQ) return a[i].val == x->b;
		const char *v = s->str + x->b, *r = a[i].raw;
		size_t vn = strlen(v);
		int rn = a[i].rawn;
		/* a search through the value is paid for by its size */
		if (work && (x->op == ATTR_WORD || x->op == ATTR_SUB) && (*work -= (int)((long)rn * (long)(vn + 1) / 256)) < 0) return 0;
		switch (x->op) {
		case ATTR_PRE: return (size_t)rn >= vn && !strncasecmp(r, v, vn);
		case ATTR_SUF: return (size_t)rn >= vn && !strncasecmp(r + rn - vn, v, vn);
		case ATTR_DASH: return ((size_t)rn == vn || ((size_t)rn > vn && r[vn] == '-')) && !strncasecmp(r, v, vn);
		case ATTR_WORD: return word_in(r, rn, v, vn);
		case ATTR_SUB:
			for (int k = 0; k + (int)vn <= rn; k++)
				if (!strncasecmp(r + k, v, vn)) return 1;
			return 0;
		}
		return 0;
	}
	return 0;
}

/* Does the compound hold for the element? a: its attributes, if it is
 * the one being styled. */
static int comp_ok(const CssSheet *s, const CssComp *k, const CssNode *n, const CssAttr *a, int na, int *work)
{
	if (k->tag && k->tag != n->tag) return 0;
	if (k->id && k->id != n->id) return 0;
	if (k->link && !n->link) return 0;
	for (int i = 0; i < k->ncls; i++)
		if (!has_cls(n, k->cls[i])) return 0;
	unsigned need = 0, got = 0;
	for (int i = 0; i < k->nx; i++) {
		const CssX *x = &s->x[k->x + i];
		int r = x_ok(s, x, n, a, na, work);
		if (x->role == R_REQ && r != 1) return 0;
		if (x->role == R_NOT && r != 0) return 0;
		if (x->role == R_ANY) {
			need |= 1u << x->group;
			if (r == 1) got |= 1u << x->group;
		}
	}
	/* out of work in the middle of a search: not a match, whatever :not() made of it */
	if (work && *work < 0) return 0;
	return need == got;
}

/* comp_ok, counted against *work: 0 once that is spent. */
static int comp_paid(const CssSheet *s, const CssComp *k, const CssNode *n, int *work)
{
	return --*work >= 0 && comp_ok(s, k, n, NULL, 0, work);
}

/* S[k-1] matched the element at `level` of the tree (sib -1), or the
 * element before it there numbered sib. Do S[k..] match the rest? */
static int outer_ok(const CssSheet *s, const CssComp *S, int k, int ncomp, const CssTree *t, int level, int sib, int *work)
{
	if (k >= ncomp) return 1;
	switch (S[k - 1].comb) {
	case COMB_CHILD:
		return level > 0 && comp_paid(s, &S[k], &t->anc[level - 1], work) && outer_ok(s, S, k + 1, ncomp, t, level - 1, -1, work);
	case COMB_DESC: {
		/* With only descendant combinators left, an ancestor farther
		 * out has fewer ancestors of its own to match the rest, so the
		 * nearest that fits decides: no going back to the others. */
		int nearest = 1;
		for (int j = k; j < ncomp - 1; j++) nearest &= S[j].comb == COMB_DESC;
		for (int i = level - 1; i >= 0 && *work > 0; i--)
			if (comp_paid(s, &S[k], &t->anc[i], work)) {
				if (outer_ok(s, S, k + 1, ncomp, t, i, -1, work)) return 1;
				if (nearest) return 0;
			}
		return 0;
	}
	case COMB_ADJ: {
		int j = sib + 1;
		return t->prev && j < t->nprev[level] && comp_paid(s, &S[k], &t->prev[level][j], work) &&
		       outer_ok(s, S, k + 1, ncomp, t, level, j, work);
	}
	case COMB_SIB:
		for (int j = sib + 1; t->prev && j < t->nprev[level] && *work > 0; j++)
			if (comp_paid(s, &S[k], &t->prev[level][j], work) && outer_ok(s, S, k + 1, ncomp, t, level, j, work)) return 1;
		return 0;
	}
	return 0;
}

static void put(CssStyle *o, int prop, int16_t v, uint64_t prio)
{
	if (prop >= CP_N) return;
	if ((o->set >> prop & 1) && o->prio[prop] > prio) return;
	o->set |= 1u << prop;
	o->v[prop] = v;
	o->prio[prop] = prio;
}

static void apply(const CssCascade *c, const CssSheet *s, const CssDecl *d, int n, uint64_t prio, CssStyle *o)
{
	for (int i = 0; i < n; i++, d++) {
		if (d->prop == CP_VAR) continue;
		int16_t v = d->v;
		if (d->raw) {
			char buf[VALUE];
			if (!resolve(c, s->str + d->raw, buf, sizeof buf)) continue;
			char *t = buf;
			while (*t == ' ') t++;
			if (d->flags & F_BGSHORT ? !bg_short(t, &v) : !single(d->prop, t, &v)) continue;
		}
		put(o, d->prop, v, prio | (d->flags & F_IMP ? 1ull << 62 : 0));
	}
}

static int width_ok(const CssRule *r, int width)
{
	return (r->min_w < 0 || width >= r->min_w) && (r->max_w < 0 || width <= r->max_w);
}

/* Could what encloses the element hold all that the rule asks of its
 * enclosing elements? Compounds reached by + or ~ stand beside one of
 * them and are not in the filter. */
static int filter_ok(const Filter *f, const CssComp *S, int ncomp)
{
	for (int j = 1; j < ncomp; j++) {
		if (S[j - 1].comb != COMB_DESC && S[j - 1].comb != COMB_CHILD) continue;
		if (S[j].tag && !filter_has(f, F_TAG(S[j].tag))) return 0;
		if (S[j].id && !filter_has(f, F_ID(S[j].id))) return 0;
		for (int i = 0; i < S[j].ncls; i++)
			if (!filter_has(f, S[j].cls[i])) return 0;
	}
	return 1;
}

static void lookup(const CssCascade *c, int use, uint32_t key, const CssNode *node, const CssAttr *attrs, int na,
		   const CssTree *t, const Filter *f, int simple, CssStyle *out, int *work)
{
	const CssSheet *s = c->use[use];
	int lo = 0, hi = s->n_rule;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (s->key[mid].key < key) lo = mid + 1;
		else hi = mid;
	}
	for (int i = lo; i < s->n_rule && s->key[i].key == key && *work > 0; i++) {
		const CssRule *r = &s->rule[s->key[i].rule];
		const CssComp *S = &s->comp[r->comp];
		--*work;
		if (r->ncomp > 1 && (simple || !filter_ok(f, S, r->ncomp))) continue;
		if (!width_ok(r, c->width) || !comp_ok(s, S, node, attrs, na, work) || !outer_ok(s, S, 1, r->ncomp, t, t->depth, -1, work)) continue;
		uint64_t order = (uint64_t)use << 20 | (s->key[i].rule & 0xfffff);
		apply(c, s, &s->decl[r->decl], r->ndecl, (uint64_t)r->spec << 32 | order, out);
	}
}

void css_match(CssCascade *c, const CssNode *node, const CssAttr *attrs, int na, const CssTree *t, CssStyle *out)
{
	if (c->spent >= 2 * MATCH_PAGE) return;
	int simple = c->spent >= MATCH_PAGE, work = MATCH_ELEMENT, had = work;
	Filter f;
	memset(&f, 0, sizeof f);
	if (!simple)
		for (int i = 0; i < t->depth; i++) {
			const CssNode *a = &t->anc[i];
			filter_add(&f, F_TAG(a->tag));
			if (a->id) filter_add(&f, F_ID(a->id));
			for (int k = 0; k < a->ncls; k++) filter_add(&f, a->cls[k]);
		}
	for (int u = 0; u < c->n; u++) {
		const CssSheet *s = c->use[u];
		if (!s || !s->n_rule) continue;
		if (node->id) lookup(c, u, 3u << 30 | (node->id & KEY_MASK), node, attrs, na, t, &f, simple, out, &work);
		for (int i = 0; i < node->ncls; i++) {
			int dup = 0;
			for (int j = 0; j < i; j++) dup |= (node->cls[j] & KEY_MASK) == (node->cls[i] & KEY_MASK);
			if (!dup) lookup(c, u, 2u << 30 | (node->cls[i] & KEY_MASK), node, attrs, na, t, &f, simple, out, &work);
		}
		lookup(c, u, 1u << 30 | node->tag, node, attrs, na, t, &f, simple, out, &work);
		lookup(c, u, 0, node, attrs, na, t, &f, simple, out, &work);
	}
	c->spent += had - (work > 0 ? work : 0);
}

void css_inline(const CssCascade *c, const char *text, size_t n, CssStyle *out)
{
	Rd R = { .s = NULL, .c = c, .min_w = -1, .max_w = -1 };
	Decls D;
	D.n = 0;
	declarations(&R, text, text + n, &D);
	for (int i = 0; i < D.n; i++)
		put(out, D.d[i].prop, D.d[i].v, (1ull << 24) << 32 | 0xffffffffu | (D.d[i].flags & F_IMP ? 1ull << 62 : 0));
}

/* ------------------------------------------------------------------ var() */

static const char *var_find(const CssCascade *c, uint32_t name)
{
	for (int i = 0; i < c->n_var; i++)
		if (c->var[i].name == name) return c->var[i].val;
	return NULL;
}

void css_cascade_ready(CssCascade *c)
{
	c->n_var = 0;
	for (int u = 0; u < c->n; u++) {
		const CssSheet *s = c->use[u];
		if (!s) continue;
		for (int i = 0; i < s->n_rule; i++) {
			const CssRule *r = &s->rule[i];
			if (r->min_w >= 0 || r->max_w >= 0) narrow(c->width, r->min_w, r->max_w, &c->width_lo, &c->width_hi);
			if (!r->root || !width_ok(r, c->width)) continue;
			for (int k = 0; k < r->ndecl; k++) {
				const CssDecl *d = &s->decl[r->decl + k];
				if (d->prop != CP_VAR) continue;
				int at = 0;
				while (at < c->n_var && c->var[at].name != d->name) at++;
				if (at == c->n_var) {
					if (c->n_var == CSS_VARS) continue;
					c->n_var++;
				}
				c->var[at].name = d->name;
				c->var[at].val = s->str + d->raw;
			}
		}
	}
}

/* in with each var(--name, fallback) replaced. 0 if one has no value. */
static int resolve(const CssCascade *c, const char *in, char *out, size_t size)
{
	char a[VALUE], b[VALUE];
	snprintf(a, sizeof a, "%s", in);
	for (int pass = 0; pass < 6; pass++) {
		char *v = strstr(a, "var(");
		if (!v) {
			snprintf(out, size, "%s", a);
			return 1;
		}
		size_t bn = (size_t)(v - a);
		memcpy(b, a, bn);
		const char *p = v + 4, *e = p;
		int depth = 1;
		while (*e && depth) {
			if (*e == '(') depth++;
			else if (*e == ')') depth--;
			if (depth) e++;
		}
		if (!*e) return 0;
		const char *comma = p;
		int d2 = 0;
		while (comma < e && !(d2 == 0 && *comma == ',')) {
			if (*comma == '(') d2++;
			else if (*comma == ')') d2--;
			comma++;
		}
		const char *ns = p, *ne = comma;
		while (ns < ne && *ns == ' ') ns++;
		while (ne > ns && ne[-1] == ' ') ne--;
		const char *val = var_find(c, css_hash(ns, (size_t)(ne - ns)));
		char fb[VALUE];
		if (!val) {
			if (comma >= e) return 0;
			snprintf(fb, sizeof fb, "%.*s", (int)(e - comma - 1), comma + 1);
			val = fb;
		}
		int n = snprintf(b + bn, sizeof b - bn, "%s%s", val, e + 1);
		if (n < 0 || (size_t)n >= sizeof b - bn) return 0;
		memcpy(a, b, sizeof a);
	}
	return 0;
}

/* ------------------------------------------------- the sheets of pages */

struct CssSheet *web_styles_find(WebStyles *ws, const char *url)
{
	for (int i = 0; i < WEB_SHEETS; i++)
		if (ws->sheet[i] && !strcmp(ws->sheet[i]->url, url)) {
			ws->used[i] = ws->page;
			return ws->sheet[i];
		}
	return NULL;
}

void web_styles_add(WebStyles *ws, const char *url, const char *data, size_t n)
{
	if (web_styles_find(ws, url)) return;
	long max = ws->max > 0 ? ws->max : 1L << 20;
	CssSheet *s = data ? css_parse(url, data, n, max / 2) : NULL;
	if (!s) s = css_failed(url);
	if (!s) return;
	/* Room: sheets the page in hand does not use go first, oldest first. */
	int slot = -1;
	for (;;) {
		long total = s->bytes;
		int victim = -1;
		slot = -1;
		for (int i = 0; i < WEB_SHEETS; i++) {
			if (!ws->sheet[i]) {
				slot = i;
				continue;
			}
			total += ws->sheet[i]->bytes;
			if (ws->used[i] != ws->page && (victim < 0 || ws->used[i] < ws->used[victim])) victim = i;
		}
		if ((slot >= 0 && total <= max) || victim < 0) break;
		css_free(ws->sheet[victim]);
		ws->sheet[victim] = NULL;
	}
	if (slot < 0) {
		css_free(s);
		return;
	}
	ws->sheet[slot] = s;
	ws->used[slot] = ws->page;
}

void web_styles_free(WebStyles *ws)
{
	for (int i = 0; i < WEB_SHEETS; i++) {
		css_free(ws->sheet[i]);
		ws->sheet[i] = NULL;
	}
}
