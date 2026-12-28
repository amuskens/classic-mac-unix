/*
 * test_doc.c - host test of the document readers (doc.h) and of Preview
 * showing their text: test_doc DOCS [SHOTS]. Reads desktop/tests/docs,
 * which tools/mkdocs.sh made with textutil, pandoc and by hand.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "preview.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { SW = 640, SH = 480 };
static uint8_t pix[SW * SH];
static const char *dir, *shots;

static void shot(int w, int h, const char *name)
{
	if (!shots) return;
	char path[1024];
	snprintf(path, sizeof path, "%s/doc-%s.ppm", shots, name);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	for (int y = 0; y < h; y++)
		for (int x = 0; x < w; x++) fwrite(desk_palette[pix[y * SW + x]], 1, 3, f);
	fclose(f);
}

/* The text of a file without the bold switches, or NULL. *raw keeps them. */
static char *text_of(const char *name, Doc *raw)
{
	char path[1024];
	size_t n;
	snprintf(path, sizeof path, "%s/%s", dir, name);
	const uint8_t *d = preview_map(path, &n);
	if (!d) return NULL;
	int kind = doc_sniff(d, n, name, NULL);
	if (!kind || doc_load(kind, d, n, 1 << 20, 4 << 20, raw)) return NULL;
	char *out = malloc(raw->n + 1);
	size_t k = 0;
	for (size_t i = 0; i < raw->n; i++)
		if (raw->text[i] != DOC_BOLD_ON && raw->text[i] != DOC_BOLD_OFF) out[k++] = raw->text[i];
	out[k] = 0;
	return out;
}

static int ends_with(const char *s, const char *tail)
{
	size_t a = strlen(s), b = strlen(tail);
	return a >= b && !strcmp(s + a - b, tail);
}

static const char body[] =
	"The first paragraph has plain words, bold words and plain words again.\n"
	"Accents: caf\x8e, na\x95ve, \xaer\xbf, se\x96or, Z\x9frich. Quotes: \xd2" "double\xd3 and \xd4single\xd5. "
	"Dashes: en \xd0 em \xd1. Symbols: \xdb \xa5 \xc9 \xaa \xa9\n"
	"Beyond MacRoman: Dvor\x87k, L\x97" "dz, 10 x 4.\n";

static void samples(void)
{
	static const struct {
		const char *name;
		int bold, table;
	} list[] = {
		{ "sample.textutil.rtf", 1, 1 }, { "sample.textutil.doc", 0, 1 }, { "sample.textutil.docx", 1, 0 },
		{ "sample.textutil.odt", 0, 0 }, { "sample.pandoc.rtf", 1, 0 }, { "sample.pandoc.docx", 1, 1 },
		{ "sample.pandoc.odt", 0, 1 }
	};
	for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++) {
		Doc raw;
		char *t = text_of(list[i].name, &raw);
		CHECK(t != NULL, "%s: not read", list[i].name);
		if (!t) continue;
		CHECK(strstr(t, "Preview test document\n") != NULL, "%s: heading", list[i].name);
		CHECK(strstr(t, body) != NULL, "%s: body", list[i].name);
		CHECK(ends_with(t, "any window.\nThe last line."), "%s: end", list[i].name);
		CHECK(!raw.partial, "%s: partial", list[i].name);
		if (list[i].bold) CHECK(strstr(raw.text, "\1bold words\2") != NULL, "%s: bold", list[i].name);
		if (list[i].table) CHECK(strstr(t, "Cell A1\tCell B1\nCell A2\tCell B2\n") != NULL, "%s: table", list[i].name);
		CHECK(strstr(t, "First item\n") && strstr(t, "Second item\n"), "%s: list", list[i].name);
		for (size_t k = 0; k < raw.n; k++) {
			unsigned char c = raw.text[k];
			if (c < 32 && c != '\n' && c != '\t' && c != DOC_BOLD_ON && c != DOC_BOLD_OFF) {
				CHECK(0, "%s: byte %d in the text", list[i].name, c);
				break;
			}
		}
		free(t);
		doc_free(&raw);
	}
}

static void others(void)
{
	Doc a, b;
	char *doc = text_of("long.textutil.doc", &a), *docx = text_of("long.textutil.docx", &b);
	CHECK(doc && docx && !strcmp(doc, docx), "the long .doc and .docx have the same text");
	if (doc) {
		CHECK(!strncmp(doc, "Paragraph 1 of the long document. Lines", 39), "long: start");
		CHECK(strstr(doc, "\nParagraph 150 of the long document.") && ends_with(doc, "\nThe last line."), "long: end");
		int lines = 1;
		for (char *c = doc; *c; c++) lines += *c == '\n';
		CHECK(lines == 151, "long: %d paragraphs", lines);
		doc_free(&a);
	}
	if (docx) doc_free(&b);
	free(doc);
	free(docx);

	doc = text_of("ascii.textutil.doc", &a);
	CHECK(doc && !strcmp(doc, "Plain ASCII only.\nThe last line."), "ascii.doc");
	if (doc) doc_free(&a);
	free(doc);
	doc = text_of("synthetic.word97.doc", &a);
	CHECK(doc && !strcmp(doc, "Small caf\x8e \xd2quoted\xd3. link text\nA1\tB1\nDvor\x87k wide\nThe last line."),
	      "8-bit and 16-bit pieces, a field and cells in small streams: %s", doc ? doc : "(none)");
	if (doc) doc_free(&a);
	free(doc);
	doc = text_of("synthetic.word6.doc", &a);
	CHECK(doc && !strcmp(doc, "Word six caf\x8e.\nThe last line."), "Word 6 layout");
	if (doc) doc_free(&a);
	free(doc);

	/* A limit on the text cuts it short and says so. */
	char path[1024];
	size_t n;
	snprintf(path, sizeof path, "%s/long.textutil.docx", dir);
	const uint8_t *d = preview_map(path, &n);
	if (d) {
		CHECK(!doc_load(DOC_DOCX, d, n, 1000, 4 << 20, &a) && a.partial && a.n <= 1000 && a.n > 900, "text limit");
		doc_free(&a);
		/* And so does a limit on the unpacked XML. */
		CHECK(!doc_load(DOC_DOCX, d, n, 1 << 20, 65536, &a) && a.partial && a.n > 1000 && a.n < 49000, "work limit: %zu", a.n);
		doc_free(&a);
	}
}

static void rtf(const char *src, const char *want, const char *what)
{
	Doc d;
	int r = doc_load(DOC_RTF, (const uint8_t *)src, strlen(src), 1 << 16, 1 << 16, &d);
	if (!want) {
		CHECK(r, "%s: should have no text", what);
		if (!r) doc_free(&d);
		return;
	}
	CHECK(!r && !strcmp(d.text, want), "%s: got \"%s\"", what, r ? d.err : d.text);
	if (!r) doc_free(&d);
}

static void rtf_cases(void)
{
	rtf("{\\rtf1\\ansi Hello\\par world}", "Hello\nworld", "paragraphs");
	rtf("{\\rtf1\\ansi{\\fonttbl{\\f0 Times;}}{\\info{\\title Secret}}{\\*\\unknown stuff}Text}", "Text", "skipped groups");
	rtf("{\\rtf1\\ansi a\\u8212?b \\uc2\\u233??c \\uc0\\u8364 d}", "a\xd1" "b \x8e" "c \xdb" "d", "unicode and its fallback");
	rtf("{\\rtf1\\ansi caf\\'e9 \\'93q\\'94 \\{x\\} a\\~b \\emdash\\bullet\\tab z}", "caf\x8e \xd2q\xd3 {x} a\xca" "b \xd1\xa5\tz", "escapes");
	rtf("{\\rtf1\\mac caf\\'8e}", "caf\x8e", "Mac character set");
	rtf("{\\rtf1 a{\\b b{\\b0 c}d}e\\plain f}", "a\1b\2c\1d\2ef", "bold follows groups");
	rtf("{\\rtf1 a{\\pict\\bin5 }}}}}b}c", "ac", "binary data");
	rtf("{\\rtf1 a{\\v hidden}b{\\field{\\*\\fldinst HYPERLINK x}{\\fldrslt link}}}", "ablink", "hidden text and fields");
	rtf("{\\rtf1 \\par\\par a\\par\\par\\par\\par\\par b  \\par}", "a\n\n\nb", "empty paragraphs");
	rtf("{\\rtf1{\\info x}}", NULL, "no text");
	rtf("{\\rtf1 unfinished {\\b bold", "unfinished \1bold", "cut off");
	char deep[3000] = "{\\rtf1 ";
	for (int i = 0; i < 1000; i++) strcat(deep, "{");
	strcat(deep, "x");
	rtf(deep, "x", "deep nesting");

	CHECK(doc_sniff((const uint8_t *)"{\\rtf1 x}", 9, "a.txt", NULL) == DOC_RTF, "RTF by content");
	CHECK(doc_sniff((const uint8_t *)"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8, "a.xls", NULL) == 0, "a spreadsheet is not ours");
	CHECK(doc_sniff((const uint8_t *)"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8, "A.DOC", NULL) == DOC_WORD, "Word by name");
	CHECK(doc_sniff((const uint8_t *)"\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8, "Letter", "W8BN") == DOC_WORD, "Word by type");
	uint8_t zip[64] = "PK\3\4";
	CHECK(doc_sniff(zip, sizeof zip, "a.docx", NULL) == DOC_DOCX && doc_sniff(zip, sizeof zip, "a.zip", NULL) == 0, "docx by name");
	CHECK(doc_ascii(0x8e) == 'e' && doc_ascii('a') == 'a' && doc_ascii(0xaa) == 0xaa, "plain letters");
}

/* Damaged copies of every file must not crash or hang the readers. */
static void damage(void)
{
	static const char *const names[] = {
		"sample.textutil.rtf", "sample.textutil.doc", "sample.textutil.docx", "sample.textutil.odt", "sample.pandoc.rtf",
		"sample.pandoc.docx", "sample.pandoc.odt", "long.textutil.docx", "synthetic.word97.doc", "synthetic.word6.doc",
		"ascii.textutil.doc"
	};
	uint32_t seed = 12345;
#define RND() (seed = seed * 1664525u + 1013904223u, seed >> 8)
	int read = 0, total = 0;
	for (unsigned f = 0; f < sizeof names / sizeof names[0]; f++) {
		char path[1024];
		size_t n;
		snprintf(path, sizeof path, "%s/%s", dir, names[f]);
		const uint8_t *d = preview_map(path, &n);
		if (!d) continue;
		int kind = doc_sniff(d, n, names[f], NULL);
		uint8_t *copy = malloc(n);
		for (int v = 0; v < 400; v++, total++) {
			size_t len = n;
			memcpy(copy, d, n);
			if (v % 4 == 0) len = RND() % n;
			else
				for (int k = 1 + RND() % 8; k > 0; k--) {
					/* Headers and tables are near the ends and in the first sectors. */
					size_t at = v % 4 == 1 ? RND() % (n < 2048 ? n : 2048) : RND() % n;
					copy[at] = v % 2 ? RND() : copy[at] ^ 1 << RND() % 8;
				}
			Doc doc;
			if (!doc_load(kind, copy, len, 1 << 20, 1 << 20, &doc)) {
				read++;
				doc_free(&doc);
			}
		}
		free(copy);
	}
	printf("damaged documents: %d of %d still gave text\n", read, total);
}

/* ------------------------------------------------------- hostile files */

static void le(uint8_t *p, uint32_t v, int bytes)
{
	for (int i = 0; i < bytes; i++) p[i] = v >> (8 * i);
}

/* A Word 6 file, built here, whose text is kept in the small streams:
 * 64-byte sectors with a chain table of their own. In the second copy the
 * chain leads to small sector 0x3fffffff. Its entry in the table would be
 * at byte 0xfffffffc, and "sector * 4 + 4" is 0 in 32 bits, so the check
 * passed and the entry was read from in front of the table. Only a 32-bit
 * build shows that (make test32, under the sanitizer); on a 64-bit host
 * the old check held, and both say the document is damaged. */
static void small_sector_chain(void)
{
	enum { SEC = 512, END = 0xfffffffe };
	for (int bad = 0; bad < 2; bad++) {
		/* The header, then sectors 0 to 4: the chain table, the
		 * directory, the small streams' chain table, and two that
		 * hold the 16 small sectors. */
		uint8_t *d = calloc(6, SEC), *fat = d + SEC, *dir = d + 2 * SEC, *small = d + 3 * SEC, *stream = d + 4 * SEC;
		memcpy(d, "\xd0\xcf\x11\xe0\xa1\xb1\x1a\xe1", 8);
		le(d + 0x1e, 9, 2), le(d + 0x20, 6, 2);
		le(d + 0x2c, 1, 4), le(d + 0x30, 1, 4), le(d + 0x38, 4096, 4);
		le(d + 0x3c, 2, 4), le(d + 0x40, 1, 4), le(d + 0x44, END, 4);
		memset(d + 0x4c, 0xff, 436);
		le(d + 0x4c, 0, 4);
		memset(fat, 0xff, SEC);
		le(fat, 0xfffffffd, 4), le(fat + 4, END, 4), le(fat + 8, END, 4), le(fat + 12, 4, 4), le(fat + 16, END, 4);
		dir[0x42] = 5, le(dir + 0x74, 3, 4), le(dir + 0x78, 2 * SEC, 4);
		uint8_t *e = dir + 128;
		for (int i = 0; i < 12; i++) e[2 * i] = "WordDocument"[i];
		le(e + 0x40, 26, 2), e[0x42] = 2, le(e + 0x74, 0, 4), le(e + 0x78, 2 * SEC, 4);
		/* The file header takes small sectors 0 to 6; the text is in
		 * sector 12, so the reader follows the chain past 7 to 11
		 * without reading them. */
		memset(small, 0xff, SEC);
		for (int i = 0; i < 15; i++) le(small + 4 * i, i + 1, 4);
		if (bad) le(small + 4 * 6, 0x3fffffff, 4);
		le(stream, 0xa5dc, 2), le(stream + 0x18, 0x300, 4), le(stream + 0x34, 16, 4);
		memcpy(stream + 0x300, "Sixteen letters.", 16);
		Doc doc;
		int r = doc_load(DOC_WORD, d, 6 * SEC, 1 << 20, 1 << 20, &doc);
		if (!bad) CHECK(!r && !strcmp(doc.text, "Sixteen letters."), "text in small sectors: %s", r ? doc.err : doc.text);
		else CHECK(r && strstr(doc.err, "damaged"), "a chain to small sector 0x3fffffff: %s", r ? doc.err : doc.text);
		doc_free(&doc);
		free(d);
	}
}

static int send(Preview *p, Surface *s, int kind, int x, int y, int code, int mods, int value)
{
	struct desk_event e = { .kind = kind, .x = x, .y = y, .code = code, .mods = mods, .value = value };
	Rect damage;
	return pv_event(p, s, &e, &damage);
}

static int ink(Rect r)
{
	int n = 0;
	for (int y = r.y0; y < r.y1; y++)
		for (int x = r.x0; x < r.x1; x++) n += pix[y * SW + x] == C_BLACK;
	return n;
}

static void viewer(void)
{
	char path[1024];
	size_t size;
	snprintf(path, sizeof path, "%s/long.textutil.docx", dir);
	CHECK(preview_file_kind(path, NULL) == PV_TEXT, "kind of %s", path);
	CHECK(!strcmp(preview_kind_name(path, NULL), "Word document"), "kind name: %s", preview_kind_name(path, NULL));
	const uint8_t *d = preview_map(path, &size);
	if (!d) return;
	Preview p;
	Surface s;
	int w, h;
	pv_init(&p, d, size, "long.textutil.docx", NULL, 1 << 20);
	CHECK(p.kind == PV_TEXT && !pv_probe(&p), "probe");
	pv_best_size(&p, SW, SH, &w, &h);
	CHECK(w == 500 && h == SH, "best size %dx%d", w, h);
	w = 400;
	h = 300;
	surface_init(&s, pix, w, h, SW);
	pv_resize(&p, w, h);
	CHECK(!pv_load(&p), "load: %s", p.message);
	pv_resize(&p, w, h);
	pv_draw(&p, &s);
	shot(w, h, "1-open");
	Rect a = rect_make(0, PV_TOOLBAR_H, w - PV_BAR, h - PV_TOOLBAR_H - PV_BAR);
	int lines = p.lines;
	CHECK(lines > 600 && p.full_h > 10000 && p.scale == 1, "%d lines, height %d", lines, p.full_h);
	CHECK(ink(a) > 2000, "text is drawn: %d black pixels", ink(a));
	/* No line is wider than the window: the right margin stays white. */
	CHECK(!ink(rect_make(a.x1 - 9, a.y0, 9, a.y1 - a.y0)), "right margin");
	CHECK(pv_edit(&p) == DESK_EDIT_ALL, "edit menu without a selection");

	/* Scrolling moves the pixels: the same as drawing again. */
	static uint8_t moved[SW * SH];
	send(&p, &s, DESK_EV_SCROLL, 100, 80, 0, 0, 3);
	send(&p, &s, DESK_EV_KEY, 0, 0, 109, 0, 1);	/* Page Down */
	send(&p, &s, DESK_EV_SCROLL, 100, 80, 0, 0, -1);
	CHECK(p.sy == 48 + (a.y1 - a.y0 - 24), "scrolled to %d", p.sy);
	memcpy(moved, pix, sizeof pix);
	pv_draw(&p, &s);
	CHECK(!memcmp(moved, pix, sizeof pix), "a scrolled document equals a redrawn one");
	send(&p, &s, DESK_EV_KEY, 0, 0, 107, 0, 1);	/* End */
	CHECK(p.sy == p.full_h - (a.y1 - a.y0), "end: %d", p.sy);
	pv_draw(&p, &s);
	shot(w, h, "2-end");
	send(&p, &s, DESK_EV_KEY, 0, 0, 102, 0, 1);	/* Home */

	/* Drag over the first words, then copy. */
	pv_draw(&p, &s);
	int before = ink(a);
	send(&p, &s, DESK_EV_MOUSE_DOWN, 4, PV_TOOLBAR_H + 14, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_MOVE, 80, PV_TOOLBAR_H + 14, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_UP, 80, PV_TOOLBAR_H + 14, 0, 0, 0);
	size_t n = 0;
	char *copy = pv_copy(&p, &n);
	CHECK(copy && n > 5 && n < 30 && !strncmp(copy, "Paragraph 1 of the long document", n), "dragged selection: %zu bytes", n);
	free(copy);
	CHECK(pv_edit(&p) == (DESK_EDIT_ALL | DESK_EDIT_COPY) && ink(a) > before + 300, "selection shows and can be copied");
	memcpy(moved, pix, sizeof pix);
	pv_draw(&p, &s);
	CHECK(!memcmp(moved, pix, sizeof pix), "a dragged selection equals a redrawn one");
	shot(w, h, "3-selected");
	/* Shift-click two lines down extends it. */
	send(&p, &s, DESK_EV_MOUSE_DOWN, 80, PV_TOOLBAR_H + 14 + 30, 0, DESK_MOD_SHIFT, 0);
	send(&p, &s, DESK_EV_MOUSE_UP, 80, PV_TOOLBAR_H + 14 + 30, 0, 0, 0);
	copy = pv_copy(&p, &n);
	CHECK(copy && n > 100 && n < 200 && !memchr(copy, 1, n) && !memchr(copy, '\n', n), "extended selection: %zu bytes", n);
	free(copy);
	/* Select All copies everything, with Mac line ends. */
	pv_select_all(&p);
	copy = pv_copy(&p, &n);
	CHECK(copy && n == 49706 && copy[n - 15] == '\r' && !memchr(copy, '\n', n), "select all: %zu bytes", n);
	free(copy);
	send(&p, &s, DESK_EV_MOUSE_DOWN, 300, PV_TOOLBAR_H + 100, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_UP, 300, PV_TOOLBAR_H + 100, 0, 0, 0);
	CHECK(pv_edit(&p) == DESK_EDIT_ALL, "a click ends the selection");

	/* Larger text needs more lines; the place in the text is kept. */
	send(&p, &s, DESK_EV_SCROLL, 100, 80, 0, 0, 40);
	send(&p, &s, DESK_EV_KEY, 0, 0, 13, DESK_MOD_META, 1);	/* Command-= */
	CHECK(p.scale == 2 && p.lines > lines * 3 / 2 && p.sy > 960 * 2, "larger: %d lines at %d", p.lines, p.sy);
	pv_draw(&p, &s);
	CHECK(!ink(rect_make(a.x1 - 9, a.y0, 9, a.y1 - a.y0)), "right margin when larger");
	shot(w, h, "4-larger");
	send(&p, &s, DESK_EV_KEY, 0, 0, 19, DESK_MOD_META, 1);	/* Command-R does nothing to text */
	CHECK(p.turn == 0, "text does not turn");
	send(&p, &s, DESK_EV_KEY, 0, 0, 11, DESK_MOD_META, 1);	/* Command-0 */
	CHECK(p.scale == 1 && p.lines == lines, "back to %d lines", p.lines);
	/* A narrow window. */
	surface_init(&s, pix, 340, 150, SW);
	pv_resize(&p, 340, 150);
	pv_draw(&p, &s);
	CHECK(p.lines > lines, "narrower: %d lines", p.lines);
	pv_free(&p);

	/* Bold, tabs and accents, to look at. */
	snprintf(path, sizeof path, "%s/sample.textutil.rtf", dir);
	d = preview_map(path, &size);
	if (d) {
		pv_init(&p, d, size, "sample.textutil.rtf", NULL, 1 << 20);
		surface_init(&s, pix, 500, 330, SW);
		pv_resize(&p, 500, 330);
		CHECK(!pv_load(&p), "load rtf: %s", p.message);
		pv_resize(&p, 500, 330);
		pv_draw(&p, &s);
		shot(500, 330, "5-sample");
		pv_free(&p);
	}
	/* A damaged document says so in the window. */
	pv_init(&p, (const uint8_t *)"PK\3\4 this is no archive at all, only its first four bytes", 57, "broken.docx", NULL, 1 << 20);
	CHECK(p.kind == PV_TEXT && pv_load(&p) && p.message[0], "a broken .docx is refused with a message");
	pv_free(&p);

	/* Quick Look: the start of the text on a sheet. */
	surface_init(&s, pix, 300, 200, SW);
	gfx_fill(&s, s.clip, C_GRAY2);
	Rect area = rect_make(20, 10, 260, 180);
	gfx_set_clip(&s, area);
	CHECK(preview_render(path, NULL, &s, area) == 1, "render a document");
	CHECK(ink(area) > 500 && pix[5 * SW + 5] == C_GRAY2 && pix[100 * SW + 290] == C_GRAY2 && pix[100 * SW + 275] == C_WHITE, "render placement");
	shot(300, 200, "6-quicklook");
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	dir = argv[1];
	shots = argc > 2 ? argv[2] : NULL;
	palette_init();
	samples();
	others();
	rtf_cases();
	damage();
	small_sector_chain();
	viewer();
	printf("test_doc: %d failures\n", failures);
	return failures != 0;
}
