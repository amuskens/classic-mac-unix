/*
 * web_html.c - reading a page for Expedition (web.h).
 *
 * One pass over the HTML makes the flat list of items that web_layout.c
 * sets in lines. Elements are followed only as far as they change what
 * the text looks like: there is no tree. Style sheets are gathered first
 * (web_css.c says how each element looks); scripts are skipped. The input
 * is untrusted and may be any bytes at all.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "doc.h"
#include "web.h"
#include "web_css.h"

/* ------------------------------------------------------------ memory */

static int room_(WebDoc *d, void *arr, int *cap, int n, size_t size)
{
	if (n < *cap) return 1;
	int nc = d->partial == 2 ? *cap + 8 : *cap ? *cap * 2 : 32;
	long more = (long)(nc - *cap) * (long)size;
	void *p;
	memcpy(&p, arr, sizeof p);
	if (d->used + more > d->max || !(p = realloc(p, (size_t)nc * size))) {
		d->partial = 1;
		return 0;
	}
	memcpy(arr, &p, sizeof p);
	d->used += more;
	*cap = nc;
	return 1;
}
#define ROOM(d, arr, n, cap) room_(d, &(arr), &(cap), n, sizeof *(arr))

static int pool_room(WebDoc *d, size_t more)
{
	if (d->pool_n + more <= d->pool_cap) return 1;
	size_t nc = d->pool_cap ? d->pool_cap * 2 : 4096;
	while (nc < d->pool_n + more) nc *= 2;
	if (d->partial == 2) nc = d->pool_n + more + 128;
	char *p;
	if (d->used + (long)(nc - d->pool_cap) > d->max || !(p = realloc(d->pool, nc))) {
		d->partial = 1;
		return 0;
	}
	d->used += (long)(nc - d->pool_cap);
	d->pool = p;
	d->pool_cap = nc;
	return 1;
}

/* A string in the pool. 0 is the empty string. */
static uint32_t pool_str(WebDoc *d, const char *s, size_t n)
{
	if (!n || !pool_room(d, n + 1)) return 0;
	uint32_t at = (uint32_t)d->pool_n;
	memcpy(d->pool + at, s, n);
	d->pool[at + n] = 0;
	d->pool_n += n + 1;
	return at;
}

void web_doc_free(WebDoc *d)
{
	for (int i = 0; i < d->n_images; i++) pic_free(&d->images[i].pic);
	for (int i = 0; i < d->n_controls; i++) free(d->controls[i].edit);
	free(d->pool);
	free(d->items);
	free(d->links);
	free(d->images);
	free(d->controls);
	free(d->options);
	free(d->forms);
	free(d->anchors);
	memset(d, 0, sizeof *d);
}

/* -------------------------------------------------------- characters */

/* A Unicode character as MacRoman, or 0 for one that leaves no mark. */
static int to_mac(uint32_t c)
{
	if (c < 127) return c >= 32 || c == '\n' || c == '\t' ? (int)c : 0;
	switch (c) {
	case 0x2190: case 0x21d0: case 0x25c0: case 0x25c4: case 0x2329: return '<';
	case 0x2192: case 0x21d2: case 0x25b6: case 0x25ba: case 0x25b8: case 0x232a: case 0x279c: case 0x2794: return '>';
	case 0x2191: case 0x25b2: case 0x25b4: return '^';
	case 0x2193: case 0x25bc: case 0x25be: return 'v';
	case 0x2713: case 0x2714: return 0xc3;	/* a check mark: the root sign */
	case 0x2717: case 0x2718: case 0x2715: case 0x2716: return 'x';
	case 0x2605: case 0x2606: case 0x2217: return '*';
	case 0x00b7: case 0x2219: case 0x22c5: return 0xe1;
	case 0x2502: case 0x2503: return '|';
	case 0x2500: case 0x2501: return '-';
	case 0xfffd: return '?';
	}
	/* Pictures in type (emoji, icon fonts) and marks that only join or
	 * vary them: nothing is better than a row of question marks. */
	if (c >= 0x1f000 || (c >= 0xfe00 && c <= 0xfe0f) || c == 0x200d || c == 0x20e3 ||
	    (c >= 0xe000 && c < 0xf8ff) || (c >= 0x2600 && c < 0x27c0) || (c >= 0x2b00 && c < 0x2c00)) return 0;
	return doc_macroman(c);
}

/* The HTML names for U+00A0 to U+00FF, in order. */
static const char *const latin1[96] = {
	"nbsp", "iexcl", "cent", "pound", "curren", "yen", "brvbar", "sect", "uml", "copy", "ordf", "laquo",
	"not", "shy", "reg", "macr", "deg", "plusmn", "sup2", "sup3", "acute", "micro", "para", "middot",
	"cedil", "sup1", "ordm", "raquo", "frac14", "frac12", "frac34", "iquest", "Agrave", "Aacute", "Acirc",
	"Atilde", "Auml", "Aring", "AElig", "Ccedil", "Egrave", "Eacute", "Ecirc", "Euml", "Igrave", "Iacute",
	"Icirc", "Iuml", "ETH", "Ntilde", "Ograve", "Oacute", "Ocirc", "Otilde", "Ouml", "times", "Oslash",
	"Ugrave", "Uacute", "Ucirc", "Uuml", "Yacute", "THORN", "szlig", "agrave", "aacute", "acirc", "atilde",
	"auml", "aring", "aelig", "ccedil", "egrave", "eacute", "ecirc", "euml", "igrave", "iacute", "icirc",
	"iuml", "eth", "ntilde", "ograve", "oacute", "ocirc", "otilde", "ouml", "divide", "oslash", "ugrave",
	"uacute", "ucirc", "uuml", "yacute", "thorn", "yuml"
};
static const struct { const char *name; uint16_t c; } named[] = {
	{ "amp", '&' }, { "lt", '<' }, { "gt", '>' }, { "quot", '"' }, { "apos", '\'' },
	{ "ndash", 0x2013 }, { "mdash", 0x2014 }, { "lsquo", 0x2018 }, { "rsquo", 0x2019 }, { "sbquo", 0x201a },
	{ "ldquo", 0x201c }, { "rdquo", 0x201d }, { "bdquo", 0x201e }, { "dagger", 0x2020 }, { "Dagger", 0x2021 },
	{ "bull", 0x2022 }, { "hellip", 0x2026 }, { "permil", 0x2030 }, { "prime", 0x2032 }, { "Prime", 0x2033 },
	{ "lsaquo", 0x2039 }, { "rsaquo", 0x203a }, { "euro", 0x20ac }, { "trade", 0x2122 }, { "larr", 0x2190 },
	{ "uarr", 0x2191 }, { "rarr", 0x2192 }, { "darr", 0x2193 }, { "harr", 0x2194 }, { "rArr", 0x21d2 },
	{ "lArr", 0x21d0 }, { "minus", 0x2212 }, { "ne", 0x2260 }, { "le", 0x2264 }, { "ge", 0x2265 },
	{ "infin", 0x221e }, { "asymp", 0x2248 }, { "OElig", 0x152 }, { "oelig", 0x153 }, { "Scaron", 0x160 },
	{ "scaron", 0x161 }, { "Yuml", 0x178 }, { "circ", 0x2c6 }, { "tilde", 0x2dc }, { "ensp", 0x2002 },
	{ "emsp", 0x2003 }, { "thinsp", 0x2009 }, { "zwnj", 0x200c }, { "zwj", 0x200d }, { "lrm", 0x200e },
	{ "rlm", 0x200f }, { "pi", 0x3c0 }, { "Omega", 0x3a9 }, { "radic", 0x221a }, { "sum", 0x2211 },
	{ "part", 0x2202 }, { "int", 0x222b }, { "loz", 0x25ca }, { "fnof", 0x192 }, { "check", 0x2713 },
	{ "hearts", 0x2665 }, { "star", 0x2605 }, { "sdot", 0x22c5 }, { "lowast", 0x2217 }, { "nbsp", 0xa0 },
	{ "lang", 0x2329 }, { "rang", 0x232a }, { "frasl", 0x2044 }, { "oline", 0xaf }, { "Delta", 0x2206 }
};

/* "&name;" or "&#number;" at p (p[0] is the &). Returns the character and
 * sets *len to what it took, or 0 if this & is only an &. */
static uint32_t entity(const unsigned char *p, const unsigned char *end, int *len)
{
	const unsigned char *q = p + 1;
	if (q < end && *q == '#') {
		uint32_t c = 0;
		int digits = 0;
		q++;
		if (q < end && (*q | 32) == 'x') {
			for (q++; q < end && isxdigit(*q) && digits < 8; q++, digits++)
				c = c * 16 + (isdigit(*q) ? *q - '0' : (*q | 32) - 'a' + 10);
		} else {
			for (; q < end && isdigit(*q) && digits < 8; q++, digits++) c = c * 10 + (*q - '0');
		}
		if (!digits) return 0;
		if (q < end && *q == ';') q++;
		*len = (int)(q - p);
		if (c >= 0x80 && c < 0xa0) c = doc_cp1252((int)c);
		return c && c < 0x110000 ? c : 0xfffd;
	}
	char name[12];
	int n = 0;
	while (q < end && isalnum(*q) && n < 11) name[n++] = (char)*q++;
	if (!n || q >= end || *q != ';') return 0;
	name[n] = 0;
	*len = n + 2;
	for (unsigned i = 0; i < sizeof named / sizeof named[0]; i++)
		if (!strcmp(named[i].name, name)) return named[i].c;
	for (int i = 0; i < 96; i++)
		if (!strcmp(latin1[i], name)) return 0xa0 + i;
	return 0;
}

/* The character at *pp, which moves past it. */
static uint32_t next_char(const unsigned char **pp, const unsigned char *end, int latin, int entities)
{
	const unsigned char *p = *pp;
	uint32_t c = *p;
	if (c < 0x80) {
		int len;
		uint32_t e;
		if (c == '&' && entities && (e = entity(p, end, &len))) {
			*pp = p + len;
			return e;
		}
		*pp = p + 1;
		return c;
	}
	*pp = p + 1;
	if (latin) return doc_cp1252((int)c);
	int more = c >= 0xf0 && c < 0xf8 ? 3 : c >= 0xe0 ? 2 : c >= 0xc2 && c < 0xe0 ? 1 : -1;
	if (more < 0 || c >= 0xf8 || end - p <= more) return doc_cp1252((int)c);
	uint32_t u = c & (0x3f >> more);
	for (int i = 1; i <= more; i++) {
		if ((p[i] & 0xc0) != 0x80) return doc_cp1252((int)c);
		u = u << 6 | (p[i] & 0x3f);
	}
	*pp = p + 1 + more;
	return u;
}

static int put_utf8(char *out, uint32_t c)
{
	if (c < 0x80) {
		out[0] = (char)c;
		return 1;
	}
	if (c < 0x800) {
		out[0] = (char)(0xc0 | c >> 6);
		out[1] = (char)(0x80 | (c & 63));
		return 2;
	}
	if (c < 0x10000) {
		out[0] = (char)(0xe0 | c >> 12);
		out[1] = (char)(0x80 | (c >> 6 & 63));
		out[2] = (char)(0x80 | (c & 63));
		return 3;
	}
	out[0] = (char)(0xf0 | c >> 18);
	out[1] = (char)(0x80 | (c >> 12 & 63));
	out[2] = (char)(0x80 | (c >> 6 & 63));
	out[3] = (char)(0x80 | (c & 63));
	return 4;
}

/* --------------------------------------------------------------- tags */

enum {
	T_NONE, T_A, T_ADDRESS, T_AREA, T_ARTICLE, T_ASIDE, T_B, T_BASE, T_BIG, T_BLOCKQUOTE, T_BODY, T_BR, T_BUTTON,
	T_CAPTION, T_CENTER, T_CITE, T_CODE, T_COL, T_DD, T_DEL, T_DETAILS, T_DFN, T_DIR, T_DIV, T_DL, T_DT, T_EM,
	T_EMBED, T_FIELDSET, T_FIGCAPTION, T_FIGURE, T_FONT, T_FOOTER, T_FORM, T_FRAME, T_H1, T_H2, T_H3, T_H4, T_H5,
	T_H6, T_HEAD, T_HEADER, T_HR, T_HTML, T_I, T_IFRAME, T_IMG, T_INPUT, T_INS, T_KBD, T_LEGEND, T_LI, T_LINK,
	T_LISTING, T_MAIN, T_MENU, T_META, T_NAV, T_NOSCRIPT, T_OL, T_OPTGROUP, T_OPTION, T_P, T_PARAM, T_PLAINTEXT, T_PRE, T_S,
	T_SAMP, T_SCRIPT, T_SECTION, T_SELECT, T_SMALL, T_SOURCE, T_STRIKE, T_STRONG, T_STYLE, T_SUMMARY, T_SVG, T_TABLE,
	T_TBODY, T_TD, T_TEMPLATE, T_TEXTAREA, T_TFOOT, T_TH, T_THEAD, T_TITLE, T_TR, T_TRACK, T_TT, T_U, T_UL,
	T_VAR, T_WBR, T_XMP,
	T_OTHER		/* and above: elements Expedition has no name for */
};

enum { TF_VOID = 1, TF_BLOCK = 2, TF_HEAD = 4 /* belongs in <head> */, TF_TABLE = 8 /* part of a table's frame */ };

static const struct { const char *name; uint8_t id, flags, before, after; } tags[] = {
	{ "a", T_A }, { "address", T_ADDRESS, TF_BLOCK }, { "area", T_AREA, TF_VOID },
	{ "article", T_ARTICLE, TF_BLOCK }, { "aside", T_ASIDE, TF_BLOCK, 4, 4 }, { "b", T_B },
	{ "base", T_BASE, TF_VOID | TF_HEAD }, { "big", T_BIG }, { "blockquote", T_BLOCKQUOTE, TF_BLOCK, 8, 8 },
	{ "body", T_BODY, TF_TABLE }, { "br", T_BR, TF_VOID }, { "button", T_BUTTON },
	{ "caption", T_CAPTION, TF_BLOCK | TF_TABLE, 2, 2 }, { "center", T_CENTER, TF_BLOCK }, { "cite", T_CITE },
	{ "code", T_CODE }, { "col", T_COL, TF_VOID }, { "dd", T_DD, TF_BLOCK }, { "del", T_DEL },
	{ "details", T_DETAILS, TF_BLOCK, 4, 4 },
	{ "dfn", T_DFN }, { "dir", T_DIR, TF_BLOCK }, { "div", T_DIV, TF_BLOCK }, { "dl", T_DL, TF_BLOCK, 8, 8 },
	{ "dt", T_DT, TF_BLOCK, 2, 0 }, { "em", T_EM }, { "embed", T_EMBED, TF_VOID },
	{ "fieldset", T_FIELDSET, TF_BLOCK, 4, 4 }, { "figcaption", T_FIGCAPTION, TF_BLOCK },
	{ "figure", T_FIGURE, TF_BLOCK, 8, 8 }, { "font", T_FONT }, { "footer", T_FOOTER, TF_BLOCK, 4, 0 },
	{ "form", T_FORM, TF_BLOCK, 4, 4 }, { "frame", T_FRAME, TF_VOID }, { "h1", T_H1, TF_BLOCK, 14, 6 },
	{ "h2", T_H2, TF_BLOCK, 14, 6 }, { "h3", T_H3, TF_BLOCK, 10, 4 }, { "h4", T_H4, TF_BLOCK, 10, 4 },
	{ "h5", T_H5, TF_BLOCK, 8, 4 }, { "h6", T_H6, TF_BLOCK, 8, 4 }, { "head", T_HEAD, TF_HEAD },
	{ "header", T_HEADER, TF_BLOCK, 0, 4 }, { "hr", T_HR, TF_VOID | TF_BLOCK, 6, 6 }, { "html", T_HTML, TF_HEAD | TF_TABLE },
	{ "i", T_I }, { "iframe", T_IFRAME }, { "img", T_IMG, TF_VOID }, { "input", T_INPUT, TF_VOID },
	{ "ins", T_INS }, { "kbd", T_KBD }, { "legend", T_LEGEND, TF_BLOCK }, { "li", T_LI, TF_BLOCK, 1, 0 },
	{ "link", T_LINK, TF_VOID | TF_HEAD }, { "listing", T_LISTING, TF_BLOCK, 8, 8 },
	{ "main", T_MAIN, TF_BLOCK }, { "menu", T_MENU, TF_BLOCK },
	{ "meta", T_META, TF_VOID | TF_HEAD }, { "nav", T_NAV, TF_BLOCK, 4, 4 }, { "noscript", T_NOSCRIPT, TF_HEAD },
	{ "ol", T_OL, TF_BLOCK }, { "optgroup", T_OPTGROUP }, { "option", T_OPTION }, { "p", T_P, TF_BLOCK, 8, 8 },
	{ "param", T_PARAM, TF_VOID }, { "plaintext", T_PLAINTEXT, TF_BLOCK, 8, 8 }, { "pre", T_PRE, TF_BLOCK, 8, 8 },
	{ "s", T_S }, { "samp", T_SAMP }, { "script", T_SCRIPT, TF_HEAD }, { "section", T_SECTION, TF_BLOCK },
	{ "select", T_SELECT }, { "small", T_SMALL },
	{ "source", T_SOURCE, TF_VOID }, { "strike", T_STRIKE }, { "strong", T_STRONG }, { "style", T_STYLE, TF_HEAD },
	{ "summary", T_SUMMARY, TF_BLOCK }, { "svg", T_SVG }, { "table", T_TABLE, TF_BLOCK | TF_TABLE, 8, 8 },
	{ "tbody", T_TBODY, TF_TABLE }, { "td", T_TD, TF_TABLE }, { "template", T_TEMPLATE, TF_HEAD },
	{ "textarea", T_TEXTAREA }, { "tfoot", T_TFOOT, TF_TABLE }, { "th", T_TH, TF_TABLE }, { "thead", T_THEAD, TF_TABLE },
	{ "title", T_TITLE, TF_HEAD }, { "tr", T_TR, TF_BLOCK | TF_TABLE }, { "track", T_TRACK, TF_VOID }, { "tt", T_TT },
	{ "u", T_U }, { "ul", T_UL, TF_BLOCK }, { "var", T_VAR }, { "wbr", T_WBR, TF_VOID }, { "xmp", T_XMP, TF_BLOCK, 8, 8 }
};
enum { N_TAGS = sizeof tags / sizeof tags[0] };

/* The table above is in the order of its names and of the T_ numbers. */
static int tag_find(const char *name)
{
	int lo = 0, hi = N_TAGS - 1;
	while (lo <= hi) {
		int mid = (lo + hi) / 2, c = strcmp(name, tags[mid].name);
		if (!c) return tags[mid].id;
		if (c < 0) hi = mid - 1;
		else lo = mid + 1;
	}
	/* Unknown elements keep apart by name, so that each one's end finds
	 * its own start. */
	unsigned h = 0;
	for (; *name; name++) h = h * 31 + (unsigned char)*name;
	return T_OTHER + (int)(h % 4000);
}

int web_tag_id(const char *name) { return tag_find(name); }

static inline unsigned tag_flags(int tag) { return tag < T_OTHER ? tags[tag - 1].flags : 0; }

/* -------------------------------------------------------------- parser */

enum { STACK = 200, OVER = 64, LISTS = 12, ATTRS = 24, CAPTURE = 600, MAX_IMAGES = 64, MAX_ANCHORS = 3000, MAX_INDENT = 60 };
enum { LIST_NONE, LIST_UL, LIST_OL };

typedef struct {
	uint16_t style;
	uint16_t size;		/* of the type, in percent of the usual */
	uint8_t indent, list, hidden, pre, depth;
	uint8_t nomark;		/* list items have no marks */
	uint8_t transform;	/* text-transform: 1 upper case, 2 lower case */
	uint8_t has_ink, ink;	/* a colour the page chose for the text */
	uint8_t bg, paint;	/* what is behind the text, and whether it is not the page's */
	int16_t form;
	int32_t link;
	int32_t cell;		/* in a table cell: the items there were when it began, else -1 */
	uint8_t noscript;	/* in <noscript> */
	uint8_t data;		/* in a table of data: one with a border, a caption or heading cells */
	uint8_t out_link;	/* left out by the reader view, and in a link */
	uint8_t out_frame;	/* outside the main part, in a header or what is named as furniture */
} State;

/* State.hidden: out of sight, or left out by the reader view. Text the
 * reader view leaves out is counted, and the elements are followed. */
enum {
	H_SHOWN,
	H_HIDDEN,	/* as the page asks */
	H_OUT,		/* reader view: before or after the page's main part */
	H_DROP,		/* reader view: furniture by its kind or its role */
	H_NAMED,	/* by its name: its first heading is shown all the same */
	H_HEAD		/* a header of a page with no main part: so are its headings */
};

typedef struct {
	uint16_t tag;
	int8_t after;		/* the break at its end: -2 as its kind has, -1 none, else this many pixels */
	uint8_t table;		/* it began a table's frame (a WI_TABLE) */
	State saved;
	/* When it began, for the reader view: the items there were, the
	 * text set so far, how much of it in links, the links and the
	 * headings. */
	int32_t first;
	uint32_t text0, linked0, noscript0;
	uint16_t links0, heads0;
	/* Left out for its name: its number among those (from 1), and the
	 * text outside links that was left out before it. */
	uint16_t named;
	uint32_t plain0;
} Open;

typedef struct {
	const unsigned char *name, *val;
	int nlen, vlen;
} Attr;

typedef struct {
	WebDoc *d;
	const unsigned char *p, *end;
	int latin;
	State st;
	Open stack[STACK];
	CssNode nodes[STACK];	/* the open elements as selectors see them */
	CssNode prev[STACK + 1][CSS_PREV];	/* at each depth, the elements before, nearest first */
	uint8_t nprev[STACK + 1];
	uint16_t nsib[STACK + 1];	/* elements so far at each depth */
	int depth, overflow;
	uint16_t over[OVER];	/* the first elements opened with the stack full */
	CssCascade css;
	CssSheet *own[16];	/* the page's own <style> sheets */
	int n_own;
	long own_left;		/* bytes they may still take, all together */
	int page_bg;		/* <html> or <body> has chosen the page's background */
	int page_file;		/* the page is a file of this computer */
	uint8_t text_ink, link_ink;
	int ol[LISTS];
	int want_space;		/* blanks were read: one belongs before the next character */
	int line_start;		/* nothing on this line yet */
	int run;		/* the text item being added to, or -1 */
	int cells;		/* in this table row so far */
	int tables;		/* tables open */
	int row_top;		/* the row's cells sit at its top */
	int table_center;	/* the table opening was inside <center> */
	int col;		/* in a <pre> line, for tabs */
	Attr attrs[ATTRS];
	int n_attrs;
	/* text gathered for a title, an option, a text area or a button */
	int capture;
	char cap[CAPTURE];
	int cap_n, cap_space;
	int select;		/* the open <select>'s control, or -1 */
	int control;		/* the control a capture fills */
	uint32_t opt_value;
	int opt_has_value, opt_selected;
	/* The reader view (reader_part): 0 not asked for; 1 the page marks
	 * no main part, and furniture is left out wherever it is; 2 only the
	 * main part is kept. */
	int reader;
	int enter;		/* the next element pushed is shown: State.hidden to go back to after it */
	/* scan_sheets is to look for a main part: it found <main> or
	 * role=main; the <article>s that are in no other, and how deep in
	 * them it is */
	int seek_main, has_main, articles, article_depth;
	int article_main;	/* the one <article> is the main part: the page has no <main> */
	int no_pics;		/* pictures wait for a click */
	uint32_t text_n, linked_n;	/* characters of text set, and those of them in links */
	uint32_t noscript_n;	/* those in <noscript> */
	uint16_t links_n, heads_n;	/* links, and headings of the first three ranks, among what is set */
	long left_out;		/* characters the reader view left out, */
	long plain_out;		/* those of them outside links, */
	long beside;		/* and those of them that are neither furniture's nor a header's */
	/* Elements left out for their names (not those in others left out):
	 * how many so far, which one to let be (or -1), and the one that
	 * held the most text outside links. */
	int named_n, named_skip, named_most;
	long named_held;
	int scripts;		/* <script> and <noscript> elements */
	int out_n;		/* elements the reader view left out, whatever they held */
	int links_out;		/* links left out */
	int headings;		/* headings, shown or not */
} Parser;

static int is_space(uint32_t c) { return c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f'; }

static const Attr *attr(const Parser *P, const char *name)
{
	int n = (int)strlen(name);
	for (int i = 0; i < P->n_attrs; i++)
		if (P->attrs[i].nlen == n && !strncasecmp((const char *)P->attrs[i].name, name, (size_t)n)) return &P->attrs[i];
	return NULL;
}

/* An attribute's value without its entities, as UTF-8 or as MacRoman.
 * Returns its length; out always ends with a NUL. */
static int attr_text(const Parser *P, const Attr *a, char *out, int size, int mac)
{
	int n = 0;
	if (!a || size < 5) {
		if (size) out[0] = 0;
		return 0;
	}
	const unsigned char *p = a->val, *end = a->val + a->vlen;
	while (p < end && n < size - 5) {
		uint32_t c = next_char(&p, end, P->latin, 1);
		if (mac) {
			int m = c == '\n' || c == '\t' || c == '\r' ? ' ' : to_mac(c);
			if (m) out[n++] = (char)m;
		} else if (c >= 32 && c != 127) n += put_utf8(out + n, c);
	}
	out[n] = 0;
	return n;
}

static int attr_is(const Parser *P, const char *name, const char *value)
{
	const Attr *a = attr(P, name);
	size_t n = strlen(value);
	return a && (size_t)a->vlen == n && !strncasecmp((const char *)a->val, value, n);
}

/* A whole number of pixels, or 0 (also for "50%"). */
static int attr_int(const Parser *P, const char *name)
{
	const Attr *a = attr(P, name);
	if (!a) return 0;
	long v = 0;
	int i = 0;
	while (i < a->vlen && isdigit(a->val[i]) && v < 100000) v = v * 10 + (a->val[i++] - '0');
	if (i < a->vlen && a->val[i] == '%') return 0;
	return v > 30000 ? 30000 : (int)v;
}

/* Is the width or height stated, in pixels, and three or less? What is
 * given no size is not there to be seen. */
static int attr_tiny(const Parser *P, const char *name)
{
	const Attr *a = attr(P, name);
	int i = 0, v = 0;
	if (!a) return 0;
	while (i < a->vlen && isdigit(a->val[i]) && v < 1000) v = v * 10 + (a->val[i++] - '0');
	return i && v <= 3 && !(i < a->vlen && a->val[i] == '%');
}

static uint32_t attr_str(Parser *P, const char *name, int mac)
{
	char buf[WEB_URL_MAX];
	int n = attr_text(P, attr(P, name), buf, sizeof buf, mac);
	return pool_str(P->d, buf, (size_t)n);
}

/* ------------------------------------------------------------ emitting */


/* Text the page has coloured nearly as its background is coloured is
 * shown in black or white instead: often the background is a picture
 * Expedition does not draw. */
static int legible(int ink, int bg)
{
	int a = web_lum(ink), b = web_lum(bg);
	if (abs(a - b) >= 72) return ink;
	return b >= 128 ? C_BLACK : C_WHITE;
}

/* How text added now looks. */
static void look(const Parser *P, uint16_t *style, uint8_t *ink, uint8_t *bg)
{
	uint16_t st = P->st.style & (uint16_t)~(WS_BIG | WS_BG);
	if (P->st.size >= 150) st |= WS_BIG;
	if (P->st.paint) st |= WS_BG;
	int k = P->st.has_ink ? P->st.ink : P->st.link >= 0 ? P->link_ink : P->text_ink;
	*style = st;
	*ink = (uint8_t)legible(k, P->st.bg);
	*bg = P->st.bg;
}

static WebItem *add_item(Parser *P, int kind)
{
	WebDoc *d = P->d;
	P->run = -1;
	if (!ROOM(d, d->items, d->n_items, d->cap_items)) return NULL;
	WebItem *it = &d->items[d->n_items++];
	memset(it, 0, sizeof *it);
	it->kind = (uint8_t)kind;
	look(P, &it->style, &it->ink, &it->bg);
	it->indent = P->st.indent;
	it->link = P->st.link;
	it->ref = -1;
	return it;
}

/* The end of a block: what follows starts a new line, `space` pixels
 * down. Breaks that meet become one. */
static void brk(Parser *P, int space)
{
	WebDoc *d = P->d;
	if (P->st.hidden) return;
	/* A block that opens a table cell stays on the row's line. */
	if (P->st.cell == d->n_items) return;
	P->want_space = 0;
	P->line_start = 1;
	P->run = -1;
	P->col = 0;
	if (!d->n_items) return;
	WebItem *last = &d->items[d->n_items - 1];
	if (last->kind == WI_BREAK && !(last->style & WS_PRE)) {
		if (space > last->space) last->space = (uint8_t)space;
		return;
	}
	WebItem *it = add_item(P, WI_BREAK);
	if (it) {
		it->style = 0;
		it->space = (uint8_t)space;
	}
}

/* <br>, or the end of a line in <pre>. */
static void hard_break(Parser *P)
{
	if (P->st.hidden) return;
	WebItem *it = add_item(P, WI_BREAK);
	if (it) it->style = WS_PRE;
	P->want_space = 0;
	P->line_start = 1;
	P->col = 0;
}

/* One MacRoman character of the page's text. */
static void emit(Parser *P, int m)
{
	WebDoc *d = P->d;
	WebItem *it = P->run >= 0 ? &d->items[P->run] : NULL;
	uint16_t style;
	uint8_t ink, bg;
	look(P, &style, &ink, &bg);
	if (it && (it->style != style || it->ink != ink || it->bg != bg || it->link != P->st.link || it->indent != P->st.indent ||
		   it->text + it->len != d->pool_n)) it = NULL;
	if (!pool_room(d, 2)) return;
	if (!it) {
		if (!(it = add_item(P, WI_TEXT))) return;
		it->text = (uint32_t)d->pool_n;
		P->run = d->n_items - 1;
	}
	if (P->want_space) {
		d->pool[d->pool_n++] = ' ';
		it->len++;
		P->want_space = 0;
	}
	d->pool[d->pool_n++] = (char)m;
	it->len++;
	P->line_start = 0;
	P->text_n++;
	if (P->st.link >= 0) P->linked_n++;
	if (P->st.noscript) P->noscript_n++;
}

static void emit_str(Parser *P, const char *s)
{
	for (; *s; s++) {
		if (*s == ' ') P->want_space = !P->line_start;
		else emit(P, (unsigned char)*s);
	}
}

/* The way into a frame, which is another page: a link that reads
 * "[Frame]". Not for one that only counts readers (web_tracker), as for
 * pictures. The mark is Expedition's word and none of the page's: in
 * <noscript> it is not counted with what the page says there. */
static void emit_frame(Parser *P, const char *src)
{
	WebDoc *d = P->d;
	if (!strncasecmp(src, "about:", 6) || web_tracker(src) || !ROOM(d, d->links, d->n_links, d->cap_links)) return;
	uint32_t said = P->noscript_n;
	d->links[d->n_links] = pool_str(d, src, strlen(src));
	P->st.link = d->n_links++;
	emit_str(P, "[Frame]");
	P->noscript_n = said;
}

/* A thing that stands in the line like a word. */
static WebItem *emit_box(Parser *P, int kind, int ref)
{
	WebItem *it = add_item(P, kind);
	if (!it) return NULL;
	it->ref = ref;
	it->space = (uint8_t)(P->want_space && !P->line_start);
	P->want_space = 0;
	P->line_start = 0;
	return it;
}

static void cap_add(Parser *P, uint32_t c)
{
	if (is_space(c)) {
		P->cap_space = P->cap_n > 0;
		return;
	}
	int m = to_mac(c);
	if (!m) return;
	if (m == ' ') {
		P->cap_space = P->cap_n > 0;
		return;
	}
	if (P->cap_n + 2 >= CAPTURE) return;
	if (P->cap_space) P->cap[P->cap_n++] = ' ';
	P->cap_space = 0;
	P->cap[P->cap_n++] = (char)m;
}

static void text_char(Parser *P, uint32_t c)
{
	if (P->capture) {
		cap_add(P, c);
		return;
	}
	if (P->st.hidden || !P->st.size) {
		if (P->st.hidden >= H_OUT && c > ' ') {
			P->left_out++;
			if (!P->st.out_link) {
				P->plain_out++;
				if (P->st.hidden == H_OUT && !P->st.out_frame) P->beside++;
			}
		}
		return;
	}
	if (P->st.transform && c < 128 && isalpha((int)c)) c = (uint32_t)(P->st.transform == 1 ? toupper((int)c) : tolower((int)c));
	if (P->st.pre) {
		if (c == '\r') return;
		if (c == '\n') {
			hard_break(P);
			return;
		}
		if (c == '\t') {
			do emit(P, ' '); while (++P->col % 8);
			return;
		}
		int m = to_mac(c);
		if (m) {
			emit(P, m);
			P->col++;
		}
		return;
	}
	if (is_space(c)) {
		if (!P->line_start) P->want_space = 1;
		return;
	}
	int m = to_mac(c);
	if (m == ' ' || m == '\n' || m == '\t') {
		if (!P->line_start) P->want_space = 1;
	} else if (m) emit(P, m);
}

/* ------------------------------------------------------- open elements */

static void end_capture(Parser *P);

/* An element at `level` has ended: it is before what follows there. */
static void sibling(Parser *P, int level, const CssNode *n)
{
	if (level > STACK) return;
	memmove(&P->prev[level][1], &P->prev[level][0], (CSS_PREV - 1) * sizeof(CssNode));
	P->prev[level][0] = *n;
	if (P->nprev[level] < CSS_PREV) P->nprev[level]++;
	if (P->nsib[level] < 65535) P->nsib[level]++;
}

/* An element opened with the stack full is only counted, and the first
 * few remembered, so that their end tags can be told from the end of an
 * element on the stack. */
static void push_over(Parser *P, int tag)
{
	if (P->overflow < OVER) P->over[P->overflow] = (uint16_t)tag;
	P->overflow++;
}

/* 0 if there is no room: the element is only counted. */
static int push(Parser *P, int tag, const CssNode *node, int after)
{
	if (P->depth < STACK) {
		P->nprev[P->depth + 1] = 0;
		P->nsib[P->depth + 1] = 0;
		P->stack[P->depth].tag = (uint16_t)tag;
		P->stack[P->depth].after = (int8_t)after;
		P->stack[P->depth].table = 0;
		P->stack[P->depth].saved = P->st;
		P->stack[P->depth].first = P->d->n_items;
		P->stack[P->depth].text0 = P->text_n;
		P->stack[P->depth].linked0 = P->linked_n;
		P->stack[P->depth].noscript0 = P->noscript_n;
		P->stack[P->depth].links0 = P->links_n;
		P->stack[P->depth].heads0 = P->heads_n;
		P->stack[P->depth].named = 0;
		if (P->enter) {
			/* the main part, or a heading in what is left out: what
			 * follows it is left out again */
			P->stack[P->depth].saved.hidden = (uint8_t)P->enter;
			P->enter = 0;
		}
		if (node) P->nodes[P->depth] = *node;
		else {
			memset(&P->nodes[P->depth], 0, sizeof P->nodes[0]);
			P->nodes[P->depth].tag = (uint16_t)tag;
		}
		P->depth++;
		return 1;
	}
	push_over(P, tag);
	return 0;
}

/* What the end of an element leaves behind, once its state is undone.
 * `in` is the state inside it. */
static void after_end(Parser *P, int tag, const State *in, int after, int table)
{
	WebDoc *d = P->d;
	if (table) {
		P->tables--;
		WebItem *it = add_item(P, WI_TABLE_END);
		if (it) it->link = -1;
	}
	if (after >= 0) brk(P, after);
	if (tag >= T_OTHER || after == -1) {
		if (tag == T_SELECT) P->select = -1;
		return;
	}
	if (after >= 0) {
	} else if (tag == T_UL || tag == T_OL || tag == T_MENU || tag == T_DIR) brk(P, P->st.list ? 0 : 8);
	else if (tag_flags(tag) & TF_BLOCK) brk(P, tags[tag - 1].after);
	else if (tag == T_TD || tag == T_TH) {
		/* The break after a cell's last block would part it from the
		 * next cell of its row. */
		WebItem *last = d->n_items ? &d->items[d->n_items - 1] : NULL;
		if (!in->hidden && in->cell >= 0 && d->n_items > in->cell && last->kind == WI_BREAK && !(last->style & WS_PRE)) {
			d->n_items--;
			P->line_start = 0;
		}
		P->run = -1;
	}
	else if (tag == T_SELECT) P->select = -1;
}

/* ----------------------------------------------------- the reader view */

/*
 * The reader view shows what a page is about and leaves its furniture
 * out. It is decided as the page is read, with no tree: an element that
 * is furniture is not set at all (reader_part), and a block that turns
 * out at its end to be mostly links is taken off the end of the item list
 * again (reader_end). Text left out is counted, so that web_parse can
 * tell when too little was kept and read the page again with less left
 * out.
 */
enum { R_NONE, R_MAIN, R_DROP, R_NAMED, R_HEAD };
enum {
	READ_MIN = 200,		/* characters: with fewer kept, the view is of no use */
	READ_FORM = 300,	/* a form with less text than this is furniture */
	READ_LINKS = 3,		/* a list needs this many links to be a list of links, */
	READ_BLOCK = 5,		/* and another block this many */
	READ_TITLE = 12		/* characters of the page's title that make a headline */
};

/* Is `word` one of the names (parted by blanks) of a class? */
static int has_name(const Attr *a, const char *word)
{
	int n = (int)strlen(word);
	for (int i = 0; a && i + n <= a->vlen; i++)
		if ((!i || is_space(a->val[i - 1])) && !strncasecmp((const char *)a->val + i, word, (size_t)n) &&
		    (i + n == a->vlen || is_space(a->val[i + n]))) return 1;
	return 0;
}

/* What an element is to the reader view: the page's main part; furniture
 * by its kind or its role (R_DROP) or by the name its class or id gives
 * it (R_NAMED), always left out; or a header, left out unless it is in
 * the main part (where it holds the title). <main> and role=main mark
 * the main part, and <article> does where the page has neither and only
 * one of it. A heading is never furniture. An id counts only on the
 * elements pages are built of, and not where the class says that the
 * element is a section of the text: there it is made from a title
 * ("Related work", "Cookies"). */
static int reader_part(const Parser *P, int tag)
{
	static const struct { const char *role; uint8_t part; } roles[] = {
		{ "main", R_MAIN }, { "navigation", R_DROP }, { "complementary", R_DROP }, { "contentinfo", R_DROP },
		{ "search", R_DROP }, { "banner", R_HEAD }
	};
	if (tag == T_HTML || tag == T_BODY || tag_flags(tag) & TF_VOID || tag == T_TEXTAREA || tag == T_BUTTON) return R_NONE;
	if (tag == T_MAIN || (tag == T_ARTICLE && P->article_main)) return R_MAIN;
	if (tag == T_NAV || tag == T_ASIDE || tag == T_FOOTER) return R_DROP;
	if (tag == T_HEADER) return R_HEAD;
	const Attr *a = P->n_attrs ? attr(P, "role") : NULL;
	for (unsigned i = 0; a && i < sizeof roles / sizeof roles[0]; i++)
		if ((size_t)a->vlen == strlen(roles[i].role) && !strncasecmp((const char *)a->val, roles[i].role, (size_t)a->vlen))
			return roles[i].part;
	if (!P->n_attrs || (tag >= T_H1 && tag <= T_H6)) return R_NONE;
	const Attr *cls = attr(P, "class");
	if (cls && web_furniture((const char *)cls->val, (size_t)cls->vlen)) return R_NAMED;
	if (tag != T_DIV && tag != T_UL && tag != T_OL && tag != T_DL && tag != T_TABLE && tag != T_TD && tag != T_FORM) return R_NONE;
	if (has_name(cls, "section")) return R_NONE;
	a = attr(P, "id");
	return a && web_furniture((const char *)a->val, (size_t)a->vlen) ? R_NAMED : R_NONE;
}

/* The end of an element in the reader view of a page that marks no main
 * part. A list, a table or a cell whose text is mostly links (three
 * quarters of it, in three links or more; five for other blocks, which
 * may be a picture's caption) is a menu or a list of other pages, and a
 * form with little text is a search field or a sign-up: what it set is
 * taken off the list again, with its pictures. An emptied table cell
 * keeps its place in the row, as narrow as it can be. A table of data
 * and what is in it are let be, and so are a block of pictures without
 * words, a block with a heading of the first three ranks in it, which
 * may be the page's title with a line of links under it, and a block
 * that begins with the words of the page's <title>. */
static void reader_end(Parser *P, Open *o, const State *in)
{
	WebDoc *d = P->d;
	int first = o->first, least = READ_LINKS;
	if (P->reader != 1 || in->hidden || in->data) return;
	switch (o->tag) {
	case T_TD: case T_TH:
		first = in->cell;
		break;
	case T_UL: case T_OL: case T_MENU: case T_DIR: case T_DL: case T_TABLE: case T_FORM: break;
	case T_DIV: case T_SECTION: case T_P: case T_CENTER: case T_DETAILS:
		least = READ_BLOCK;
		break;
	default: return;
	}
	if (first < 0 || first >= d->n_items || P->text_n < o->text0 || P->linked_n < o->linked0 || P->noscript_n < o->noscript0 ||
	    P->links_n < o->links0 || P->heads_n != o->heads0) return;
	uint32_t text = P->text_n - o->text0, linked = P->linked_n - o->linked0;
	int links = P->links_n - o->links0, controls = 0;
	if (o->tag == T_FORM ? text >= READ_FORM : links < least || !text || linked < text - text / 4) return;
	/* nor is what begins as the page's <title> does: its headline, where
	 * that is a link and no heading */
	for (int i = first; d->title[0] && i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		size_t tn = strlen(d->title), same = it->len < tn ? it->len : tn;
		if (it->kind != WI_TEXT) continue;
		if (same >= READ_TITLE && it->text + it->len <= d->pool_n && !memcmp(d->pool + it->text, d->title, same)) return;
		break;
	}
	for (int i = d->n_items - 1; i >= first; i--) {
		controls += d->items[i].kind == WI_CONTROL;
		if (d->items[i].kind == WI_IMAGE && d->items[i].ref >= 0 && d->items[i].ref < d->n_images)
			d->n_images = d->items[i].ref;	/* its pictures are not to be fetched: they are the last ones */
	}
	for (int i = d->n_anchors - 1; i >= 0 && d->anchors[i].item > first; i--) d->anchors[i].item = first;
	d->n_items = first;
	if (o->table) {
		o->table = 0;
		P->tables--;
	}
	/* an emptied cell asks for no width either */
	if ((o->tag == T_TD || o->tag == T_TH) && first > 0 && d->items[first - 1].kind == WI_CELL) d->items[first - 1].len = 0;
	P->left_out += text + controls + 1;
	P->plain_out += text - linked;
	P->noscript_n = o->noscript0;
	P->text_n = o->text0;
	P->linked_n = o->linked0;
	P->links_n = o->links0;
	P->run = -1;
	P->want_space = 0;
	P->line_start = !first || first == P->st.cell || d->items[first - 1].kind == WI_BREAK;
}

/* An element left out for its name has ended, or the page has: was it
 * the one that held the most text? web_parse lets that one be if it was
 * most of the page. */
static void named_end(Parser *P, const Open *o)
{
	long held = P->plain_out - (long)o->plain0;
	if (!o->named || held <= P->named_held) return;
	P->named_held = held;
	P->named_most = o->named - 1;
}

static void pop_to(Parser *P, int depth)
{
	while (P->depth > depth) {
		Open *o = &P->stack[--P->depth];
		sibling(P, P->depth, &P->nodes[P->depth]);
		State in = P->st;
		P->st = o->saved;
		if (P->reader == 1) reader_end(P, o, &in);
		if (o->named) named_end(P, o);
		/* A link outside the main part that the main part did not
		 * begin in led nowhere: its address is given back. */
		if (o->tag == T_A && in.hidden >= H_OUT && in.link >= 0 && in.link != P->st.link && in.link == P->d->n_links - 1 &&
		    P->d->n_items == o->first) {
			WebDoc *d = P->d;
			uint32_t at = d->links[in.link];
			if (at && at + strlen(d->pool + at) + 1 == d->pool_n) d->pool_n = at;
			d->n_links--;
		}
		/* the main part, or a heading shown where the rest is not:
		 * its end parts it from what is shown next */
		uint8_t out = !in.hidden && P->st.hidden >= H_OUT ? P->st.hidden : 0;
		if (out) P->st.hidden = H_SHOWN;
		after_end(P, o->tag, &in, o->after, o->table);
		if (out) P->st.hidden = out;
	}
}

/* The nearest open `tag`, or -1. The search stops at any of stop[]. */
static int find(const Parser *P, int tag, const uint8_t *stop)
{
	for (int i = P->depth - 1; i >= 0; i--) {
		int t = P->stack[i].tag;
		if (t == tag) return i;
		if (stop)
			for (const uint8_t *s = stop; *s; s++)
				if (t == *s) return -1;
	}
	return -1;
}

static const uint8_t stop_cell[] = { T_TD, T_TH, T_TABLE, T_CAPTION, T_BUTTON, 0 };
static const uint8_t stop_list[] = { T_UL, T_OL, T_MENU, T_DIR, T_TABLE, T_TD, T_TH, 0 };
static const uint8_t stop_dl[] = { T_DL, T_TABLE, T_TD, T_TH, 0 };
static const uint8_t stop_table[] = { T_TABLE, 0 };
static const uint8_t stop_row[] = { T_TR, T_TABLE, 0 };

static void close_if_open(Parser *P, int tag, const uint8_t *stop)
{
	int i = find(P, tag, stop);
	if (i >= 0) pop_to(P, i);
}

/* ------------------------------------------------------------ elements */

static void add_anchor(Parser *P, const Attr *a)
{
	WebDoc *d = P->d;
	char name[128];
	if (!a || !a->vlen || d->n_anchors >= MAX_ANCHORS) return;
	int n = attr_text(P, a, name, sizeof name, 0);
	if (!n || !ROOM(d, d->anchors, d->n_anchors, d->cap_anchors)) return;
	uint32_t at = pool_str(d, name, (size_t)n);
	if (!at) return;
	d->anchors[d->n_anchors].name = at;
	d->anchors[d->n_anchors++].item = d->n_items;
}

static int add_control(Parser *P, int type)
{
	WebDoc *d = P->d;
	if (!ROOM(d, d->controls, d->n_controls, d->cap_controls)) return -1;
	WebControl *c = &d->controls[d->n_controls];
	memset(c, 0, sizeof *c);
	c->type = (uint8_t)type;
	c->form = P->st.form;
	c->name = attr_str(P, "name", 0);
	c->opt_sel = -1;
	if (type == WC_TEXT || type == WC_PASSWORD) {
		if (d->used + WEB_FIELD_MAX > d->max || !(c->edit = calloc(1, WEB_FIELD_MAX))) {
			d->partial = 1;
			return -1;
		}
		d->used += WEB_FIELD_MAX;
	}
	return d->n_controls++;
}

static void do_image(Parser *P)
{
	WebDoc *d = P->d;
	static const char *const lazy[] = { "src", "data-src", "data-lazy-src", "data-original" };
	char src[WEB_URL_MAX], alt[160];
	int n = 0, w = attr_int(P, "width"), h = attr_int(P, "height");
	for (int i = 0; i < 4 && (!n || !strncasecmp(src, "data:", 5)); i++) n = attr_text(P, attr(P, lazy[i]), src, sizeof src, 0);
	if (!n || !strncasecmp(src, "data:", 5)) n = 0;
	int an = attr_text(P, attr(P, "alt"), alt, sizeof alt, 1);
	/* One or two pixels are there to count readers, not to be seen. */
	if ((w && w <= 3) || (h && h <= 3)) return;
	if (!n && !an) return;
	/* nor are those that only tell a third party who reads the page */
	if (n && web_tracker(src)) return;
	if (!ROOM(d, d->images, d->n_images, d->cap_images)) return;
	WebImage *im = &d->images[d->n_images];
	memset(im, 0, sizeof *im);
	im->src = pool_str(d, src, (size_t)n);
	im->alt = pool_str(d, alt, (size_t)an);
	im->attr_w = (int16_t)w;
	im->attr_h = (int16_t)h;
	/* Formats Expedition has no decoder for are not worth the fetch. */
	size_t pn = strcspn(src, "?#");
	const char *bad[] = { ".svg", ".webp", ".avif", ".svgz" };
	for (int i = 0; i < 4; i++) {
		size_t bn = strlen(bad[i]);
		if (pn >= bn && !strncasecmp(src + pn - bn, bad[i], bn)) im->state = WIMG_BAD;
	}
	if (!n || d->n_images >= MAX_IMAGES) im->state = WIMG_BAD;
	if (P->no_pics && im->state == WIMG_WAIT) im->state = WIMG_OFF;
	emit_box(P, WI_IMAGE, d->n_images++);
}

static void do_input(Parser *P, int seen)
{
	WebDoc *d = P->d;
	char type[16], buf[WEB_FIELD_MAX];
	attr_text(P, attr(P, "type"), type, sizeof type, 0);
	for (char *t = type; *t; t++) *t = (char)tolower((unsigned char)*t);
	int kind = WC_TEXT;
	if (!strcmp(type, "hidden")) kind = WC_HIDDEN;
	else if (!strcmp(type, "password")) kind = WC_PASSWORD;
	else if (!strcmp(type, "submit") || !strcmp(type, "image")) kind = WC_SUBMIT;
	else if (!strcmp(type, "checkbox")) kind = WC_CHECK;
	else if (!strcmp(type, "radio")) kind = WC_RADIO;
	else if (!strcmp(type, "button") || !strcmp(type, "reset") || !strcmp(type, "file")) return;
	if (kind != WC_HIDDEN && P->st.hidden) return;
	/* A check box that only opens a menu for a style sheet. */
	if (kind == WC_CHECK && attr_is(P, "role", "button")) return;
	int i = add_control(P, kind);
	if (i < 0) return;
	WebControl *c = &d->controls[i];
	int n = attr_text(P, attr(P, "value"), buf, sizeof buf, 1);
	if (c->edit) memcpy(c->edit, buf, (size_t)n + 1);
	else if (kind == WC_SUBMIT) {
		if (!n) n = attr_text(P, attr(P, "alt"), buf, sizeof buf, 1);
		c->label = n ? pool_str(d, buf, (size_t)n) : pool_str(d, "Submit", 6);
		c->value = c->label;
	} else c->value = n ? pool_str(d, buf, (size_t)n) : kind == WC_HIDDEN ? 0 : pool_str(d, "on", 2);
	c->checked = attr(P, "checked") != NULL;
	if (kind == WC_TEXT || kind == WC_PASSWORD) {
		int size = attr_int(P, "size");
		c->width = (int16_t)(size ? size * 7 + 10 : 150);
		if (c->width < 40) c->width = 40;
	}
	if (kind != WC_HIDDEN && seen) emit_box(P, WI_CONTROL, i);
}

static void begin_capture(Parser *P, int tag)
{
	P->capture = tag;
	P->cap_n = P->cap_space = 0;
}

static void end_capture(Parser *P)
{
	WebDoc *d = P->d;
	int tag = P->capture;
	P->capture = 0;
	P->cap[P->cap_n] = 0;
	WebControl *c = P->control >= 0 && P->control < d->n_controls ? &d->controls[P->control] : NULL;
	if (tag == T_TITLE) {
		if (!d->title[0]) snprintf(d->title, sizeof d->title, "%.*s", (int)sizeof d->title - 1, P->cap);
	} else if (tag == T_OPTION && P->select >= 0) {
		WebControl *sel = &d->controls[P->select];
		if (!ROOM(d, d->options, d->n_options, d->cap_options)) return;
		WebOption *o = &d->options[d->n_options];
		o->label = pool_str(d, P->cap, (size_t)P->cap_n);
		o->value = P->opt_has_value ? P->opt_value : o->label;
		if (!sel->opt_count) sel->opt_first = d->n_options;
		if (P->opt_selected) sel->opt_sel = sel->opt_count;
		sel->opt_count++;
		d->n_options++;
	} else if (tag == T_TEXTAREA && c && c->edit) {
		snprintf(c->edit, WEB_FIELD_MAX, "%.*s", WEB_FIELD_MAX - 1, P->cap);
	} else if (tag == T_BUTTON && c) {
		c->label = P->cap_n ? pool_str(d, P->cap, (size_t)P->cap_n) : pool_str(d, "Submit", 6);
		if (!P->st.hidden) emit_box(P, WI_CONTROL, P->control);
	}
	P->control = -1;
}

/* <meta http-equiv="refresh" content="0; url=...">: a page that only
 * sends the reader on. Longer waits are for pages that renew themselves. */
static void do_meta(Parser *P)
{
	WebDoc *d = P->d;
	char content[WEB_URL_MAX];
	if (!attr_is(P, "http-equiv", "refresh") || d->refresh[0]) return;
	attr_text(P, attr(P, "content"), content, sizeof content, 0);
	char *p = content;
	long wait = strtol(p, &p, 10);
	while (*p == ' ' || *p == ';' || *p == ',') p++;
	if (wait > 5 || strncasecmp(p, "url", 3)) return;
	p += 3;
	while (*p == ' ') p++;
	if (*p != '=') return;
	p++;
	while (*p == ' ' || *p == '\'' || *p == '"') p++;
	size_t n = strcspn(p, "'\"");
	p[n] = 0;
	web_url_resolve(d->base, p, d->refresh, sizeof d->refresh);
}


/* -------------------------------------------------------------- style */

#define HAS(cs, p) ((cs)->set >> (p) & 1)
#define VAL(cs, p) (HAS(cs, p) ? (cs)->v[p] : 0)

/* What the sheets and the style attribute make of the element. */
static void style_of(Parser *P, int tag, CssNode *node, CssStyle *cs)
{
	cs->set = 0;
	memset(node, 0, sizeof *node);
	node->tag = (uint16_t)tag;
	node->index = P->depth <= STACK ? (uint16_t)(P->nsib[P->depth] + 1) : 0;
	if (P->css.n) {
		const Attr *a = attr(P, "id");
		if (a && a->vlen) node->id = css_hash((const char *)a->val, (size_t)a->vlen);
		if ((a = attr(P, "class"))) {
			const unsigned char *c = a->val, *e = a->val + a->vlen;
			while (c < e && node->ncls < CSS_CLASSES) {
				while (c < e && is_space(*c)) c++;
				const unsigned char *w = c;
				while (c < e && !is_space(*c)) c++;
				if (c > w) node->cls[node->ncls++] = css_hash((const char *)w, (size_t)(c - w));
			}
		}
		node->link = tag == T_A && attr(P, "href");
		CssAttr at[ATTRS];
		for (int i = 0; i < P->n_attrs; i++) {
			const Attr *x = &P->attrs[i];
			at[i].name = css_hash_lower((const char *)x->name, (size_t)x->nlen);
			at[i].val = css_hash_lower((const char *)x->val, (size_t)x->vlen);
			at[i].raw = (const char *)x->val;
			at[i].rawn = x->vlen;
			/* a few for the rules about what it encloses */
			if (node->nattr < CSS_NODE_ATTRS && !(x->nlen == 5 && !strncasecmp((const char *)x->name, "class", 5)) &&
			    !(x->nlen == 5 && !strncasecmp((const char *)x->name, "style", 5)) &&
			    !(x->nlen == 2 && !strncasecmp((const char *)x->name, "id", 2))) {
				node->attr[node->nattr].name = at[i].name;
				node->attr[node->nattr++].val = at[i].val;
			}
		}
		int depth = P->depth < STACK ? P->depth : STACK;
		CssTree tree = { P->nodes, depth, (const CssNode (*)[CSS_PREV])P->prev, P->nprev };
		css_match(&P->css, node, at, P->n_attrs, &tree, cs);
	}
	const Attr *a = attr(P, "style");
	if (a && a->vlen) css_inline(&P->css, (const char *)a->val, (size_t)a->vlen, cs);
}

/* Out of sight: display: none, and the ways pages hide text that only
 * screen readers are to read (a box of one pixel, far off to the left). */
static int css_hides(const CssStyle *cs)
{
	if (!cs->set) return 0;
	if (VAL(cs, CP_DISPLAY) == D_NONE || VAL(cs, CP_VIS)) return 1;
	if (VAL(cs, CP_POS) && (VAL(cs, CP_TINY_W) || VAL(cs, CP_TINY_H) || VAL(cs, CP_CLIP) || VAL(cs, CP_OFF))) return 1;
	if (VAL(cs, CP_OVERFLOW) && VAL(cs, CP_TINY_H)) return 1;
	return VAL(cs, CP_INDENT_OFF);
}

/* width="300" or width="80%": pixels, or minus the percentage. */
static int width_attr(const Parser *P)
{
	const Attr *a = attr(P, "width");
	if (!a) return 0;
	int v = 0, i = 0;
	while (i < a->vlen && isdigit(a->val[i]) && v < 10000) v = v * 10 + (a->val[i++] - '0');
	if (i < a->vlen && a->val[i] == '%') return v > 100 ? -100 : -v;
	return v;
}

/* A style in one of the families (FAM_SANS, FAM_SERIF, FAM_MONO). */
static uint16_t family(uint16_t style, int fam)
{
	return (uint16_t)((style & ~WS_FAMILY) | (fam == FAM_SERIF ? WS_SERIF : fam == FAM_MONO ? WS_MONO : 0));
}

/* How each kind of element looks unless the page says otherwise. */
static void defaults(Parser *P, int tag)
{
	State *st = &P->st;
	switch (tag) {
	case T_H1: st->size = 200; st->style |= WS_BOLD; break;
	case T_H2: st->size = 150; break;
	case T_H3: case T_H4: case T_H5: case T_H6: case T_B: case T_STRONG: case T_TH: case T_DT:
	case T_CAPTION: case T_LEGEND: case T_SUMMARY:
		st->style |= WS_BOLD;
		break;
	case T_I: case T_EM: case T_CITE: case T_VAR: case T_DFN: case T_ADDRESS: st->style |= WS_ITALIC; break;
	case T_U: case T_INS: st->style |= WS_UNDER; break;
	case T_S: case T_STRIKE: case T_DEL: st->style |= WS_STRIKE; break;
	case T_CENTER: st->style = (uint16_t)((st->style & ~WS_RIGHT) | WS_CENTER); break;
	default: break;
	}
	/* a heading cell and a caption are centred, as other browsers do */
	switch (tag) {
	case T_TH: case T_CAPTION:
		st->style = (uint16_t)((st->style & ~WS_RIGHT) | WS_CENTER);
		/* its table is one of data, from here on */
		for (int t = find(P, T_TABLE, NULL), i = P->depth - 1; t >= 0 && i > t; i--) P->stack[i].saved.data = st->data = 1;
		break;
	case T_NOSCRIPT:
		st->noscript = 1;
		P->scripts++;
		break;
	case T_SMALL: st->size = (uint16_t)(st->size * 83 / 100); break;
	case T_BIG: st->size = (uint16_t)(st->size * 117 / 100); break;
	case T_PRE: case T_LISTING: case T_XMP: case T_PLAINTEXT:
		st->pre = 1;
		st->style = family(st->style, FAM_MONO) | WS_PRE;
		break;
	case T_CODE: case T_KBD: case T_SAMP: case T_TT:
		st->style = family(st->style, FAM_MONO);
		break;
	case T_BLOCKQUOTE: case T_DD:
		if (st->indent + 5 <= MAX_INDENT) st->indent += 5;
		break;
	case T_UL: case T_OL: case T_MENU: case T_DIR:
		if (st->indent + 5 <= MAX_INDENT) st->indent += 5;
		st->list = tag == T_OL ? LIST_OL : LIST_UL;
		if (st->depth < LISTS - 1) st->depth++;
		P->ol[st->depth] = attr(P, "start") ? attr_int(P, "start") : 1;
		break;
	case T_LI:
		if (!st->list && st->indent + 5 <= MAX_INDENT) st->indent += 5;
		break;
	case T_TABLE:
		/* <center> centres the table, not what its cells hold */
		P->table_center = (st->style & WS_CENTER) != 0;
		st->style &= (uint16_t)~(WS_CENTER | WS_RIGHT);
		st->cell = -1;
		st->data = attr_int(P, "border") > 0;
		P->cells = 0;
		break;
	case T_TR: P->cells = 0; break;
	case T_A:
		/* a link has the link colour, not that of the text around it */
		if (attr(P, "href")) st->has_ink = 0;
		break;
	}
}

static void set_bg(Parser *P, int tag, int c)
{
	if (c < 0) return;
	if ((tag == T_HTML || tag == T_BODY) && !P->page_bg) {
		P->d->bg = (uint8_t)c;
		P->page_bg = 1;
		P->st.paint = 0;
	} else {
		/* A shade close to the page's is left out: drawn behind each word
		 * it looks like marking, not like the box the page meant. */
		int diff = web_lum(c) - web_lum(P->d->bg);
		P->st.paint = c != P->d->bg && (diff > 40 || diff < -40 || abs(desk_palette[c][2] - desk_palette[c][0]) > 60);
		if (!P->st.paint && diff > -40 && diff < 40) return;
	}
	P->st.bg = (uint8_t)c;
}

static int attr_color(const Parser *P, const char *name)
{
	char buf[40];
	const Attr *a = attr(P, name);
	if (!a || !attr_text(P, a, buf, sizeof buf, 0)) return -1;
	return css_color_attr(buf);
}

/* What the attributes of old pages say: align, bgcolor, <font>. */
static void presentation(Parser *P, int tag, unsigned flags)
{
	State *st = &P->st;
	const Attr *al = attr(P, "align");
	/* A table's align places the table, not what is in it. */
	if (al && tag != T_TABLE && flags & (TF_BLOCK | TF_TABLE)) {
		st->style &= (uint16_t)~(WS_CENTER | WS_RIGHT);
		if (attr_is(P, "align", "center") || attr_is(P, "align", "middle")) st->style |= WS_CENTER;
		else if (attr_is(P, "align", "right")) st->style |= WS_RIGHT;
	}
	int c;
	switch (tag) {
	case T_FONT: {
		if ((c = attr_color(P, "color")) >= 0) {
			st->has_ink = 1;
			st->ink = (uint8_t)c;
		}
		char face[120];
		int fam;
		if (attr_text(P, attr(P, "face"), face, sizeof face, 0) && (fam = css_family(face)) >= 0)
			st->style = family(st->style, fam);
		char sz[8];
		if (attr_text(P, attr(P, "size"), sz, sizeof sz, 0)) {
			static const uint16_t sizes[8] = { 63, 63, 83, 100, 117, 150, 200, 300 };
			int n = atoi(sz);
			if (sz[0] == '+' || sz[0] == '-') n += 3;
			st->size = sizes[n < 1 ? 1 : n > 7 ? 7 : n];
		}
		break;
	}
	case T_BODY:
		set_bg(P, tag, attr_color(P, "bgcolor"));
		if ((c = attr_color(P, "text")) >= 0) P->text_ink = (uint8_t)c;
		if ((c = attr_color(P, "link")) >= 0) P->link_ink = (uint8_t)c;
		break;
	case T_TABLE: case T_TR: case T_TD: case T_TH:
		set_bg(P, tag, attr_color(P, "bgcolor"));
		break;
	}
}

/* The page's style, over the defaults. */
static void css_apply(Parser *P, int tag, const CssStyle *cs, int block)
{
	State *st = &P->st;
	const State *outer = P->depth ? &P->stack[P->depth - 1].saved : st;
	if (HAS(cs, CP_WEIGHT)) st->style = (uint16_t)(cs->v[CP_WEIGHT] ? st->style | WS_BOLD : st->style & ~WS_BOLD);
	if (HAS(cs, CP_FAMILY)) st->style = family(st->style, cs->v[CP_FAMILY]);
	if (HAS(cs, CP_SLANT)) st->style = (uint16_t)(cs->v[CP_SLANT] ? st->style | WS_ITALIC : st->style & ~WS_ITALIC);
	if (HAS(cs, CP_DECO)) {
		/* Lines drawn through or under text reach what is inside, and
		 * what is inside cannot take them away; but a link may lose
		 * its own. */
		int v = cs->v[CP_DECO];
		if (v & DECO_UNDER) st->style |= WS_UNDER;
		if (v & DECO_STRIKE) st->style |= WS_STRIKE;
		if (tag == T_A) st->style = (uint16_t)(v & DECO_UNDER ? st->style & ~WS_NOUNDER : st->style | WS_NOUNDER);
	}
	if (HAS(cs, CP_ALIGN) && block) {
		st->style &= (uint16_t)~(WS_CENTER | WS_RIGHT);
		if (cs->v[CP_ALIGN] == A_CENTER) st->style |= WS_CENTER;
		else if (cs->v[CP_ALIGN] == A_RIGHT) st->style |= WS_RIGHT;
	}
	if (HAS(cs, CP_SIZE)) {
		int v = cs->v[CP_SIZE];
		long size = v >= 0 ? v : (long)outer->size * -v / 100;
		st->size = (uint16_t)(size > 1000 ? 1000 : size);
	}
	if (HAS(cs, CP_WHITE)) {
		st->pre = (uint8_t)cs->v[CP_WHITE];
		st->style = (uint16_t)(st->pre ? st->style | WS_PRE : st->style & ~WS_PRE);
	}
	if (HAS(cs, CP_LIST)) st->nomark = (uint8_t)cs->v[CP_LIST];
	if (HAS(cs, CP_TRANSFORM)) st->transform = (uint8_t)cs->v[CP_TRANSFORM];
	if (HAS(cs, CP_COLOR) && cs->v[CP_COLOR] >= 0) {
		st->has_ink = 1;
		st->ink = (uint8_t)cs->v[CP_COLOR];
	}
	if (HAS(cs, CP_BG)) set_bg(P, tag, cs->v[CP_BG]);
	/* The left margin of lists and quotations, which pages often take
	 * away; other blocks keep the page's width. 40 pixels, a browser's
	 * usual indent, is 5 steps here. */
	if ((HAS(cs, CP_MARGIN) || HAS(cs, CP_PADDING)) &&
	    (tag == T_UL || tag == T_OL || tag == T_MENU || tag == T_DIR || tag == T_BLOCKQUOTE || tag == T_DD)) {
		int list = tag != T_BLOCKQUOTE && tag != T_DD;
		int m = HAS(cs, CP_MARGIN) ? cs->v[CP_MARGIN] : list ? 0 : 40;
		int p = HAS(cs, CP_PADDING) ? cs->v[CP_PADDING] : list ? 40 : 0;
		int steps = (m + p) / 8;
		steps = steps < 0 ? 0 : steps > 10 ? 10 : steps;
		st->indent = (uint8_t)(outer->indent + steps > MAX_INDENT ? MAX_INDENT : outer->indent + steps);
	}
}

/* A link begins: where it leads is kept, if there is room. */
static void begin_link(Parser *P)
{
	WebDoc *d = P->d;
	char buf[WEB_URL_MAX];
	P->st.link = -1;
	if (attr_text(P, attr(P, "href"), buf, sizeof buf, 0) && strncasecmp(buf, "javascript:", 11) &&
	    ROOM(d, d->links, d->n_links, d->cap_links)) {
		uint32_t at = pool_str(d, buf, strlen(buf));
		if (at) {
			d->links[d->n_links] = at;
			P->st.link = d->n_links++;
		}
	}
}

static void begin_form(Parser *P)
{
	WebDoc *d = P->d;
	if (!ROOM(d, d->forms, d->n_forms, d->cap_forms)) return;
	d->forms[d->n_forms].action = attr_str(P, "action", 0);
	d->forms[d->n_forms].post = attr_is(P, "method", "post");
	P->st.form = (int16_t)d->n_forms++;
}

/* An element where the reader view sets nothing. It is followed all the
 * same: the style sheets go by the elements that are open, and the main
 * part may begin inside it, though not inside a menu, a side bar or a
 * footer (a name alone does not rule it out: it may be the name of a
 * frame around the whole page). What reaches into the main part from
 * outside is kept: a link or a form around it, with the form's hidden
 * fields, and the colours of the page. Returns 1 if this is the main
 * part, or a heading that is shown where the rest is not, to be read as
 * any element is. */
static int reader_out(Parser *P, int tag, unsigned flags, int hides)
{
	CssNode node;
	CssStyle cs;
	int was = P->st.hidden;
	style_of(P, tag, &node, &cs);
	/* what is left out counts for something, though it has no words */
	P->left_out += tag == T_IMG || tag == T_INPUT || tag == T_SELECT || tag == T_TEXTAREA || tag == T_BUTTON;
	if (P->out_n < 1 << 30) P->out_n++;
	P->headings += tag >= T_H1 && tag <= T_H6;
	if (flags & TF_VOID || tag == T_INPUT) {
		sibling(P, P->depth, &node);
		if (tag == T_INPUT && P->st.form >= 0) do_input(P, 0);
		return 0;
	}
	int part = reader_part(P, tag);
	hides = hides || tag == T_SELECT || attr(P, "hidden") || css_hides(&cs);
	if (!hides && P->depth < STACK &&
	    ((was == H_OUT && part == R_MAIN) || (was == H_HEAD && tag >= T_H1 && tag <= T_H3) || (was == H_NAMED && tag == T_H1))) {
		P->st.hidden = H_SHOWN;
		P->enter = was;
		return 1;
	}
	int room = P->depth < STACK;	/* else the state would not be put back */
	push(P, tag, &node, -2);
	if (!room) return 0;
	if (hides) P->st.hidden = H_HIDDEN;
	else if (part == R_DROP) P->st.hidden = H_DROP;
	else if (tag == T_NOSCRIPT) {
		P->st.noscript = 1;
		P->scripts++;
	} else if (tag == T_A && attr(P, "href")) {
		P->st.out_link = 1;
		P->links_out++;
		if (was == H_OUT) begin_link(P);
	}
	if (hides || was != H_OUT) return 0;
	if (part == R_NAMED || part == R_HEAD) P->st.out_frame = 1;
	if (tag == T_FORM) begin_form(P);
	/* the page's colours, and those of what encloses the main part */
	if (tag == T_BODY) presentation(P, tag, flags);
	if (HAS(&cs, CP_COLOR) && cs.v[CP_COLOR] >= 0) {
		P->st.has_ink = 1;
		P->st.ink = (uint8_t)cs.v[CP_COLOR];
	}
	if (HAS(&cs, CP_BG)) set_bg(P, tag, cs.v[CP_BG]);
	return 0;
}

static void start_tag(Parser *P, int tag)
{
	WebDoc *d = P->d;
	unsigned flags = tag_flags(tag);
	char buf[WEB_URL_MAX];

	if (P->capture) {
		/* A new option ends the one before it. Other tags inside a
		 * title, a button or a text area are of no interest. */
		if (P->capture == T_OPTION && (tag == T_OPTION || tag == T_OPTGROUP)) end_capture(P);
		else return;
	}
	if (P->overflow && !(flags & TF_VOID)) {
		push_over(P, tag);
		return;
	}
	/* What does not belong in <head> ends it. */
	if (P->depth && P->stack[P->depth - 1].tag == T_HEAD && !(flags & TF_HEAD)) pop_to(P, P->depth - 1);

	switch (tag) {
	case T_TITLE:
		/* not the title of a drawing inside the page */
		if (find(P, T_SVG, NULL) < 0) begin_capture(P, T_TITLE);
		return;
	case T_META:
		do_meta(P);
		return;
	case T_BASE:
		if (attr_text(P, attr(P, "href"), buf, sizeof buf, 0)) {
			char base[WEB_URL_MAX];
			if (!web_url_resolve(d->base, buf, base, sizeof base) && web_url_scheme(base) != WEB_FILE)
				memcpy(d->base, base, sizeof base);
		}
		return;
	case T_BODY: {
		int html = find(P, T_HTML, NULL);
		pop_to(P, html < 0 ? 0 : html + 1);
		break;
	}
	case T_LI: close_if_open(P, T_LI, stop_list); break;
	case T_DT: case T_DD:
		close_if_open(P, T_DT, stop_dl);
		close_if_open(P, T_DD, stop_dl);
		break;
	case T_TR: close_if_open(P, T_TR, stop_table); break;
	case T_TD: case T_TH:
		close_if_open(P, T_TD, stop_row);
		close_if_open(P, T_TH, stop_row);
		break;
	case T_THEAD: case T_TBODY: case T_TFOOT:
		close_if_open(P, T_TR, stop_table);
		close_if_open(P, T_THEAD, stop_table);
		close_if_open(P, T_TBODY, stop_table);
		close_if_open(P, T_TFOOT, stop_table);
		break;
	case T_A: close_if_open(P, T_A, stop_cell); break;
	case T_OPTION: case T_OPTGROUP: close_if_open(P, T_OPTION, NULL); break;
	}
	if (flags & TF_BLOCK && tag != T_LI && tag != T_DT && tag != T_DD && tag != T_TR && tag != T_CAPTION)
		close_if_open(P, T_P, stop_cell);

	if (tag == T_OPTION) {
		if (P->select < 0) return;
		P->opt_has_value = attr(P, "value") != NULL;
		P->opt_value = attr_str(P, "value", 1);
		P->opt_selected = attr(P, "selected") != NULL;
		begin_capture(P, T_OPTION);
		return;
	}
	int hides = tag == T_HEAD || tag == T_SVG || tag == T_TEMPLATE || tag == T_IFRAME;
	if (P->st.hidden >= H_OUT && !reader_out(P, tag, flags, hides)) return;
	if (P->st.hidden) {
		if (tag == T_INPUT) do_input(P, 0);
		else if (!(flags & TF_VOID)) push(P, tag, NULL, -2);
		return;
	}
	CssNode node;
	CssStyle cs;
	style_of(P, tag, &node, &cs);
	if (flags & TF_VOID || tag == T_INPUT || tag == T_TEXTAREA || tag == T_BUTTON) sibling(P, P->depth, &node);
	int unseen = attr(P, "hidden") || css_hides(&cs);
	if (tag == T_INPUT) {
		do_input(P, !unseen);
		return;
	}
	if (!hides) hides = unseen;
	/* (a frame is hidden for what is in it, but stands for a link to
	 * itself unless the page hides it) */
	if (hides && !(flags & TF_VOID) && (tag != T_IFRAME || unseen)) {
		push(P, tag, &node, -2);
		P->st.hidden = 1;
		return;
	}
	if (hides && flags & TF_VOID) return;
	if (P->reader) {
		int part = reader_part(P, tag);
		/* the one whose name was wrong about it is let be */
		if (part == R_NAMED && P->named_n++ == P->named_skip) part = R_NONE;
		if ((part == R_DROP || part == R_NAMED || (part == R_HEAD && P->reader == 1)) && P->depth < STACK) {
			/* furniture: not set, but followed (reader_out) */
			push(P, tag, &node, -2);
			P->st.hidden = part == R_DROP ? H_DROP : part == R_NAMED ? H_NAMED : H_HEAD;
			if (part == R_NAMED && P->named_n < 65535) {
				P->stack[P->depth - 1].named = (uint16_t)P->named_n;
				P->stack[P->depth - 1].plain0 = (uint32_t)P->plain_out;
			}
			return;
		}
	}
	if (tag >= T_H1 && tag <= T_H6) {
		P->headings++;
		P->heads_n += tag <= T_H3;
	}
	add_anchor(P, attr(P, "id"));
	if (tag == T_A) add_anchor(P, attr(P, "name"));

	/* What the page's style makes of the element: a block, or a part of
	 * a line. The frame of a table keeps its own kind. */
	int block = (flags & TF_BLOCK) != 0, after = -2, disp = 0;
	if ((cs.set >> CP_DISPLAY & 1) && !(flags & TF_TABLE) && tag != T_BR && tag != T_HR) {
		disp = cs.v[CP_DISPLAY];
		int b = disp == D_BLOCK || disp == D_LIST;
		if (b != block) after = b ? 0 : -1;
		block = b;
	}
	/* The break before a block, in the state of what encloses it. */
	if (block) {
		if (tag == T_UL || tag == T_OL || tag == T_MENU || tag == T_DIR) brk(P, P->st.list ? 0 : 8);
		else brk(P, flags & TF_BLOCK ? tags[tag - 1].before : 0);
	}

	if (flags & TF_VOID) {
		switch (tag) {
		case T_BR: hard_break(P); break;
		case T_HR:
			add_item(P, WI_RULE);
			brk(P, 6);
			break;
		case T_IMG: do_image(P); break;
		case T_FRAME:
			if (attr_text(P, attr(P, "src"), buf, sizeof buf, 0)) {
				int32_t was = P->st.link;
				int links = d->n_links;
				emit_frame(P, buf);
				P->st.link = was;
				if (d->n_links != links) hard_break(P);
			}
			break;
		}
		if (block && !(flags & TF_BLOCK)) brk(P, 0);
		return;
	}

	/* A text area and a button are read as far as their end tags. */
	if (tag == T_TEXTAREA) {
		P->control = add_control(P, WC_TEXT);
		if (P->control >= 0) {
			d->controls[P->control].width = 220;
			emit_box(P, WI_CONTROL, P->control);
		}
		begin_capture(P, T_TEXTAREA);
		return;
	}
	if (tag == T_BUTTON) {
		/* Outside a form a button is a script's to answer. */
		if (attr_is(P, "type", "button") || attr_is(P, "type", "reset") || P->st.form < 0) P->control = -1;
		else if ((P->control = add_control(P, WC_SUBMIT)) >= 0) d->controls[P->control].value = attr_str(P, "value", 1);
		begin_capture(P, T_BUTTON);
		return;
	}
	int pushed = push(P, tag, &node, after);
	defaults(P, tag);
	presentation(P, tag, flags);
	if (cs.set) css_apply(P, tag, &cs, block || tag == T_TD || tag == T_TH || tag == T_TR);
	switch (tag) {
	case T_TABLE: {
		/* the frame, for web_layout.c to set the cells in columns; not
		 * for a table too deep to be on the stack, whose end would not
		 * be seen */
		WebItem *it = pushed && P->tables < 32 ? add_item(P, WI_TABLE) : NULL;
		if (it) {
			it->ref = width_attr(P);
			int pad = attr_int(P, "cellpadding"), border = attr_int(P, "border");
			it->space = (uint8_t)(pad > 20 ? 20 : pad);
			/* border="" or border alone is a border too */
			it->len = border > 0 || (attr(P, "border") && !attr(P, "border")->vlen);
			it->style = (uint16_t)(it->style & ~(WS_CENTER | WS_RIGHT));
			if (attr_is(P, "align", "center") || (P->table_center && !attr(P, "align"))) it->style |= WS_CENTER;
			it->link = -1;
			P->stack[P->depth - 1].table = 1;
			P->tables++;
		}
		break;
	}
	case T_TR:
		P->row_top = attr_is(P, "valign", "top");
		if (P->tables) {
			WebItem *it = add_item(P, WI_ROW);
			if (it) it->link = -1;
		}
		break;
	case T_TH: case T_TD:
		if (P->cells++) emit_box(P, WI_GAP, -1);
		if (P->tables) {
			WebItem *it = add_item(P, WI_CELL);
			if (it) {
				int span = attr_int(P, "colspan");
				it->ref = span < 1 ? 1 : span > 64 ? 64 : span;
				int w = width_attr(P);
				it->len = (uint32_t)(w > 0 ? w : 0);
				it->link = -1;
				/* where it sits in its row: in the middle unless it asks */
				it->space = attr_is(P, "valign", "top") || (P->row_top && !attr(P, "valign")) ? 1 :
					    attr_is(P, "valign", "bottom") ? 2 : 0;
			}
		}
		P->st.cell = d->n_items;
		break;
	case T_PRE: case T_LISTING: case T_XMP: case T_PLAINTEXT:
		if (P->p < P->end && *P->p == '\n') P->p++;
		else if (P->end - P->p > 1 && P->p[0] == '\r' && P->p[1] == '\n') P->p += 2;
		break;
	case T_LI: {
		if (P->st.nomark || (disp && disp != D_LIST)) break;
		WebItem *it = add_item(P, WI_MARK);
		if (!it) break;
		int n = P->st.list == LIST_OL ? snprintf(buf, 16, "%d.", P->ol[P->st.depth]++) : snprintf(buf, 16, "\xa5");
		it->text = pool_str(d, buf, (size_t)n);
		it->len = (uint32_t)n;
		it->style &= WS_BIG;
		it->link = -1;
		break;
	}
	case T_A:
		begin_link(P);
		P->links_n += P->st.link >= 0;
		break;
	case T_FORM: begin_form(P); break;
	case T_SELECT:
		P->select = add_control(P, WC_SELECT);
		if (P->select >= 0) emit_box(P, WI_CONTROL, P->select);
		P->st.hidden = 1;
		break;
	case T_IFRAME:
		/* What the frame holds is another page: offer the way there,
		 * unless the frame is given no size. Such a one, like one the
		 * page hides, is what a tag manager leaves for readers without
		 * scripts, and holds nothing to read. */
		if (attr_text(P, attr(P, "src"), buf, sizeof buf, 0) && !attr_tiny(P, "width") && !attr_tiny(P, "height")) emit_frame(P, buf);
		P->st.hidden = 1;
		break;
	}
}

static void end_tag(Parser *P, int tag)
{
	if (P->capture) {
		if (tag == P->capture || (P->capture == T_OPTION && (tag == T_SELECT || tag == T_OPTGROUP))) end_capture(P);
		if (tag != T_SELECT) return;
	}
	if (tag == T_BODY || tag == T_HTML) return;
	unsigned flags = tag_flags(tag);
	int i;
	if (P->overflow > OVER) {
		P->overflow--;
		return;
	}
	if (P->overflow) {
		/* The end of one of the elements opened with the stack full, and
		 * of those opened in it; or of an element on the stack, which
		 * ends them all (a </table> after cells whose ends are left out). */
		for (i = P->overflow; i > 0 && P->over[i - 1] != tag; i--) {}
		if (i > 0) {
			P->overflow = i - 1;
			return;
		}
		if (tag == T_BR || find(P, tag, flags & TF_TABLE ? NULL : stop_cell) < 0) return;
		P->overflow = 0;
	}
	if (tag == T_BR) {
		hard_break(P);
		return;
	}
	i = find(P, tag, flags & TF_TABLE ? NULL : stop_cell);
	if (i < 0) {
		/* </p> with no <p> still parts two paragraphs. */
		if (tag == T_P) brk(P, 8);
		return;
	}
	pop_to(P, i);
}

/* Skip to the end tag of a script or a style sheet. */
static void skip_raw(Parser *P, const char *name)
{
	size_t n = strlen(name);
	const unsigned char *p = P->p;
	while (p < P->end) {
		p = memchr(p, '<', (size_t)(P->end - p));
		if (!p) break;
		if (P->end - p > (long)n + 2 && p[1] == '/' && !strncasecmp((const char *)p + 2, name, n) &&
		    !isalnum(p[2 + n])) {
			const unsigned char *e = memchr(p, '>', (size_t)(P->end - p));
			P->p = e ? e + 1 : P->end;
			return;
		}
		p++;
	}
	P->p = P->end;
}

static const unsigned char *read_attrs(Parser *P, const unsigned char *p, int keep);

/* A tag at P->p, which is at its '<'. Returns 0 if it is no tag. */
static int read_tag(Parser *P)
{
	const unsigned char *p = P->p + 1, *end = P->end;
	int closing = 0;
	if (p < end && *p == '/') {
		closing = 1;
		p++;
	}
	if (p >= end || !isalpha(*p)) return 0;
	char name[24];
	int n = 0;
	while (p < end && !is_space(*p) && *p != '>' && *p != '/') {
		if (n < (int)sizeof name - 1) name[n++] = (char)tolower(*p);
		p++;
	}
	name[n] = 0;
	P->p = read_attrs(P, p, !closing);
	int tag = tag_find(name);
	if (closing) end_tag(P, tag);
	else if (tag == T_SCRIPT || tag == T_STYLE) {
		P->scripts += tag == T_SCRIPT;
		if (!P->capture) skip_raw(P, name);
	} else start_tag(P, tag);
	return 1;
}

/* The attributes of a tag from p, up to and past its '>'. */
static const unsigned char *read_attrs(Parser *P, const unsigned char *p, int keep)
{
	const unsigned char *end = P->end;
	P->n_attrs = 0;
	while (p < end && *p != '>') {
		while (p < end && (is_space(*p) || *p == '/')) p++;
		if (p >= end || *p == '>') break;
		Attr a = { p, p, 0, 0 };
		while (p < end && !is_space(*p) && *p != '=' && *p != '>' && (*p != '/' || p == a.name)) p++;
		a.nlen = (int)(p - a.name);
		while (p < end && is_space(*p)) p++;
		if (p < end && *p == '=') {
			p++;
			while (p < end && is_space(*p)) p++;
			if (p < end && (*p == '"' || *p == '\'')) {
				int q = *p++;
				a.val = p;
				while (p < end && *p != q) p++;
				a.vlen = (int)(p - a.val);
				if (p < end) p++;
			} else {
				a.val = p;
				while (p < end && !is_space(*p) && *p != '>') p++;
				a.vlen = (int)(p - a.val);
			}
		}
		if (a.nlen && P->n_attrs < ATTRS && keep) P->attrs[P->n_attrs++] = a;
	}
	return p < end ? p + 1 : end;
}


/* ------------------------------------------------------- style sheets */

/* May the page have the sheet at url? A page from the network may not
 * read the computer's files, not even one an earlier page left in the
 * cache: what it hides would tell the network what is in it. */
static int may_use(const Parser *P, const char *url)
{
	int scheme = web_url_scheme(url);
	return scheme == WEB_HTTP || scheme == WEB_HTTPS || (scheme == WEB_FILE && P->page_file);
}

static void add_need(Parser *P, const char *url)
{
	WebDoc *d = P->d;
	for (int i = 0; i < d->n_need; i++)
		if (!strcmp(web_str(d, d->need[i]), url)) return;
	if (d->n_need < (int)(sizeof d->need / sizeof d->need[0])) {
		uint32_t at = pool_str(d, url, strlen(url));
		if (at) d->need[d->n_need++] = at;
	}
}

static void use(Parser *P, const CssSheet *s)
{
	for (int i = 0; i < P->css.n; i++)
		if (P->css.use[i] == s) return;
	if (P->css.n < CSS_USES) P->css.use[P->css.n++] = s;
}

/* A sheet and those it imports, which come before it. */
static void use_imports(Parser *P, WebStyles *ws, const CssSheet *s, int depth);
static void use_sheet(Parser *P, WebStyles *ws, const char *url, int depth)
{
	if (!may_use(P, url)) return;
	CssSheet *s = ws ? web_styles_find(ws, url) : NULL;
	if (!s) {
		if (ws) add_need(P, url);
		return;
	}
	if (css_is_failed(s)) return;
	use_imports(P, ws, s, depth);
	use(P, s);
}

static void use_imports(Parser *P, WebStyles *ws, const CssSheet *s, int depth)
{
	char url[WEB_URL_MAX];
	for (int i = 0; i < css_imports(s) && depth < 3; i++)
		if (!web_url_resolve(css_url(s), css_import(s, i), url, sizeof url)) use_sheet(P, ws, url, depth + 1);
}

static int media_ok(Parser *P)
{
	char m[200];
	const Attr *a = attr(P, "media");
	if (!a) return 1;
	attr_text(P, a, m, sizeof m, 0);
	return css_media_ok(m, P->css.width, &P->css.width_lo, &P->css.width_hi);
}

/* The sheets of the page, in its order, before any of it is read: a
 * <style> late in the page is about all of it. */
static void scan_sheets(Parser *P, WebStyles *ws)
{
	WebDoc *d = P->d;
	const unsigned char *p = P->p, *end = P->end;
	char name[12], buf[WEB_URL_MAX];
	while (p < end && (p = memchr(p, '<', (size_t)(end - p)))) {
		if (end - p >= 4 && !memcmp(p, "<!--", 4)) {
			const unsigned char *e = p + 4;
			while (e + 2 < end && !(e[0] == '-' && e[1] == '-' && e[2] == '>')) e++;
			p = e + 2 < end ? e + 3 : end;
			continue;
		}
		const unsigned char *q = p + 1;
		int n = 0, closes = q < end && *q == '/';
		q += closes;
		while (q < end && isalpha(*q) && n < 11) name[n++] = (char)tolower(*q++);
		name[n] = 0;
		/* not a longer name, nor one made with this one (<main-nav>) */
		if (!n || (q < end && (isalnum(*q) || *q == '-' || *q == '_' || *q == ':'))) {
			p++;
			continue;
		}
		if (closes) {
			if (P->article_depth && !strcmp(name, "article")) P->article_depth--;
			p = q;
			continue;
		}
		if (!strcmp(name, "script") || !strcmp(name, "style") || !strcmp(name, "textarea")) {
			const unsigned char *body = read_attrs(P, q, 1), *e = body;
			size_t nn = strlen(name);
			while (e < end && (e = memchr(e, '<', (size_t)(end - e))) &&
			       !(end - e > (long)nn + 2 && e[1] == '/' && !strncasecmp((const char *)e + 2, name, nn)))
				e++;
			if (!e) e = end;
			if (!strcmp(name, "style") && !(ws && ws->off) && media_ok(P) && P->n_own < (int)(sizeof P->own / sizeof P->own[0]) &&
			    P->own_left >= 4096) {
				CssSheet *s = css_parse(d->base, (const char *)body, (size_t)(e - body), P->own_left);
				if (s) {
					P->own_left -= css_bytes(s);
					P->own[P->n_own++] = s;
					use_imports(P, ws, s, 0);
					use(P, s);
				}
			}
			p = e;
			continue;
		}
		if (!strcmp(name, "base") || !strcmp(name, "link")) {
			p = read_attrs(P, q, 1);
			if (!attr_text(P, attr(P, "href"), buf, sizeof buf, 0)) continue;
			char url[WEB_URL_MAX];
			if (web_url_resolve(d->base, buf, url, sizeof url)) continue;
			if (name[0] == 'b') {
				if (web_url_scheme(url) != WEB_FILE) memcpy(d->base, url, sizeof url);
				continue;
			}
			char rel[64];
			attr_text(P, attr(P, "rel"), rel, sizeof rel, 0);
			for (char *r = rel; *r; r++) *r = (char)tolower((unsigned char)*r);
			if (strstr(rel, "stylesheet") && !strstr(rel, "alternate") && !(ws && ws->off) && media_ok(P))
				use_sheet(P, ws, url, 0);
			continue;
		}
		/* For the reader view: is a part of the page marked as its main
		 * one? By <main>, or by role=main among its attributes; and how
		 * many <article>s there are that are in no other. */
		if (P->seek_main && !strcmp(name, "article")) P->articles += !P->article_depth++;
		if (P->seek_main && !P->has_main) {
			if (!strcmp(name, "main")) P->has_main = 1;
			else
				for (; q < end && *q != '>'; q++)
					if ((*q | 32) == 'r' && end - q > 10 && !strncasecmp((const char *)q, "role=", 5) &&
					    (is_space(q[-1]) || q[-1] == '"' || q[-1] == '\'')) {
						const unsigned char *v = q + 5 + (q[5] == '"' || q[5] == '\'');
						P->has_main = !strncasecmp((const char *)v, "main", 4) && !isalnum(v[4]);
						break;
					}
		}
		p = q;
	}
	P->n_attrs = 0;
	if (P->css.n) css_cascade_ready(&P->css);
	d->sheets = P->css.n;
	d->width_lo = P->css.width_lo;
	d->width_hi = P->css.width_hi;
}

/* ------------------------------------------------------------ the page */

static int has_word(const char *hay, size_t n, const char *word)
{
	size_t wn = strlen(word);
	for (size_t i = 0; i + wn <= n; i++)
		if (!strncasecmp(hay + i, word, wn)) return 1;
	return 0;
}

int web_content_kind(const char *type, const char *body, size_t n, const char *url)
{
	size_t tn = type ? strcspn(type, "; ") : 0;
	size_t head = n < 1024 ? n : 1024;
	/* a page's source is text, whatever is in it */
	if (url && !strncmp(url, "view-source:", 12)) return 2;
	int pic = pic_sniff((const uint8_t *)body, n, NULL, NULL);
	if (tn >= 6 && !strncasecmp(type, "image/", 6)) return pic >= PIC_PNG && pic <= PIC_BMP ? 3 : 0;
	if ((tn == 9 && !strncasecmp(type, "text/html", 9)) || has_word(type ? type : "", tn, "xhtml")) return 1;
	if (pic >= PIC_PNG && pic <= PIC_BMP) return 3;
	if (has_word(body, head, "<html") || has_word(body, head, "<!doctype html") || has_word(body, head, "<head") ||
	    has_word(body, head, "<body") || has_word(body, head, "<title")) return 1;
	if (tn >= 5 && !strncasecmp(type, "text/", 5)) return 2;
	if (has_word(type ? type : "", tn, "json") || has_word(type ? type : "", tn, "xml")) return 2;
	if (tn) return 0;
	/* A file with no type: text if it reads as text. */
	size_t ul = strcspn(url, "?#");
	if (ul > 5 && (!strncasecmp(url + ul - 5, ".html", 5) || !strncasecmp(url + ul - 4, ".htm", 4))) return 1;
	for (size_t i = 0; i < head; i++)
		if (!body[i]) return 0;
	return 2;
}

static int charset_latin(const char *name, size_t n)
{
	return !(n >= 4 && !strncasecmp(name, "utf", 3));
}

/* The page's character set: 1 for Latin-1 (Windows-1252), 0 for UTF-8.
 * Others are read as Latin-1, which at least keeps their ASCII. */
static int sniff_latin(const char *type, const char *body, size_t n)
{
	const char *c = type ? strcasestr(type, "charset=") : NULL;
	if (c) {
		c += 8;
		if (*c == '"') c++;
		return charset_latin(c, strcspn(c, "\"; "));
	}
	if (n >= 3 && !memcmp(body, "\xef\xbb\xbf", 3)) return 0;
	size_t head = n < 4096 ? n : 4096;
	for (size_t i = 0; i + 9 < head; i++)
		if (!strncasecmp(body + i, "charset", 7)) {
			size_t k = i + 7;
			while (k < head && (body[k] == ' ' || body[k] == '=' || body[k] == '"' || body[k] == '\'')) k++;
			size_t e = k;
			while (e < head && (isalnum((unsigned char)body[e]) || body[e] == '-' || body[e] == '_')) e++;
			if (e > k) return charset_latin(body + k, e - k);
		}
	return 0;
}

static void note(Parser *P, const char *text)
{
	P->st = (State){ .link = -1, .form = -1, .cell = -1, .size = 100, .bg = P->d->bg };
	P->capture = 0;
	brk(P, 10);
	P->st.style = WS_ITALIC;
	emit_str(P, text);
}

/* ------------------------------------------- pages that need scripts */

enum {
	SCRIPT_BARE = 60,	/* characters: with fewer of its own beside its <noscript>, a page was to be built by scripts */
	SCRIPT_EMPTY = 20,	/* and so was one with scripts and fewer than this in all ("Loading...") */
	SCRIPT_SHORT = 600	/* a page shorter than this is read for what it says of scripts */
};

/* Was the page to be built by scripts? Only one that has scripts, or
 * words for those without them, can be. Then it is one if it has next to
 * nothing else: no field, at most one picture, and either words in
 * <noscript> with little beside them, or nearly none at all and neither
 * a link, a picture nor a heading (a short answer such as "Thank you.
 * Your message was sent." or "404 Not Found" is a page of its own). The
 * words in <noscript> are the page's own: not the mark of a frame
 * (emit_frame), and so not the hidden frame of a tag manager. Or a short
 * page says so in words (web_wants_scripts). */
static int scripted(const Parser *P)
{
	const WebDoc *d = P->d;
	static char text[2 * SCRIPT_SHORT + 2];
	uint32_t ns = P->noscript_n < P->text_n ? P->noscript_n : P->text_n;
	long own = (long)(P->text_n - ns) + P->left_out, all = (long)P->text_n + P->left_out;
	if (!P->scripts) return 0;
	if (!d->n_controls && d->n_images < 2 && own < SCRIPT_BARE &&
	    (ns || (own < SCRIPT_EMPTY && !d->n_images && !d->n_links && !P->links_out && !P->headings))) return 1;
	if (all >= SCRIPT_SHORT || !P->text_n) return 0;
	/* the page's words in lower case, a line for each block of it */
	size_t k = 0;
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		if (it->kind != WI_TEXT && it->kind != WI_MARK && k && text[k - 1] == ' ') text[k - 1] = '\n';
		if (it->kind != WI_TEXT || it->text + it->len > d->pool_n) continue;
		for (uint32_t j = 0; j < it->len && k + 2 < sizeof text; j++) text[k++] = (char)tolower((unsigned char)d->pool[it->text + j]);
		text[k++] = ' ';
		if (k + 2 >= sizeof text) break;
	}
	text[k] = 0;
	return web_wants_scripts(text);
}

/* A page that scripts were to build has nothing to read here. A notice
 * at its top says so and offers FrogFind's reader, which fetches the page
 * itself and sends its text. That is for the reader to choose: FrogFind
 * learns the address, so Expedition never goes there by itself. */
static void script_notice(Parser *P, const char *url)
{
	WebDoc *d = P->d;
	char to[WEB_URL_MAX];
	if (!scripted(P) || web_frogfind(url, to, sizeof to)) return;
	int was = d->n_items;
	uint32_t at = ROOM(d, d->links, d->n_links, d->cap_links) ? pool_str(d, to, strlen(to)) : 0;
	if (!at) return;
	d->links[d->n_links] = at;
	P->st = (State){ .link = -1, .form = -1, .cell = -1, .size = 100, .bg = d->bg };
	P->capture = 0;
	P->run = -1;
	P->want_space = 0;
	P->line_start = 1;
	emit_str(P, "This page seems to be built by scripts, which Expedition does not run.");
	hard_break(P);
	P->st.link = d->n_links++;
	emit_str(P, "Read this page through FrogFind");
	P->st.link = -1;
	hard_break(P);
	P->st.style = WS_ITALIC;
	emit_str(P, "FrogFind is someone else's service, and it sees this page's address.");
	P->st.style = 0;
	brk(P, 6);
	add_item(P, WI_RULE);
	brk(P, 6);
	/* to the top of the page */
	int k = d->n_items - was;
	WebItem *tmp = was && k > 0 && !d->partial ? malloc((size_t)k * sizeof *tmp) : NULL;
	if (tmp) {
		memcpy(tmp, d->items + was, (size_t)k * sizeof *tmp);
		memmove(d->items + k, d->items, (size_t)was * sizeof *tmp);
		memcpy(d->items, tmp, (size_t)k * sizeof *tmp);
		free(tmp);
		for (int i = 0; i < d->n_anchors; i++) d->anchors[i].item += k;
	}
	d->scripted = 1;
}

/* The reader view reads pages of the network and files, not Expedition's
 * own. */
static int reader_reads(const char *url)
{
	int scheme = web_url_scheme(url);
	return scheme == WEB_HTTP || scheme == WEB_HTTPS || scheme == WEB_FILE;
}

/* Read the page in one way: mode 0 all of it, 1 and 2 for the reader view
 * (Parser.reader), 3 for the reader view as the page allows, which is
 * mode `most` at most. *skip is the element not to leave out for its
 * name (Parser.named_skip), -1 for none, or -2 for none ever. Returns -1,
 * or the mode to read the page in instead, with *skip for that reading:
 * the reader view kept too little. */
static int parse(WebDoc *d, const char *url, const char *type, const char *body, size_t n, long max_bytes, WebStyles *ws, int mode,
		 int most, int *skip)
{
	static Parser parser;	/* about 95 KB: more than a small stack should carry */
	Parser *P = &parser;
	memset(d, 0, sizeof *d);
	memset(P, 0, sizeof *P);
	d->max = max_bytes < 16384 ? 16384 : max_bytes;
	snprintf(d->base, sizeof d->base, "%s", url);
	P->d = d;
	P->p = (const unsigned char *)body;
	P->end = P->p + n;
	P->st.link = -1;
	P->st.form = -1;
	P->st.cell = -1;
	P->st.size = 100;
	d->bg = P->st.bg = C_WHITE;
	P->text_ink = C_BLACK;
	P->link_ink = C_BLUE;
	P->css.width = ws && ws->width > 0 ? ws->width : 600;
	d->width_lo = P->css.width_lo = 0;
	d->width_hi = P->css.width_hi = CSS_WIDE;
	/* The page's own sheets, all of them: they are read whole before
	 * the page and dropped after it. */
	P->own_left = d->max / 4;
	P->page_file = web_url_scheme(url) == WEB_FILE;
	P->run = P->select = P->control = -1;
	P->line_start = 1;
	P->no_pics = ws && ws->no_pics;
	P->seek_main = mode >= 2;
	P->named_skip = *skip >= 0 ? *skip : -1;
	pool_str(d, "?", 1);	/* offset 0 is "no string" */
	d->pool_n = 1;
	if (d->pool) d->pool[0] = 0;
	d->kind = web_content_kind(type, body, n, url);
	P->latin = sniff_latin(type, body, n);
	if (n >= 3 && !memcmp(body, "\xef\xbb\xbf", 3)) P->p += 3;

	if (d->kind == 3) {
		/* A picture on its own: web.c decodes the body into it. */
		if (ROOM(d, d->images, d->n_images, d->cap_images)) {
			memset(&d->images[0], 0, sizeof d->images[0]);
			d->images[0].src = pool_str(d, url, strlen(url));
			emit_box(P, WI_IMAGE, d->n_images++);
		}
		return -1;
	}
	if (d->kind == 0) {
		char why[200];
		size_t tn = type ? strcspn(type, "; ") : 0;
		if (tn) snprintf(why, sizeof why, "Expedition cannot show this kind of file (%.*s). Command-S saves it in Downloads/Expedition.", (int)(tn > 80 ? 80 : tn), type);
		else snprintf(why, sizeof why, "Expedition cannot show this kind of file. Command-S saves it in Downloads/Expedition.");
		emit_str(P, why);
		return -1;
	}
	if (d->kind == 2) {
		P->st.pre = 1;
		P->st.style = WS_PRE | WS_MONO;
		mode = 0;
	} else scan_sheets(P, ws);
	/* <article> marks the main part of a page that has one of it and no
	 * <main>. Several are a list of pieces, or the comments under a
	 * text that is in none: then nothing marks a main part. */
	P->article_main = !P->has_main && P->articles == 1;
	if (mode >= 2 && !P->has_main && !P->article_main) mode = 1;
	else if (mode == 3) mode = 2;
	if (mode > most) mode = most;
	P->reader = mode;
	if (mode == 2) P->st.hidden = H_OUT;
	while (P->p < P->end && !d->partial) {
		unsigned c = *P->p;
		if (c == '<' && d->kind == 1) {
			const unsigned char *p = P->p;
			long left = P->end - p;
			if (left >= 4 && !memcmp(p, "<!--", 4)) {
				const unsigned char *e = p + 4;
				/* "-->" ends it; so does the end of the page */
				while (e + 2 < P->end && !(e[0] == '-' && e[1] == '-' && e[2] == '>')) e++;
				P->p = e + 2 < P->end ? e + 3 : P->end;
				continue;
			}
			if (left >= 2 && (p[1] == '!' || p[1] == '?')) {
				const unsigned char *e = memchr(p, '>', (size_t)left);
				P->p = e ? e + 1 : P->end;
				continue;
			}
			if (read_tag(P)) continue;
		}
		uint32_t u = c;
		if (c < 0x80 && c != '&') P->p++;
		else {
			const unsigned char *p = P->p;
			u = next_char(&p, P->end, P->latin, d->kind == 1);
			P->p = p;
		}
		text_char(P, u);
	}
	if (P->capture == T_TITLE) end_capture(P);
	for (int i = 0; i < P->n_own; i++) css_free(P->own[i]);
	P->n_own = 0;
	P->css.n = 0;
	for (int i = 0; i < P->depth; i++) named_end(P, &P->stack[i]);
	if (mode && !d->partial) {
		long all = (long)P->text_n + P->left_out, plain = (long)(P->text_n - P->linked_n);
		/* An element left out for its name that held three quarters of
		 * the page's text outside links is no furniture, whatever it
		 * is called: the page is read again with that one let be.
		 * Once: a page that needs it twice is read without the view. */
		if (*skip == -1 && P->named_held >= READ_MIN && P->named_held > (plain + P->plain_out) / 4 * 3) {
			*skip = P->named_most;
			return mode;
		}
		/* The reader view must leave something to read: at least a
		 * tenth of the page's text in its main part, and as much as
		 * the text outside it that is neither a link's nor
		 * furniture's; or a quarter when furniture was picked out by
		 * its looks. Else the page is read again with less left out. */
		if (P->left_out && ((long)P->text_n < READ_MIN || (long)P->text_n < all / (mode == 2 ? 10 : 4) ||
				    (mode == 2 && plain < P->beside))) {
			if (*skip >= 0) *skip = -2;	/* the numbers are another reading's */
			return mode - 1;
		}
		/* Nor may it show nothing at all where it left an element out,
		 * whatever that held: a frame, which is counted with neither
		 * the text nor the pictures and fields. */
		if (P->out_n && !P->text_n && !d->n_images && !d->n_controls) {
			if (*skip >= 0) *skip = -2;
			return mode - 1;
		}
	}
	d->reader = mode != 0;
	d->read_as = (uint8_t)mode;
	if (d->partial) {
		/* Room for the note alone, in steps as small as it needs. */
		d->max = d->used + 2048;
		d->partial = 2;
		note(P, "[The rest of this page was left out: it needs more memory than there is to spare.]");
		d->partial = 1;
	} else if (d->kind == 1) script_notice(P, url);
	return -1;
}

void web_parse(WebDoc *d, const char *url, const char *type, const char *body, size_t n, long max_bytes, WebStyles *ws)
{
	int asked = ws && ws->reader && reader_reads(url), mode = asked ? 3 : 0, skip = -1;
	/* the page in hand, read again: no more is tried than did last time */
	int most = asked && ws->read_as > 0 && ws->read_as <= 3 ? ws->read_as - 1 : 2;
	while ((mode = parse(d, url, type, body, n, max_bytes, ws, mode, most, &skip)) >= 0) web_doc_free(d);
	/* asked for and not given: web.c says so */
	if (asked && !d->reader && d->kind == 1) d->reader = 2;
}

/* ------------------------------------------------------------- forms */

typedef struct {
	char *s;
	size_t n, cap;
	int bad;
} Str;

static void str_add(Str *q, const char *s, size_t n)
{
	if (q->n + n + 1 > q->cap) {
		size_t nc = q->cap ? q->cap * 2 : 256;
		while (nc < q->n + n + 1) nc *= 2;
		char *p = nc > (1 << 20) ? NULL : realloc(q->s, nc);
		if (!p) {
			q->bad = 1;
			return;
		}
		q->s = p;
		q->cap = nc;
	}
	memcpy(q->s + q->n, s, n);
	q->n += n;
	q->s[q->n] = 0;
}

/* name=value, the name being UTF-8 already and the value MacRoman. */
static void pair(Str *q, const char *name, const char *value)
{
	static const char hex[] = "0123456789ABCDEF";
	char buf[WEB_FIELD_MAX * 9 + 1];
	if (!name[0]) return;
	if (q->n) str_add(q, "&", 1);
	for (const unsigned char *p = (const unsigned char *)name; *p; p++) {
		char e[3] = { '%', hex[*p >> 4], hex[*p & 15] };
		if (isalnum(*p) || strchr("-_.~", *p)) str_add(q, (const char *)p, 1);
		else if (*p == ' ') str_add(q, "+", 1);
		else str_add(q, e, 3);
	}
	str_add(q, "=", 1);
	char cut[WEB_FIELD_MAX];
	snprintf(cut, sizeof cut, "%s", value);
	str_add(q, buf, web_url_escape(cut, buf, sizeof buf));
}

int web_form_submit(const WebDoc *d, int form, int by, char *url, size_t size, char **post)
{
	*post = NULL;
	if (form < 0 || form >= d->n_forms) return -1;
	const WebForm *f = &d->forms[form];
	char action[WEB_URL_MAX];
	if (web_url_resolve(d->base, web_str(d, f->action), action, sizeof action)) return -1;
	int scheme = web_url_scheme(action);
	if (scheme != WEB_HTTP && scheme != WEB_HTTPS) return -1;
	Str q = { 0 };
	str_add(&q, "", 0);
	for (int i = 0; i < d->n_controls; i++) {
		const WebControl *c = &d->controls[i];
		const char *name = web_str(d, c->name), *value = c->edit ? c->edit : web_str(d, c->value);
		if (c->form != form) continue;
		if ((c->type == WC_CHECK || c->type == WC_RADIO) && !c->checked) continue;
		if (c->type == WC_SUBMIT && i != by) continue;
		if (c->type == WC_SELECT) {
			if (!c->opt_count) continue;
			int sel = c->opt_sel < 0 || c->opt_sel >= c->opt_count ? 0 : c->opt_sel;
			if (c->opt_first + sel >= d->n_options) continue;
			value = web_str(d, d->options[c->opt_first + sel].value);
		}
		pair(&q, name, value);
	}
	if (q.bad || !q.s) {
		free(q.s);
		return -1;
	}
	if (f->post) {
		*post = q.s;
		return snprintf(url, size, "%s", action) < (int)size ? 0 : -1;
	}
	action[strcspn(action, "?#")] = 0;
	int n = snprintf(url, size, "%s?%s", action, q.s);
	free(q.s);
	return n < (int)size ? 0 : -1;
}

/* For the tests: the tag table is in the order tag_find and tags[] need. */
int web_html_selfcheck(void)
{
	for (int i = 0; i < N_TAGS; i++) {
		if (tags[i].id != i + 1) return i + 1;
		if (i && strcmp(tags[i - 1].name, tags[i].name) >= 0) return i + 1;
	}
	return 0;
}
