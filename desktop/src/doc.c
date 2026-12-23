/*
 * doc.c - the text of RTF, Word, Word 2007 and OpenDocument files (doc.h).
 *
 * RTF is read directly. A .doc is an OLE compound file: the text is found
 * through the piece table of the Word stream ([MS-DOC] 2.4.1). A .docx or
 * .odt is a zip archive with one XML part that holds the text.
 */
#include <stdlib.h>
#include <string.h>
#include "bounds.h"
#include "doc.h"
#include "inflate.h"

static unsigned le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

/* ---------------------------------------------------------- characters */

/* MacRoman 0x80 to 0xff as Unicode. */
static const uint16_t macroman[128] = {
	0x00c4, 0x00c5, 0x00c7, 0x00c9, 0x00d1, 0x00d6, 0x00dc, 0x00e1, 0x00e0, 0x00e2, 0x00e4, 0x00e3, 0x00e5, 0x00e7, 0x00e9, 0x00e8,
	0x00ea, 0x00eb, 0x00ed, 0x00ec, 0x00ee, 0x00ef, 0x00f1, 0x00f3, 0x00f2, 0x00f4, 0x00f6, 0x00f5, 0x00fa, 0x00f9, 0x00fb, 0x00fc,
	0x2020, 0x00b0, 0x00a2, 0x00a3, 0x00a7, 0x2022, 0x00b6, 0x00df, 0x00ae, 0x00a9, 0x2122, 0x00b4, 0x00a8, 0x2260, 0x00c6, 0x00d8,
	0x221e, 0x00b1, 0x2264, 0x2265, 0x00a5, 0x00b5, 0x2202, 0x2211, 0x220f, 0x03c0, 0x222b, 0x00aa, 0x00ba, 0x03a9, 0x00e6, 0x00f8,
	0x00bf, 0x00a1, 0x00ac, 0x221a, 0x0192, 0x2248, 0x2206, 0x00ab, 0x00bb, 0x2026, 0x00a0, 0x00c0, 0x00c3, 0x00d5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0x00f7, 0x25ca, 0x00ff, 0x0178, 0x2044, 0x20ac, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0x00b7, 0x201a, 0x201e, 0x2030, 0x00c2, 0x00ca, 0x00c1, 0x00cb, 0x00c8, 0x00cd, 0x00ce, 0x00cf, 0x00cc, 0x00d3, 0x00d4,
	0xf8ff, 0x00d2, 0x00da, 0x00db, 0x00d9, 0x0131, 0x02c6, 0x02dc, 0x00af, 0x02d8, 0x02d9, 0x02da, 0x00b8, 0x02dd, 0x02db, 0x02c7
};

/* Windows-1252 0x80 to 0x9f as Unicode. The rest is Latin-1. */
static const uint16_t cp1252[32] = {
	0x20ac, 0x0081, 0x201a, 0x0192, 0x201e, 0x2026, 0x2020, 0x2021, 0x02c6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008d, 0x017d, 0x008f,
	0x0090, 0x2018, 0x2019, 0x201c, 0x201d, 0x2022, 0x2013, 0x2014, 0x02dc, 0x2122, 0x0161, 0x203a, 0x0153, 0x009d, 0x017e, 0x0178
};

int doc_ascii(int ch)
{
	static const char plain[129] =
		"AACENOUaaaaaacee" "eeiiiinooooouuuu" "+ocLS*PsRCT'\"=AO" "?+<>YudSPpSaoOao"
		"?!-Vf~^<>. AAOOo" "--\"\"''/?yY/E<>ff" "+.,\"%AEAEEIIIIOO" "?OUUUi^~-?.o,\",^";
	ch &= 255;
	return ch < 128 || ch == 0xaa ? ch : plain[ch - 128];
}

static void put(Doc *doc, int ch)
{
	if (doc->partial) return;
	if (ch == '\n') {
		/* Nothing is to be seen of blanks at the end of a line. */
		while (doc->n && (doc->text[doc->n - 1] == ' ' || doc->text[doc->n - 1] == '\t')) doc->n--;
		/* Rows of empty paragraphs are how many documents space a
		 * page. Two are kept. */
		if (doc->blank >= 3) return;
		doc->blank++;
	} else if (ch >= 32 || ch == '\t')
		doc->blank = 0;
	if (doc->n >= doc->max) {
		doc->partial = 1;
		return;
	}
	if (doc->n + 2 > doc->cap) {
		size_t cap = doc->cap ? doc->cap * 2 : 4096;
		char *text = realloc(doc->text, cap);
		if (!text) {
			doc->partial = 1;
			return;
		}
		doc->text = text;
		doc->cap = cap;
	}
	doc->text[doc->n++] = ch;
}

static void put_bold(Doc *doc, int on)
{
	on = !!on;
	if (on == doc->bold) return;
	doc->bold = on;
	put(doc, on ? DOC_BOLD_ON : DOC_BOLD_OFF);
}

/* The end of a table cell: what follows goes on the same line, a tab
 * further. The end of a row ends that line. */
static void put_cell(Doc *doc, int row)
{
	size_t i = doc->n;
	while (i && (doc->text[i - 1] == DOC_BOLD_ON || doc->text[i - 1] == DOC_BOLD_OFF)) i--;
	if (!i || doc->partial) return;
	if (!row && doc->text[i - 1] == '\n') {
		doc->text[i - 1] = '\t';
		doc->blank = 0;
	} else if (row && doc->text[i - 1] == '\t') {
		doc->text[i - 1] = '\n';
		doc->blank = 1;
	}
}

/* A Unicode character as the nearest thing MacRoman has: its byte, '\n',
 * '\t', or 0 for a character that leaves no mark. */
int doc_macroman(uint32_t c)
{
	/* Latin Extended-A without its accents. */
	static const char latin_a[129] =
		"AaAaAaCcCcCcCcDd" "DdEeEeEeEeEeGgGg" "GgGgHhHhIiIiIiIi" "IiIiJjKkkLlLlLlL"
		"lLlNnNnNnnNnOoOo" "OoOoRrRrRrSsSsSs" "SsTtTtTtUuUuUuUu" "UuUuWwYyYZzZzZzs";
	if (c == '\n' || c == '\t') return c;
	if (c < 32 || c == 127) return 0;
	if (c < 127) return c;
	if (c < 0xa0) return 0;
	for (int i = 0; i < 128; i++)
		if (macroman[i] == c) return 128 + i;
	if (c >= 0x100 && c < 0x180) return latin_a[c - 0x100];
	if (c == 0xad || (c >= 0x200b && c <= 0x200f) || c == 0x2060 || c == 0xfeff || (c >= 0x300 && c < 0x370)) return 0;
	if ((c >= 0x2000 && c <= 0x200a) || c == 0x202f || c == 0x3000) return ' ';
	if ((c >= 0x2010 && c <= 0x2012) || c == 0x2212) return '-';
	if (c == 0x2015) return 0xd1;
	if (c == 0x2028 || c == 0x2029) return '\n';
	if (c == 0x2032) return '\'';
	if (c == 0x2033) return '"';
	if (c == 0xd7) return 'x';
	if (c == 0xdd) return 'Y';
	if (c == 0xfd) return 'y';
	if (c == 0xd0) return 'D';
	if (c == 0xf0) return 'd';
	if (c == 0xa6) return '|';
	if (c == 0x25cf || c == 0x25a0 || c == 0x25aa || c == 0x2023 || c == 0x2043 || c == 0xf0b7 || c == 0xf0a7) return 0xa5;
	return '?';
}

unsigned doc_unicode(int ch)
{
	ch &= 255;
	return ch < 128 ? (unsigned)ch : macroman[ch - 128];
}

unsigned doc_cp1252(int b)
{
	b &= 255;
	return b >= 0x80 && b < 0xa0 ? cp1252[b - 0x80] : (unsigned)b;
}

static void put_char(Doc *doc, uint32_t c)
{
	int m = doc_macroman(c);
	if (m) put(doc, m);
}

static void put_1252(Doc *doc, int b)
{
	put_char(doc, b >= 0x80 && b < 0xa0 ? cp1252[b - 0x80] : (unsigned)b);
}

/* ----------------------------------------------------------------- RTF */

typedef struct {
	uint8_t skip, bold, hidden, uc;
} RtfGroup;

/* Destinations whose text is not the document's. */
static int rtf_skipped(const char *w)
{
	static const char *const list[] = {
		"fonttbl", "colortbl", "stylesheet", "info", "pict", "object", "header", "headerl", "headerr", "headerf",
		"footer", "footerl", "footerr", "footerf", "footnote", "filetbl", "listtable", "listoverridetable", "revtbl",
		"rsidtbl", "generator", "themedata", "colorschememapping", "latentstyles", "datastore", "xmlnstbl", "fldinst",
		"bkmkstart", "bkmkend", "nonshppict", "pntext", "tc", "xe", "private", "comment", "annotation", "atnid",
		"atnauthor", "template", "pgdsctbl", "mmathPr", "expandedcolortbl"
	};
	for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++)
		if (!strcmp(w, list[i])) return 1;
	return 0;
}

static int rtf_symbol(const char *w)
{
	static const struct {
		const char *word;
		uint16_t c;
	} list[] = {
		{ "par", '\n' }, { "sect", '\n' }, { "page", '\n' }, { "line", '\n' }, { "row", '\n' }, { "column", '\n' },
		{ "tab", '\t' }, { "cell", '\t' }, { "nestcell", '\t' }, { "nestrow", '\n' },
		{ "emdash", 0x2014 }, { "endash", 0x2013 }, { "lquote", 0x2018 }, { "rquote", 0x2019 },
		{ "ldblquote", 0x201c }, { "rdblquote", 0x201d }, { "bullet", 0x2022 }, { "emspace", ' ' }, { "enspace", ' ' },
		{ "qmspace", ' ' }
	};
	for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++)
		if (!strcmp(w, list[i].word)) return list[i].c;
	return 0;
}

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

static int rtf_load(const uint8_t *d, size_t n, Doc *doc)
{
	enum { DEPTH = 128 };
	RtfGroup stack[DEPTH], g = { .uc = 1 };
	int depth = 0, over = 0, mac = 0, uskip = 0, star = 0;
	uint32_t high = 0;
	size_t i = 0;
	if (n < 5 || memcmp(d, "{\\rtf", 5)) {
		doc->err = "This is not an RTF document.";
		return -1;
	}
	while (i < n && !doc->partial) {
		int c = d[i++];
		if (c == '{') {
			if (depth < DEPTH) stack[depth++] = g;
			else over++;
			uskip = 0;
			continue;
		}
		if (c == '}') {
			if (over) over--;
			else if (depth) g = stack[--depth];
			if (!depth && !over) break;
			if (!g.skip) put_bold(doc, g.bold);
			uskip = star = 0;
			continue;
		}
		if (c == '\r' || c == '\n' || !c) continue;
		if (c != '\\') {
			star = 0;
			if (uskip) uskip--;
			else if (!g.skip && !g.hidden) {
				if (mac) put(doc, c >= 32 ? c : c == '\t' ? c : ' ');
				else put_1252(doc, c);
			}
			continue;
		}
		if (i >= n) break;
		c = d[i++];
		if (c == '\'') {
			int a = i < n ? hexval(d[i]) : -1, b = i + 1 < n ? hexval(d[i + 1]) : -1;
			i += 2;
			if (a < 0 || b < 0) continue;
			if (uskip) uskip--;
			else if (!g.skip && !g.hidden) {
				if (mac) put(doc, a * 16 + b >= 32 ? a * 16 + b : ' ');
				else put_1252(doc, a * 16 + b);
			}
			continue;
		}
		if (c == '*') {
			star = 1;
			continue;
		}
		if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'))) {
			int out = c == '\\' || c == '{' || c == '}' ? c : c == '~' ? 0xa0 : c == '_' ? '-' : c == '\n' || c == '\r' ? '\n' : 0;
			if (out && !g.skip && !g.hidden) put_char(doc, out);
			continue;
		}
		char word[32];
		int len = 0, has = 0, neg = 0;
		long param = 0;
		for (i--; i < n && ((d[i] >= 'a' && d[i] <= 'z') || (d[i] >= 'A' && d[i] <= 'Z')); i++)
			if (len < 31) word[len++] = d[i];
		word[len] = 0;
		if (i < n && d[i] == '-') {
			neg = 1;
			i++;
		}
		for (; i < n && d[i] >= '0' && d[i] <= '9'; i++, has = 1)
			if (param < 100000000) param = param * 10 + d[i] - '0';
		if (neg) param = -param;
		if (i < n && d[i] == ' ') i++;
		if (!strcmp(word, "bin")) {
			if (has && param > 0) i = param < (long)(n - i) ? i + param : n;
			continue;
		}
		if (!strcmp(word, "u")) {
			uint32_t u = param < 0 ? param + 65536 : param;
			if (!g.skip && !g.hidden) {
				if (u >= 0xd800 && u < 0xdc00) high = u;
				else if (u >= 0xdc00 && u < 0xe000) {
					if (high) put_char(doc, 0x10000 + ((high - 0xd800) << 10) + (u - 0xdc00));
					high = 0;
				} else put_char(doc, u);
			}
			uskip = g.uc;
			continue;
		}
		/* A control word ends what \uN was to skip. */
		uskip = 0;
		if (star || rtf_skipped(word)) {
			/* {\*\word ...}: a destination a reader may ignore. */
			int known = !strcmp(word, "shppict") || !strcmp(word, "fldrslt");
			if (!known) g.skip = 1;
			star = 0;
			continue;
		}
		int sym = rtf_symbol(word);
		if (sym) {
			if (!g.skip && !g.hidden) put_char(doc, sym);
		} else if (!strcmp(word, "b")) {
			g.bold = !has || param;
			if (!g.skip) put_bold(doc, g.bold);
		} else if (!strcmp(word, "plain")) {
			g.bold = g.hidden = 0;
			if (!g.skip) put_bold(doc, 0);
		} else if (!strcmp(word, "v")) g.hidden = !has || param;
		else if (!strcmp(word, "uc")) g.uc = param < 0 ? 0 : param > 8 ? 8 : param;
		else if (!strcmp(word, "mac")) mac = 1;
		else if (!strcmp(word, "ansi") || !strcmp(word, "pc") || !strcmp(word, "pca")) mac = 0;
	}
	return 0;
}

/* ----------------------------------------------- OLE compound documents */

enum { OLE_END = 0xfffffffeu };

typedef struct {
	const uint8_t *d;
	size_t n;
	int shift;
	uint32_t ssz, cutoff;
	uint8_t *mini, *minifat;	/* the small streams and their chain table */
	size_t mini_n, minifat_n;
	int root;			/* the root entry has been read */
} Ole;

typedef struct {
	const Ole *o;
	int mini;
	uint32_t start, size, at, sector;
} OleStream;

static const uint8_t *ole_sector(const Ole *o, uint32_t s)
{
	uint64_t at = ((uint64_t)s + 1) << o->shift;
	return s < 0xfffffff0u && at + o->ssz <= o->n ? o->d + at : NULL;
}

static uint32_t ole_next(const Ole *o, uint32_t s)
{
	uint32_t per = o->ssz / 4, i = s / per, fat = OLE_END;
	if (i < 109) fat = le32(o->d + 0x4c + 4 * i);
	else {
		/* Beyond the header's table: a chain of sectors that list more. */
		uint32_t x = le32(o->d + 0x44);
		i -= 109;
		for (int guard = 0; guard < 65536; guard++) {
			const uint8_t *p = ole_sector(o, x);
			if (!p) break;
			if (i < per - 1) {
				fat = le32(p + 4 * i);
				break;
			}
			i -= per - 1;
			x = le32(p + 4 * (per - 1));
		}
	}
	const uint8_t *p = ole_sector(o, fat);
	return p ? le32(p + 4 * (s % per)) : OLE_END;
}

/* A whole chain of ordinary sectors, for the small things kept in memory. */
static uint8_t *ole_chain(const Ole *o, uint32_t start, size_t size)
{
	if (!size || size > o->n) return NULL;
	uint8_t *buf = malloc(size);
	if (!buf) return NULL;
	size_t got = 0;
	for (uint32_t s = start; got < size; s = ole_next(o, s)) {
		const uint8_t *p = ole_sector(o, s);
		size_t take = size - got < o->ssz ? size - got : o->ssz;
		if (!p) {
			free(buf);
			return NULL;
		}
		memcpy(buf + got, p, take);
		got += take;
	}
	return buf;
}

static int ole_open(Ole *o, const uint8_t *d, size_t n)
{
	static const uint8_t magic[8] = { 0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1 };
	memset(o, 0, sizeof *o);
	if (n < 1536 || memcmp(d, magic, 8)) return -1;
	o->d = d;
	o->n = n;
	o->shift = le16(d + 0x1e);
	if (o->shift != 9 && o->shift != 12) return -1;
	o->ssz = 1u << o->shift;
	if (n < 2 * (size_t)o->ssz) return -1;
	o->cutoff = le32(d + 0x38);
	if (le16(d + 0x20) != 6 || o->cutoff > 65536) return -1;
	return 0;
}

static void ole_close(Ole *o)
{
	free(o->mini);
	free(o->minifat);
}

/* A directory entry by name. Fills the stream; 0 if found. */
static int ole_find(Ole *o, const char *name, OleStream *st)
{
	size_t len = strlen(name);
	uint32_t s = le32(o->d + 0x30);
	for (int guard = 0; guard < 4096; guard++, s = ole_next(o, s)) {
		const uint8_t *p = ole_sector(o, s);
		if (!p) break;
		for (uint32_t e = 0; e + 128 <= o->ssz; e += 128) {
			const uint8_t *x = p + e;
			int type = x[0x42];
			if (type == 5 && !o->root) {
				/* The root entry holds the small streams. It is read
				 * once, whether or not that works: each reading
				 * copies up to the whole file, a damaged directory
				 * can name a root many times over, and the copies
				 * of all but the last were never freed. */
				o->root = 1;
				uint32_t size = le32(x + 0x78), count = le32(o->d + 0x40);
				if (size && count && count < 65536) {
					o->mini = ole_chain(o, le32(x + 0x74), size);
					o->mini_n = o->mini ? size : 0;
					size_t fat = (size_t)count * o->ssz;
					o->minifat = ole_chain(o, le32(o->d + 0x3c), fat);
					o->minifat_n = o->minifat ? fat : 0;
				}
				continue;
			}
			if (type != 2 || le16(x + 0x40) != 2 * len + 2) continue;
			size_t i;
			for (i = 0; i < len && x[2 * i] == (uint8_t)name[i] && !x[2 * i + 1]; i++) ;
			if (i < len) continue;
			st->o = o;
			st->start = le32(x + 0x74);
			st->size = le32(x + 0x78);
			st->mini = st->size < o->cutoff;
			st->at = 0;
			st->sector = st->start;
			return 0;
		}
	}
	return -1;
}

/* Bytes of a stream. Reading forward follows the chain from where the
 * last read stopped. */
static int ole_read(OleStream *st, uint32_t off, uint32_t len, uint8_t *out)
{
	const Ole *o = st->o;
	uint32_t unit = st->mini ? 64 : o->ssz;
	if (off > st->size || len > st->size - off) return -1;
	while (len) {
		uint32_t idx = off / unit, in = off % unit, take = unit - in < len ? unit - in : len;
		if (idx < st->at) {
			st->at = 0;
			st->sector = st->start;
		}
		for (; st->at < idx; st->at++) {
			if (st->mini) {
				/* The sector number is the file's: times 4 it need
				 * not fit 32 bits. */
				if (!slot_ok(st->sector, 4, o->minifat_n)) return -1;
				st->sector = le32(o->minifat + (size_t)st->sector * 4);
			} else {
				if (!ole_sector(o, st->sector)) return -1;
				st->sector = ole_next(o, st->sector);
			}
		}
		const uint8_t *p;
		if (st->mini) {
			if (!slot_ok(st->sector, 64, o->mini_n)) return -1;
			p = o->mini + (size_t)st->sector * 64;
		} else if (!(p = ole_sector(o, st->sector)))
			return -1;
		memcpy(out, p + in, take);
		out += take;
		off += take;
		len -= take;
	}
	return 0;
}

/* ---------------------------------------------------------------- Word */

typedef struct {
	Doc *doc;
	uint32_t fields;	/* a bit for each open field: 1 while in its code */
	int depth, codes;
	int cell;		/* the last character was a cell mark */
} WordText;

static void word_char(WordText *w, unsigned c, int wide)
{
	Doc *doc = w->doc;
	int cell = w->cell;
	w->cell = 0;
	switch (c) {
	case 19:	/* a field begins with its code, which is not text */
		if (w->depth < 32) {
			w->fields |= 1u << w->depth;
			w->codes++;
		}
		w->depth++;
		return;
	case 20:	/* the field's result follows */
		if (w->depth && w->depth <= 32 && w->fields & 1u << (w->depth - 1)) {
			w->fields &= ~(1u << (w->depth - 1));
			w->codes--;
		}
		return;
	case 21:
		if (!w->depth) return;
		w->depth--;
		if (w->depth < 32 && w->fields & 1u << w->depth) {
			w->fields &= ~(1u << w->depth);
			w->codes--;
		}
		return;
	}
	if (w->codes) return;
	switch (c) {
	case 7:
		/* Each cell ends with this mark, and so does the row. */
		if (cell && doc->n && doc->text[doc->n - 1] == '\t') doc->text[doc->n - 1] = '\n';
		else put(doc, '\t');
		w->cell = 1;
		return;
	case 11: case 12: case 13: case 14: put(doc, '\n'); return;
	case 9: put(doc, '\t'); return;
	case 30: put(doc, '-'); return;
	case 31: return;
	}
	if (c < 32) return;
	if (wide) put_char(doc, c);
	else put_1252(doc, c);
}

static int word_load(const uint8_t *d, size_t n, Doc *doc)
{
	Ole o;
	OleStream main, table;
	uint8_t fib[0x1aa], *clx = NULL;
	int ret = -1;
	doc->err = "This is not a Word document that Preview can read.";
	if (ole_open(&o, d, n)) return -1;
	if (ole_find(&o, "WordDocument", &main) || main.size < 0x200 || ole_read(&main, 0, sizeof fib, fib)) goto out;
	unsigned ident = le16(fib), flags = le16(fib + 0x0a);
	if (flags & 0x100) {
		doc->err = "The document is protected with a password.";
		goto out;
	}
	int old;	/* Word 6 and 95: 8-bit text and no table stream */
	uint32_t count, fc_clx, lcb_clx;
	if (ident == 0xa5ec) {
		old = 0;
		count = le32(fib + 0x4c);
		fc_clx = le32(fib + 0x1a2);
		lcb_clx = le32(fib + 0x1a6);
		if (ole_find(&o, flags & 0x200 ? "1Table" : "0Table", &table)) goto out;
	} else if (ident == 0xa5dc) {
		old = 1;
		count = le32(fib + 0x34);
		fc_clx = le32(fib + 0x160);
		lcb_clx = flags & 4 ? le32(fib + 0x164) : 0;
		table = main;
	} else
		goto out;
	if (count > 0x3fffffff) goto out;
	WordText w = { .doc = doc };
	uint8_t buf[512];
	if (!lcb_clx) {
		/* Not fast-saved: the text is in one run from fcMin. */
		uint32_t fc = le32(fib + 0x18);
		if (!old) goto out;
		for (uint32_t done = 0; done < count && !doc->partial;) {
			uint32_t take = count - done < sizeof buf ? count - done : sizeof buf;
			if (fc > 0x7fffffff - done || ole_read(&main, fc + done, take, buf)) {
				doc->partial = 1;
				break;
			}
			for (uint32_t i = 0; i < take; i++) word_char(&w, buf[i], 0);
			done += take;
		}
		ret = 0;
		goto out;
	}
	if (lcb_clx > table.size || lcb_clx > (8u << 20) || !(clx = malloc(lcb_clx)) || ole_read(&table, fc_clx, lcb_clx, clx)) goto out;
	/* Skip the property runs before the piece table. */
	uint32_t i = 0;
	while (span_ok(i, 3, lcb_clx) && clx[i] == 1) i += 3 + le16(clx + i + 1);
	if (!span_ok(i, 5, lcb_clx) || clx[i] != 2) goto out;
	uint32_t len = le32(clx + i + 1);
	const uint8_t *plc = clx + i + 5;
	if (len > lcb_clx - i - 5 || len < 16) goto out;
	uint32_t pieces = (len - 4) / 12;
	ret = 0;
	for (uint32_t k = 0; k < pieces && !doc->partial; k++) {
		uint32_t cp0 = le32(plc + 4 * k), cp1 = le32(plc + 4 * k + 4), fc = le32(plc + 4 * (pieces + 1) + 8 * k + 2);
		if (cp0 >= count) break;
		if (cp1 > count) cp1 = count;
		if (cp1 <= cp0) continue;
		int wide = !old && !(fc & 0x40000000);
		fc &= 0x3fffffff;
		if (!old && !wide) fc /= 2;
		uint32_t bytes = (cp1 - cp0) << wide;
		for (uint32_t done = 0; done < bytes && !doc->partial;) {
			uint32_t take = bytes - done < sizeof buf ? bytes - done : sizeof buf;
			if (fc > 0x7fffffff - done || ole_read(&main, fc + done, take, buf)) {
				doc->partial = 1;
				break;
			}
			if (wide)
				for (uint32_t j = 0; j + 1 < take; j += 2) word_char(&w, le16(buf + j), 1);
			else
				for (uint32_t j = 0; j < take; j++) word_char(&w, buf[j], 0);
			done += take;
		}
	}
out:
	free(clx);
	ole_close(&o);
	return ret;
}

/* ----------------------------------------------------------------- zip */

/* One member of a zip archive, unpacked: at most max bytes of it.
 * *cut is set if there was more. NULL if it is not there. */
static uint8_t *zip_member(const uint8_t *d, size_t n, const char *name, size_t max, size_t *size, int *cut)
{
	size_t len = strlen(name), end;
	if (n < 22) return NULL;
	for (end = n - 22;; end--) {
		if (le32(d + end) == 0x06054b50) break;
		if (!end || n - end > 66000) return NULL;
	}
	size_t at = le32(d + end + 16);
	unsigned count = le16(d + end + 10);
	for (unsigned i = 0; i < count; i++) {
		if (!span_ok(at, 46, n) || le32(d + at) != 0x02014b50) return NULL;
		unsigned method = le16(d + at + 10), nlen = le16(d + at + 28);
		size_t packed = le32(d + at + 20), whole = le32(d + at + 24), local = le32(d + at + 42);
		size_t entry = 46 + nlen + le16(d + at + 30) + le16(d + at + 32);
		if (!span_ok(at, entry, n)) return NULL;
		size_t next = at + entry;
		if (nlen != len || memcmp(d + at + 46, name, len)) {
			at = next;
			continue;
		}
		if (!span_ok(local, 30, n) || le32(d + local) != 0x04034b50) return NULL;
		size_t head = 30 + le16(d + local + 26) + le16(d + local + 28);
		if (!span_ok(local, head, n)) return NULL;
		size_t data = local + head;
		if (!span_ok(data, packed, n) || (method != 0 && method != 8)) return NULL;
		if (method == 0) whole = packed;
		size_t want = whole < max ? whole : max;
		uint8_t *out = malloc(want + 1);
		if (!out) return NULL;
		if (method == 0) memcpy(out, d + data, want);
		else {
			Inflate *z = malloc(sizeof *z);
			if (!z) {
				free(out);
				return NULL;
			}
			inflate_init(z, d + data, packed, 0);
			long got = inflate_read(z, out, want);
			free(z);
			if (got < 0) got = 0;
			if ((size_t)got < want) *cut = 1;
			want = got;
		}
		if (want < whole) *cut = 1;
		*size = want;
		return out;
	}
	return NULL;
}

/* ----------------------------------------------------------------- XML */

/* The value of an attribute in a tag's text, or NULL. */
static const char *attr(const char *tag, size_t n, const char *name, size_t *len)
{
	size_t k = strlen(name);
	for (size_t i = 1; i + k + 2 < n; i++) {
		if (tag[i - 1] != ' ' && tag[i - 1] != '\n' && tag[i - 1] != '\t' && tag[i - 1] != '\r') continue;
		if (memcmp(tag + i, name, k) || tag[i + k] != '=') continue;
		char q = tag[i + k + 1];
		if (q != '"' && q != '\'') continue;
		const char *v = tag + i + k + 2, *e = memchr(v, q, n - (i + k + 2));
		if (!e) return NULL;
		*len = e - v;
		return v;
	}
	return NULL;
}

/* Character data: UTF-8 with entities. Runs of blanks become one space
 * when `collapse` is set (OpenDocument). */
static void xml_text(Doc *doc, const char *s, size_t n, int collapse, int *space)
{
	for (size_t i = 0; i < n;) {
		uint32_t c = (unsigned char)s[i++];
		if (c == '&') {
			const char *e = memchr(s + i, ';', n - i < 10 ? n - i : 10);
			if (e) {
				size_t k = e - (s + i);
				const char *x = s + i;
				uint32_t v = 0;
				if (k > 1 && x[0] == '#') {
					if (x[1] == 'x' || x[1] == 'X')
						for (size_t j = 2; j < k; j++) v = v * 16 + (hexval(x[j]) < 0 ? 0 : hexval(x[j]));
					else
						for (size_t j = 1; j < k; j++) v = v * 10 + (x[j] >= '0' && x[j] <= '9' ? x[j] - '0' : 0);
				} else if (k == 3 && !memcmp(x, "amp", 3)) v = '&';
				else if (k == 2 && !memcmp(x, "lt", 2)) v = '<';
				else if (k == 2 && !memcmp(x, "gt", 2)) v = '>';
				else if (k == 4 && !memcmp(x, "quot", 4)) v = '"';
				else if (k == 4 && !memcmp(x, "apos", 4)) v = '\'';
				if (v) {
					c = v;
					i += k + 1;
				}
			}
		} else if (c >= 0xc0) {
			int more = c >= 0xf0 ? 3 : c >= 0xe0 ? 2 : 1;
			c &= 0x3f >> more;
			for (; more && i < n && ((unsigned char)s[i] & 0xc0) == 0x80; more--) c = c << 6 | ((unsigned char)s[i++] & 0x3f);
			if (more) c = '?';
		} else if (c >= 0x80)
			c = '?';
		if (c == '\r' || c == '\n' || (collapse && (c == ' ' || c == '\t'))) {
			if (collapse && *space) continue;
			c = ' ';
			*space = 1;
		} else
			*space = 0;
		put_char(doc, c);
	}
}

static int tag_is(const char *name, size_t n, const char *want)
{
	return strlen(want) == n && !memcmp(name, want, n);
}

/* word/document.xml of a .docx, or content.xml of an .odt. A cut-off
 * part gives the text up to the cut. */
static void xml_load(Doc *doc, const char *x, size_t n, int odt)
{
	int in_t = 0, in_ppr = 0, in_rpr = 0, run_bold = 0, para_bold = 0, body = !odt, para = 0, space = 1;
	char skip[24] = "";	/* inside this element: nothing counts */
	size_t i = 0;
	while (i < n && !doc->partial) {
		const char *lt = memchr(x + i, '<', n - i);
		size_t stop = lt ? (size_t)(lt - x) : n;
		if (stop > i && !skip[0] && (odt ? body && para > 0 : in_t)) xml_text(doc, x + i, stop - i, odt, &space);
		if (!lt) break;
		const char *gt = memchr(lt, '>', n - stop);
		if (!gt) break;
		const char *tag = lt + 1;
		size_t len = gt - tag;
		i = gt - x + 1;
		if (!len || tag[0] == '?' || tag[0] == '!') continue;
		int closing = tag[0] == '/', empty = tag[len - 1] == '/';
		const char *name = tag + closing;
		size_t nlen = 0;
		while (name + nlen < gt && name[nlen] != ' ' && name[nlen] != '/' && name[nlen] != '\n' && name[nlen] != '\t' &&
		       name[nlen] != '\r')
			nlen++;
		if (skip[0]) {
			if (closing && tag_is(name, nlen, skip)) skip[0] = 0;
			continue;
		}
		size_t vlen;
		const char *v;
		if (!odt) {
			if (tag_is(name, nlen, "w:t")) in_t = !closing && !empty;
			else if (tag_is(name, nlen, "w:p")) {
				if (closing) put(doc, '\n');
				if (closing || !empty) {
					para_bold = run_bold = in_ppr = in_rpr = 0;
					put_bold(doc, 0);
				}
			} else if (tag_is(name, nlen, "w:pPr")) in_ppr = !closing && !empty;
			else if (tag_is(name, nlen, "w:rPr")) in_rpr = !closing && !empty;
			else if (tag_is(name, nlen, "w:r")) {
				if (closing) {
					run_bold = 0;
					put_bold(doc, para_bold);
				}
			} else if (tag_is(name, nlen, "w:b") && in_rpr && !in_ppr && !closing) {
				v = attr(tag, len, "w:val", &vlen);
				run_bold = !(v && vlen && (v[0] == '0' || v[0] == 'f'));
				put_bold(doc, run_bold || para_bold);
			} else if (tag_is(name, nlen, "w:pStyle") && (v = attr(tag, len, "w:val", &vlen))) {
				if ((vlen >= 7 && (!memcmp(v, "Heading", 7) || !memcmp(v, "heading", 7))) || (vlen >= 5 && !memcmp(v, "Title", 5))) {
					para_bold = 1;
					put_bold(doc, 1);
				}
			} else if (tag_is(name, nlen, "w:tc") || tag_is(name, nlen, "w:tr")) {
				if (closing) put_cell(doc, name[3] == 'r');
			} else if (closing || in_ppr) continue;
			else if (tag_is(name, nlen, "w:tab")) put(doc, '\t');
			else if (tag_is(name, nlen, "w:br") || tag_is(name, nlen, "w:cr")) put(doc, '\n');
			else if (tag_is(name, nlen, "w:noBreakHyphen")) put(doc, '-');
			else if (tag_is(name, nlen, "mc:Fallback") && !empty) strcpy(skip, "mc:Fallback");
			continue;
		}
		if (tag_is(name, nlen, "office:body")) body = !closing;
		else if (!body) continue;
		else if (tag_is(name, nlen, "text:p") || tag_is(name, nlen, "text:h")) {
			int head = name[5] == 'h';
			if (empty) put(doc, '\n');
			else if (closing) {
				if (para > 0) para--;
				/* A paragraph inside another belongs to a frame or note. */
				put(doc, '\n');
				if (head) put_bold(doc, 0);
			} else {
				para++;
				if (head) put_bold(doc, 1);
			}
			space = 1;
		} else if (tag_is(name, nlen, "table:table-cell") || tag_is(name, nlen, "table:table-row")) {
			if (closing) put_cell(doc, name[12] == 'r');
		} else if (closing) continue;
		else if (tag_is(name, nlen, "text:tab")) {
			put(doc, '\t');
			space = 1;
		} else if (tag_is(name, nlen, "text:line-break")) {
			put(doc, '\n');
			space = 1;
		} else if (tag_is(name, nlen, "text:s")) {
			int count = 1;
			if ((v = attr(tag, len, "text:c", &vlen))) {
				count = 0;
				for (size_t j = 0; j < vlen && j < 3 && v[j] >= '0' && v[j] <= '9'; j++) count = count * 10 + v[j] - '0';
			}
			while (count-- > 0) put(doc, ' ');
		} else if (!empty && (tag_is(name, nlen, "text:tracked-changes") || tag_is(name, nlen, "office:annotation") ||
				      tag_is(name, nlen, "svg:desc") || tag_is(name, nlen, "svg:title") ||
				      tag_is(name, nlen, "text:note") || tag_is(name, nlen, "office:forms"))) {
			memcpy(skip, name, nlen);
			skip[nlen] = 0;
		}
	}
}

static int zip_load(const uint8_t *d, size_t n, int odt, long max_work, Doc *doc)
{
	size_t size = 0;
	int cut = 0;
	uint8_t *x = zip_member(d, n, odt ? "content.xml" : "word/document.xml", max_work, &size, &cut);
	if (!x) {
		doc->err = odt ? "This is not an OpenDocument text that Preview can read." : "This is not a Word document that Preview can read.";
		return -1;
	}
	xml_load(doc, (const char *)x, size, odt);
	free(x);
	if (cut) doc->partial = 1;
	return 0;
}

/* --------------------------------------------------------------- front */

static int ends(const char *name, const char *ext)
{
	size_t a = name ? strlen(name) : 0, b = strlen(ext);
	if (a < b) return 0;
	for (size_t i = 0; i < b; i++)
		if ((name[a - b + i] | 0x20) != ext[i]) return 0;
	return 1;
}

int doc_sniff(const uint8_t *d, size_t n, const char *name, const char *mactype)
{
	if (n >= 6 && !memcmp(d, "{\\rtf", 5)) return DOC_RTF;
	if (n >= 8 && !memcmp(d, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8)) {
		/* Spreadsheets and much else use the same container. */
		if (ends(name, ".doc") || ends(name, ".dot")) return DOC_WORD;
		if (mactype && (!memcmp(mactype, "W8BN", 4) || !memcmp(mactype, "W6BN", 4))) return DOC_WORD;
		return 0;
	}
	if (n >= 30 && !memcmp(d, "PK\3\4", 4)) {
		/* An OpenDocument file says what it is in its first member. */
		static const char odt[] = "mimetypeapplication/vnd.oasis.opendocument.text";
		if (n >= 30 + sizeof odt - 1 && !memcmp(d + 30, odt, sizeof odt - 1) && (n == 30 + sizeof odt - 1 || d[30 + sizeof odt - 1] != '-'))
			return DOC_ODT;
		if (ends(name, ".odt")) return DOC_ODT;
		if (ends(name, ".docx") || ends(name, ".docm") || ends(name, ".dotx")) return DOC_DOCX;
	}
	return 0;
}

const char *doc_kind_name(int kind)
{
	static const char *const names[] = { "", "Rich Text document", "Word document", "Word document", "OpenDocument text" };
	return kind >= 0 && kind <= DOC_ODT ? names[kind] : "";
}

void doc_free(Doc *doc)
{
	free(doc->text);
	memset(doc, 0, sizeof *doc);
}

int doc_load(int kind, const uint8_t *d, size_t n, long max_text, long max_work, Doc *doc)
{
	memset(doc, 0, sizeof *doc);
	/* At most a gigabyte, so that the text's buffer can double. */
	doc->max = max_text < 256 ? 256 : max_text > (1L << 30) ? 1L << 30 : max_text;
	doc->blank = 3;		/* no empty lines before the text */
	if (max_work < 65536) max_work = 65536;
	int ret;
	switch (kind) {
	case DOC_RTF: ret = rtf_load(d, n, doc); break;
	case DOC_WORD: ret = word_load(d, n, doc); break;
	case DOC_DOCX: ret = zip_load(d, n, 0, max_work, doc); break;
	case DOC_ODT: ret = zip_load(d, n, 1, max_work, doc); break;
	default: ret = -1;
	}
	if (ret || !doc->text) {
		int partial = doc->partial;
		const char *err = ret ? doc->err : NULL;
		doc_free(doc);
		if (!err) err = partial ? "The document is damaged." : "The document has no text.";
		doc->err = err;
		return -1;
	}
	/* No bold switches or empty lines at the end. */
	while (doc->n && (doc->text[doc->n - 1] == '\n' || doc->text[doc->n - 1] == DOC_BOLD_ON || doc->text[doc->n - 1] == DOC_BOLD_OFF ||
			  doc->text[doc->n - 1] == ' ' || doc->text[doc->n - 1] == '\t'))
		doc->n--;
	doc->text[doc->n] = 0;
	doc->err = NULL;
	if (!doc->n) {
		doc_free(doc);
		doc->err = "The document has no text.";
		return -1;
	}
	return 0;
}
