/*
 * test_pdf.c - host test of the PDF reader and renderer (pdf.h) and of
 * Preview showing pages: test_pdf PDFS [SHOTS]. Reads desktop/tests/pdfs,
 * which tools/mkpdfs.py wrote. The hostile files at the end are written
 * here, object by object.
 */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "preview.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { SW = 640, SH = 480 };
static uint8_t pix[SW * SH];
static const char *dir, *shots;

enum { RED = 0xff0000, GREEN = 0x00ff00, BLUE = 0x0000ff, YELLOW = 0xffff00, BLACK = 0, WHITE = 0xffffff, GRAY = 0x808080, PALE = 0xd2d2d2 };

static void rgb_at(const Pic *p, int x, int y, int *r, int *g, int *b)
{
	if (p->gray) {
		*r = *g = *b = p->px[y * p->w + x];
		return;
	}
	unsigned v = ((const uint16_t *)p->px)[y * p->w + x];
	*r = (v >> 11) << 3 | v >> 13;
	*g = (v >> 5 & 63) << 2 | (v >> 9 & 3);
	*b = (v & 31) << 3 | (v >> 2 & 7);
}

static int is(const Pic *p, int x, int y, int want, int slack)
{
	int r, g, b;
	if (x < 0 || y < 0 || x >= p->w || y >= p->h) return 0;
	rgb_at(p, x, y, &r, &g, &b);
	return abs(r - (want >> 16)) <= slack && abs(g - (want >> 8 & 255)) <= slack && abs(b - (want & 255)) <= slack;
}

#define AT(p, x, y, want) CHECK(is(p, x, y, want, 12), "%s: pixel %d,%d is not %06x", name, x, y, want)

/* Pixels in a box that are far from white. */
static int ink(const Pic *p, int x0, int y0, int x1, int y1)
{
	int n = 0, r, g, b;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++) {
			rgb_at(p, x, y, &r, &g, &b);
			n += r + g + b < 500;
		}
	return n;
}

static void save(const Pic *p, const char *name, int page)
{
	if (!shots) return;
	char path[1024];
	int r, g, b;
	snprintf(path, sizeof path, "%s/pdf-%s-%d.ppm", shots, name, page + 1);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", p->w, p->h);
	for (int y = 0; y < p->h; y++)
		for (int x = 0; x < p->w; x++) {
			rgb_at(p, x, y, &r, &g, &b);
			fputc(r, f), fputc(g, f), fputc(b, f);
		}
	fclose(f);
}

static Pdf *open_file(const char *name, const uint8_t **d, size_t *n)
{
	char path[1024];
	const char *err = NULL;
	snprintf(path, sizeof path, "%s/%s.pdf", dir, name);
	*d = preview_map(path, n);
	Pdf *pdf = *d ? pdf_open(*d, *n, 4 << 20, &err) : NULL;
	CHECK(pdf != NULL, "%s: %s", name, err ? err : "cannot be mapped");
	return pdf;
}

/* A page at a pixel a point. */
static int page_of(Pdf *pdf, const char *name, int page, int gray, Pic *pic, int *skipped)
{
	const char *err = NULL;
	int w, h;
	if (pdf_page_size(pdf, page, &w, &h) || pdf_render(pdf, page, w, h, gray, pic, &err, skipped)) {
		CHECK(0, "%s page %d: %s", name, page + 1, err ? err : "no size");
		return -1;
	}
	save(pic, name, page);
	return 0;
}

static void shapes(const char *name)
{
	const uint8_t *d;
	size_t n;
	Pic p;
	Pdf *pdf = open_file(name, &d, &n);
	if (!pdf) return;
	CHECK(pdf_pages(pdf) == 1, "%s: %d pages", name, pdf_pages(pdf));
	if (!page_of(pdf, name, 0, 0, &p, NULL)) {
		CHECK(p.w == 200 && p.h == 120, "%s: %dx%d", name, p.w, p.h);
		AT(&p, 14, 14, RED);	AT(&p, 30, 30, GREEN);	/* a circle on the red square */
		AT(&p, 80, 30, GREEN);	AT(&p, 130, 30, BLUE);	AT(&p, 175, 30, YELLOW);
		AT(&p, 55, 30, WHITE);	AT(&p, 5, 5, WHITE);
		AT(&p, 30, 95, BLACK);	AT(&p, 13, 75, WHITE);	/* the triangle */
		AT(&p, 65, 105, GRAY);	AT(&p, 80, 90, WHITE);	/* even-odd: a hole */
		AT(&p, 115, 90, BLUE);	AT(&p, 130, 90, WHITE);	/* a stroked square */
		AT(&p, 170, 90, RED);	AT(&p, 155, 90, WHITE);	AT(&p, 190, 90, WHITE);	AT(&p, 170, 115, WHITE);	/* clipped */
		pic_free(&p);
	}
	/* The same page in grays, and at three times the size. */
	const char *err;
	if (!pdf_render(pdf, 0, 600, 360, 1, &p, &err, NULL)) {
		/* Yellow is a light gray, the triangle black, the corner white. */
		CHECK(p.gray && abs(p.px[90 * 600 + 525] - 227) < 3 && p.px[285 * 600 + 90] == 0 && p.px[15 * 600 + 15] == 255, "%s: gray page", name);
		pic_free(&p);
	}
	pdf_close(pdf);
}

static void colours(const char *name, int pages, const int *want)
{
	const uint8_t *d;
	size_t n;
	Pic p;
	Pdf *pdf = open_file(name, &d, &n);
	if (!pdf) return;
	CHECK(pdf_pages(pdf) == pages, "%s: %d pages", name, pdf_pages(pdf));
	for (int i = 0; i < pages && i < pdf_pages(pdf); i++) {
		if (page_of(pdf, name, i, 0, &p, NULL)) continue;
		CHECK(is(&p, p.w - 5, p.h - 5, want[i], 12), "%s page %d: wrong colour", name, i + 1);
		if (!strcmp(name, "modern") && i == 1) {
			/* Turned a quarter: 200 x 120 stands upright. */
			CHECK(p.w == 120 && p.h == 200 && is(&p, 40, 50, BLACK, 12) && is(&p, 100, 150, GREEN, 12), "%s: turned page", name);
		} else if (!strcmp(name, "modern") && i == 2) CHECK(p.w == 100 && p.h == 120, "%s: cropped page is %dx%d", name, p.w, p.h);
		else CHECK(p.w == 200 && p.h == 120 && is(&p, 50, 80, BLACK, 12), "%s page %d: black square", name, i + 1);
		pic_free(&p);
	}
	int w, h;
	CHECK(pdf_page_size(pdf, pages, &w, &h) < 0 && pdf_page_size(pdf, -1, &w, &h) < 0, "%s: a page too far", name);
	pdf_close(pdf);
}

static void images(void)
{
	const char *name = "images";
	const uint8_t *d;
	size_t n;
	Pic p;
	int skipped = 0;
	Pdf *pdf = open_file(name, &d, &n);
	if (!pdf) return;
	if (!page_of(pdf, name, 0, 0, &p, &skipped)) {
		AT(&p, 20, 20, RED);	AT(&p, 40, 20, GREEN);	AT(&p, 20, 40, BLUE);	AT(&p, 40, 40, YELLOW);	/* Flate, PNG predictor */
		AT(&p, 80, 12, BLACK);	AT(&p, 80, 22, WHITE);	/* gray */
		AT(&p, 115, 20, RED);	AT(&p, 125, 20, GREEN);	AT(&p, 135, 20, BLUE);	AT(&p, 145, 20, YELLOW);	AT(&p, 115, 40, YELLOW);	/* indexed, 4 bits */
		AT(&p, 170, 30, RED);	AT(&p, 190, 30, WHITE);	/* a stencil in the fill colour */
		CHECK(is(&p, 20, 80, RED, 40) && is(&p, 40, 100, YELLOW, 40), "JPEG image");
		AT(&p, 80, 80, BLUE);	AT(&p, 80, 100, WHITE);	/* soft mask */
		AT(&p, 120, 80, GREEN);	AT(&p, 140, 80, YELLOW);	AT(&p, 120, 100, RED);	AT(&p, 140, 100, BLUE);	/* turned a quarter */
		AT(&p, 180, 90, PALE);	/* fax: not read, a gray place */
		AT(&p, 220, 25, RED);	AT(&p, 230, 25, GREEN);	AT(&p, 220, 35, BLUE);	AT(&p, 230, 35, YELLOW);	/* inline */
		CHECK(skipped == 1, "images: %d things skipped", skipped);
		pic_free(&p);
	}
	pdf_close(pdf);
}

static void text(void)
{
	const char *name = "text";
	const uint8_t *d;
	size_t n;
	Pic p;
	Pdf *pdf = open_file(name, &d, &n);
	if (!pdf) return;
	if (!page_of(pdf, name, 0, 0, &p, NULL)) {
		/* Words are where the file puts them, at about its sizes. */
		int big = ink(&p, 18, 16, 180, 48), body = ink(&p, 18, 60, 200, 76);
		CHECK(big > 500 && body > 250 && big > body, "heading %d, a line of text %d", big, body);
		CHECK(!ink(&p, 0, 0, 300, 14) && !ink(&p, 0, 0, 16, 200), "margins are white");
		CHECK(!ink(&p, 198, 60, 300, 76), "invisible text is not drawn");
		CHECK(ink(&p, 18, 74, 110, 88) > 80 && ink(&p, 18, 88, 80, 102) > 60, "TJ and ' lines");
		CHECK(ink(&p, 18, 108, 130, 124) > 150, "bold");
		int r, g, b, red = 0;
		for (int y = 128; y < 144; y++)
			for (int x = 18; x < 140; x++) {
				rgb_at(&p, x, y, &r, &g, &b);
				red += r > 200 && g < 80 && b < 80;
			}
		CHECK(red > 100, "red text: %d pixels", red);
		CHECK(ink(&p, 198, 128, 232, 144) > 30 && !ink(&p, 236, 128, 300, 144), "a font with widths and a Unicode map");
		CHECK(ink(&p, 18, 166, 100, 184) > 60, "text in a form");
		pic_free(&p);
	}
	pdf_close(pdf);
}

static void refused(void)
{
	const char *err = NULL;
	static const char junk[] = "%PDF-1.4\nthere is nothing here that could be a page\n%%EOF\n";
	CHECK(!pdf_open((const uint8_t *)junk, sizeof junk - 1, 1 << 20, &err) && err, "a PDF with no objects");
	CHECK(!pdf_open((const uint8_t *)"hello, world", 12, 1 << 20, &err) && err, "not a PDF");
	/* An encrypted file is refused by name. */
	char path[1024];
	size_t n;
	snprintf(path, sizeof path, "%s/shapes.pdf", dir);
	const uint8_t *d = preview_map(path, &n);
	if (!d) return;
	uint8_t *copy = malloc(n + 32);
	const char *at = memmem(d, n, "/Size", 5);
	size_t k = at - (const char *)d;
	memcpy(copy, d, k);
	memcpy(copy + k, "/Encrypt 1 0 R ", 15);
	memcpy(copy + k + 15, d + k, n - k);
	CHECK(!pdf_open(copy, n + 15, 1 << 20, &err) && err && strstr(err, "encrypted"), "encrypted: %s", err ? err : "opened");
	free(copy);
}

/* Damaged copies must not crash or hang. */
static void damage(void)
{
	static const char *const names[] = { "shapes", "text", "images", "modern", "filters", "update" };
	uint32_t seed = 777;
#define RND() (seed = seed * 1664525u + 1013904223u, seed >> 8)
	int opened = 0, total = 0;
	for (unsigned f = 0; f < sizeof names / sizeof names[0]; f++) {
		char path[1024];
		size_t n;
		snprintf(path, sizeof path, "%s/%s.pdf", dir, names[f]);
		const uint8_t *d = preview_map(path, &n);
		if (!d) continue;
		uint8_t *copy = malloc(n);
		for (int v = 0; v < 400; v++, total++) {
			size_t len = n;
			memcpy(copy, d, n);
			if (v % 5 == 0) len = 1 + RND() % n;
			else
				for (int k = 1 + RND() % 6; k > 0; k--) {
					size_t at = RND() % n;
					copy[at] = v % 2 ? RND() : copy[at] ^ 1 << RND() % 8;
				}
			const char *err;
			Pdf *pdf = pdf_open(copy, len, 1 << 20, &err);
			if (!pdf) continue;
			opened++;
			for (int page = 0; page < pdf_pages(pdf) && page < 6; page++) {
				Pic p;
				int w, h;
				if (!pdf_page_size(pdf, page, &w, &h) && !pdf_render(pdf, page, w > 300 ? 300 : w, h > 300 ? 300 : h, v & 1, &p, &err, NULL)) pic_free(&p);
			}
			pdf_close(pdf);
		}
		free(copy);
	}
	printf("damaged PDFs: %d of %d still opened\n", opened, total);
}

/* ------------------------------------------------------- hostile files */

typedef struct {
	uint8_t d[32768];
	size_t n, off[12];
} Mk;

static void mk(Mk *m, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	m->n += vsnprintf((char *)m->d + m->n, sizeof m->d - m->n, fmt, ap);
	va_end(ap);
}

/* "num 0 obj", and where it is. */
static void mk_obj(Mk *m, int num)
{
	m->off[num] = m->n;
	mk(m, "%d 0 obj\n", num);
}

/* Open a copy of exactly the file's size, so that the sanitizer sees a
 * read past its end. The copy is the caller's to free after pdf_close. */
static Pdf *mk_open_with(const Mk *m, uint8_t **copy, const char *name, long max_work)
{
	const char *err = NULL;
	*copy = malloc(m->n);
	memcpy(*copy, m->d, m->n);
	Pdf *pdf = pdf_open(*copy, m->n, max_work, &err);
	CHECK(pdf && pdf_pages(pdf) == 1, "%s: %s", name, pdf ? "not one page" : err);
	return pdf;
}

static Pdf *mk_open(const Mk *m, uint8_t **copy, const char *name)
{
	return mk_open_with(m, copy, name, 1 << 20);
}

static const char page_tree[] = "<< /Type /Catalog /Pages 2 0 R >>", pages[] = "<< /Type /Pages /Kids [3 0 R] /Count 1 >>";
static const char red[] = "1 0 0 rg 0 0 100 100 re f\n";

/* An object stream whose /Length is an object held in a second object
 * stream. Opening the first makes room for it in the list of open
 * streams, reads its /Length, which opens the second and moves the list,
 * and then went on writing through the pointer it had into the old list:
 * a write to freed memory, and the first stream's objects (here the whole
 * page tree) were lost. */
static void nested_object_streams(void)
{
	const char *name = "nested object streams";
	static Mk m;
	char inner[512], pairs[64];
	uint8_t *copy;
	Pic p;
	memset(&m, 0, sizeof m);
	int a = snprintf(inner, sizeof inner, "%s ", page_tree), b = a + snprintf(inner + a, sizeof inner - a, "%s ", pages);
	int len = b + snprintf(inner + b, sizeof inner - b, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents 8 0 R >>");
	int first = snprintf(pairs, sizeof pairs, "1 0 2 %d 3 %d ", a, b);
	mk(&m, "%%PDF-1.5\n");
	mk_obj(&m, 4);
	mk(&m, "<< /Type /ObjStm /N 3 /First %d /Length 5 0 R >>\nstream\n%s%s\nendstream\nendobj\n", first, pairs, inner);
	mk_obj(&m, 6);
	mk(&m, "<< /Type /ObjStm /N 1 /First 4 /Length 8 >>\nstream\n5 0 %-4d\nendstream\nendobj\n", first + len);
	mk_obj(&m, 8);
	mk(&m, "<< /Length %d >>\nstream\n%sendstream\nendobj\n", (int)sizeof red - 1, red);
	mk_obj(&m, 7);
	mk(&m, "<< /Type /XRef /Size 9 /W [1 2 1] /Root 1 0 R /Length 36 >>\nstream\n");
	/* Objects 1 to 3 are in stream 4, object 5 (the length) in stream 6. */
	const int kind[9] = { 0, 2, 2, 2, 1, 2, 1, 1, 1 }, where[9] = { 0, 4, 4, 4, 0, 6, 0, 0, 0 }, index[9] = { 0, 0, 1, 2 };
	for (int i = 0; i < 9; i++) {
		unsigned v = kind[i] == 1 ? (unsigned)m.off[i] : where[i];
		m.d[m.n++] = kind[i];
		m.d[m.n++] = v >> 8;
		m.d[m.n++] = v;
		m.d[m.n++] = index[i];
	}
	mk(&m, "\nendstream\nendobj\nstartxref\n%d\n%%%%EOF\n", (int)m.off[7]);
	Pdf *pdf = mk_open(&m, &copy, name);
	if (pdf && !page_of(pdf, name, 0, 0, &p, NULL)) {
		AT(&p, 50, 50, RED);
		pic_free(&p);
	}
	pdf_close(pdf);
	free(copy);
}

/* A file with no table, so that every "n g obj" is looked for, and an
 * object stream that lists objects with negative numbers. Those were
 * looked up in the table before its start. */
static void negative_object_numbers(void)
{
	const char *name = "negative object numbers";
	static Mk m;
	uint8_t *copy;
	memset(&m, 0, sizeof m);
	mk(&m, "%%PDF-1.5\n1 0 obj\n%s\nendobj\n2 0 obj\n%s\nendobj\n", page_tree, pages);
	mk(&m, "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>\nendobj\n");
	mk(&m, "4 0 obj\n<< /Type /ObjStm /N 3 /First 24 /Length 28 >>\nstream\n-3 0 -1000000000 0 9 0   null\nendstream\nendobj\n");
	Pdf *pdf = mk_open(&m, &copy, name);
	pdf_close(pdf);
	free(copy);
}

static uint32_t adler32(const uint8_t *p, size_t n)
{
	uint32_t a = 1, b = 0;
	for (size_t i = 0; i < n; i++) a = (a + p[i]) % 65521, b = (b + a) % 65521;
	return b << 16 | a;
}

/* data as a zlib stream of one stored block. Returns its length. */
static int zstore(uint8_t *z, const uint8_t *data, int len)
{
	int n = 0;
	z[n++] = 0x78, z[n++] = 0x01, z[n++] = 1;
	z[n++] = len, z[n++] = len >> 8, z[n++] = ~len, z[n++] = ~len >> 8;
	memcpy(z + n, data, len);
	n += len;
	uint32_t sum = adler32(data, len);
	z[n++] = sum >> 24, z[n++] = sum >> 16, z[n++] = sum >> 8, z[n++] = sum;
	return n;
}

/* `count` object streams of 60000 bytes behind Flate, the first holding
 * the page tree, each but the last naming its /Filter by an object held
 * in the next. Is the file opened? The next stream is read while this one
 * is, and each was once allowed what was left when it began: twenty of
 * them held twenty times the allowance. */
static int chained_object_streams(int count, long max_work)
{
	enum { EACH = 60000, MOST = 8 };
	if (count > MOST) count = MOST;
	size_t cap = (size_t)count * (EACH + 512) + 4096, n = 0, off[31] = { 0 };
	uint8_t *d = malloc(cap), *data = malloc(EACH), *z = malloc(EACH + 16);
	n += (size_t)snprintf((char *)d + n, cap - n, "%%PDF-1.5\n");
	for (int k = 0; k < count; k++) {
		char head[256], objs[200];
		int first, a;
		if (!k) {
			int o2 = snprintf(objs, sizeof objs, "%s ", page_tree), o3 = o2 + snprintf(objs + o2, sizeof objs - o2, "%s ", pages);
			snprintf(objs + o3, sizeof objs - o3, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>");
			first = snprintf(head, sizeof head, "1 0 2 %d 3 %d ", o2, o3);
		} else {
			snprintf(objs, sizeof objs, "/FlateDecode");
			first = snprintf(head, sizeof head, "%d 0 ", 20 + k);
		}
		a = first + snprintf(head + first, sizeof head - first, "%s", objs);
		memset(data, ' ', EACH);
		memcpy(data, head, (size_t)a);
		int zn = zstore(z, data, EACH);
		off[10 + k] = n;
		n += (size_t)snprintf((char *)d + n, cap - n, "%d 0 obj\n<< /Type /ObjStm /N %d /First %d /Length %d /Filter ", 10 + k, k ? 1 : 3, first, zn);
		n += (size_t)(k < count - 1 ? snprintf((char *)d + n, cap - n, "%d 0 R", 21 + k) : snprintf((char *)d + n, cap - n, "/FlateDecode"));
		n += (size_t)snprintf((char *)d + n, cap - n, " >>\nstream\n");
		memcpy(d + n, z, (size_t)zn);
		n += (size_t)zn;
		n += (size_t)snprintf((char *)d + n, cap - n, "\nendstream\nendobj\n");
	}
	off[30] = n;
	n += (size_t)snprintf((char *)d + n, cap - n, "30 0 obj\n<< /Type /XRef /Size 31 /W [1 4 1] /Root 1 0 R /Length 186 >>\nstream\n");
	/* 1 to 3 are in stream 10; the filter's name 20+k is in stream 10+k */
	for (int i = 0; i < 31; i++) {
		int kind = i == 30 || (i >= 10 && i < 10 + count) ? 1 : (i >= 1 && i <= 3) || (i > 20 && i < 20 + count) ? 2 : 0;
		uint32_t v = kind == 1 ? (uint32_t)off[i] : kind == 2 ? (i <= 3 ? 10 : (uint32_t)i - 10) : 0;
		d[n++] = (uint8_t)kind, d[n++] = v >> 24, d[n++] = v >> 16, d[n++] = v >> 8, d[n++] = v;
		d[n++] = i == 2 ? 1 : i == 3 ? 2 : 0;
	}
	n += (size_t)snprintf((char *)d + n, cap - n, "\nendstream\nendobj\nstartxref\n%d\n%%%%EOF\n", (int)off[30]);
	uint8_t *copy = malloc(n);
	memcpy(copy, d, n);
	const char *err = NULL;
	Pdf *pdf = pdf_open(copy, n, max_work, &err);
	int opened = pdf && pdf_pages(pdf) == 1;
	pdf_close(pdf);
	free(copy), free(d), free(data), free(z);
	return opened;
}

/* A page of 100 x 100 whose contents are object 4, named `times` times:
 * data (the rows as stored, each with its filter byte) behind Flate and a
 * PNG predictor over rows of `columns` pixels of `colors` 16-bit
 * components. */
static void predictor_pdf(Mk *m, int columns, int colors, const uint8_t *data, int len, int times)
{
	static uint8_t z[16384];
	int n = zstore(z, data, len);
	memset(m, 0, sizeof *m);
	mk(m, "%%PDF-1.4\n1 0 obj\n%s\nendobj\n2 0 obj\n%s\nendobj\n", page_tree, pages);
	mk(m, "3 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] /Contents [");
	for (int i = 0; i < times; i++) mk(m, "4 0 R ");
	mk(m, "] >>\nendobj\n");
	mk(m, "4 0 obj\n<< /Length %d /Filter /FlateDecode /DecodeParms << /Predictor 12 /Columns %d /Colors %d /BitsPerComponent 16 >> >>\nstream\n", n,
	   columns, colors);
	memcpy(m->d + m->n, z, n);
	m->n += n;
	mk(m, "\nendstream\nendobj\n");
}

/* A page whose contents are stored with a PNG predictor over rows of
 * `columns` 32-colour, 16-bit pixels. The reader keeps two rows of that
 * size; a million columns are 64 MB each, whatever memory the reader was
 * allowed, and it cleared and copied all of them. Such a stream is now
 * refused, which leaves the page white; the same data in rows it can
 * afford paints the page red. The row is its filter byte (0: none) and
 * then the page's contents, cut short. */
static void predictor_rows(int columns, int want)
{
	const char *name = columns > 1000 ? "predictor rows of 64 MB" : "predictor rows";
	static Mk m;
	uint8_t *copy, row[64] = { 0 };
	Pic p;
	memcpy(row + 1, red, sizeof red - 1);
	predictor_pdf(&m, columns, 32, row, sizeof red, 1);
	Pdf *pdf = mk_open(&m, &copy, name);
	if (pdf && !page_of(pdf, name, 0, 0, &p, NULL)) {
		AT(&p, 50, 50, want);
		pic_free(&p);
	}
	pdf_close(pdf);
	free(copy);
}

/* Rows of 5000 bytes, more than the rows are first given room for. The
 * first is blanks and at its end "paint the page green"; the second says
 * "as the row above" but for two bytes, which make it "paint the page
 * red". So the page is red only if the end of the row above was kept. */
static void predictor_long_rows(void)
{
	const char *name = "predictor rows of 5000 bytes";
	enum { ROW = 5000 };
	static Mk m;
	static uint8_t rows[2 * (ROW + 1)];
	uint8_t *copy, *one = rows + 1, *two = rows + ROW + 2;
	Pic p;
	int at = ROW - (int)sizeof red;
	memset(rows, 0, sizeof rows);
	memset(one, ' ', ROW);
	memcpy(one + at, "0 1 0 rg 0 0 100 100 re f\n", sizeof red - 1);
	rows[ROW + 1] = 2;	/* Up */
	two[at] = '1' - '0';
	two[at + 2] = (uint8_t)('0' - '1');
	predictor_pdf(&m, ROW / 2, 1, rows, sizeof rows, 1);
	Pdf *pdf = mk_open(&m, &copy, name);
	if (pdf && !page_of(pdf, name, 0, 0, &p, NULL)) {
		AT(&p, 50, 50, RED);
		pic_free(&p);
	}
	pdf_close(pdf);
	free(copy);
}

/* A page that names one stream of 27 bytes 2000 times as its contents,
 * with predictor rows of 2 MB: a quarter of the 8 MB Preview may give.
 * Each time the stream was opened two such rows were cleared, and for
 * its one short row all of them gone over and copied: 12 KB that cost
 * 24 GB of memory traffic. Now what is done follows what is read. */
static void predictor_many_short_rows(void)
{
	const char *name = "2000 short predictor rows";
	static Mk m;
	uint8_t *copy, row[64] = { 0 };
	Pic p;
	memcpy(row + 1, red, sizeof red - 1);
	predictor_pdf(&m, 32768, 32, row, sizeof red, 2000);
	clock_t t0 = clock();
	Pdf *pdf = mk_open_with(&m, &copy, name, 8 << 20);
	if (pdf && !page_of(pdf, name, 0, 0, &p, NULL)) {
		AT(&p, 50, 50, RED);
		pic_free(&p);
	}
	double took = (double)(clock() - t0) / CLOCKS_PER_SEC;
	CHECK(took < 1.0, "%s: %d bytes took %.1f s", name, (int)m.n, took);
	pdf_close(pdf);
	free(copy);
}

/* A table whose trailer names itself as its /XRefStm, the stream that a
 * file for old and new readers keeps beside its table. Reading the table
 * read that "stream", which was the table, and so on until the stack ran
 * out. Only a stream is read there now, and the file opens by its table. */
static void table_names_itself(void)
{
	const char *name = "a table that is its own /XRefStm";
	static Mk m;
	uint8_t *copy;
	memset(&m, 0, sizeof m);
	mk(&m, "%%PDF-1.5\n");
	mk_obj(&m, 1), mk(&m, "%s\nendobj\n", page_tree);
	mk_obj(&m, 2), mk(&m, "%s\nendobj\n", pages);
	mk_obj(&m, 3), mk(&m, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 100 100] >>\nendobj\n");
	int at = m.n;
	mk(&m, "xref\n0 4\n0000000000 65535 f \n");
	for (int i = 1; i < 4; i++) mk(&m, "%010d 00000 n \n", (int)m.off[i]);
	mk(&m, "trailer\n<< /Size 4 /Root 1 0 R /XRefStm %d >>\nstartxref\n%d\n%%%%EOF\n", at, at);
	Pdf *pdf = mk_open(&m, &copy, name);
	pdf_close(pdf);
	free(copy);
}

static void shot(const Preview *p, const char *name)
{
	if (!shots) return;
	char path[1024];
	snprintf(path, sizeof path, "%s/pdf-view-%s.ppm", shots, name);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", p->w, p->h);
	for (int y = 0; y < p->h; y++)
		for (int x = 0; x < p->w; x++) fwrite(desk_palette[pix[y * SW + x]], 1, 3, f);
	fclose(f);
}

static int send(Preview *p, Surface *s, int code, int mods)
{
	struct desk_event e = { .kind = DESK_EV_KEY, .code = code, .mods = mods, .value = 1 };
	Rect damage;
	int flags = pv_event(p, s, &e, &damage);
	if (flags & PV_RELOAD || pv_stale(p)) {
		pv_load(p);
		pv_resize(p, p->w, p->h);
	}
	pv_draw(p, s);
	return flags;
}

static void viewer(void)
{
	char path[1024];
	size_t size;
	snprintf(path, sizeof path, "%s/filters.pdf", dir);
	CHECK(preview_file_kind(path, NULL) == PV_PDF && !strcmp(preview_kind_name(path, NULL), "PDF document"), "kind of %s", path);
	const uint8_t *d = preview_map(path, &size);
	if (!d) return;
	Preview p;
	Surface s;
	int w, h;
	pv_init(&p, d, size, "filters.pdf", NULL, 1 << 20);
	CHECK(p.kind == PV_PDF && p.pages == 5 && !pv_probe(&p) && p.full_w == 200 && p.full_h == 120, "probe: %d pages, %dx%d", p.pages, p.full_w, p.full_h);
	pv_best_size(&p, SW, SH, &w, &h);
	surface_init(&s, pix, w, h, SW);
	pv_resize(&p, w, h);
	CHECK(!pv_load(&p), "load: %s", p.message);
	pv_resize(&p, w, h);
	pv_draw(&p, &s);
	shot(&p, "1-open");
	Rect a = rect_make(0, PV_TOOLBAR_H, w - PV_BAR, h - PV_TOOLBAR_H - PV_BAR);
	int cx = (a.x0 + a.x1) / 2, cy = (a.y0 + a.y1) / 2;
	const uint8_t *red = desk_palette[pix[(cy - 40) * SW + cx + 60]];
	CHECK(p.zoom == PV_ZOOM_ONE && p.pic.w == 200 && red[0] == 255 && !red[1] && !red[2], "page 1 is red at 100%%");
	/* Zooming in draws the page again, larger. */
	send(&p, &s, 13, DESK_MOD_META);
	send(&p, &s, 13, DESK_MOD_META);
	CHECK(p.zoom == 2048 && p.pic.w == 400 && p.pic.h == 240 && !pv_stale(&p), "200%%: page drawn %dx%d", p.pic.w, p.pic.h);
	shot(&p, "2-200");
	send(&p, &s, 11, DESK_MOD_META);	/* Command-0 */
	/* Page Down at the end of a page turns it. */
	send(&p, &s, 109, 0);
	const uint8_t *green = desk_palette[pix[(cy - 40) * SW + cx + 60]];
	CHECK(p.page == 1 && green[1] == 255 && !green[0], "page 2 is green");
	send(&p, &s, 106, 0);	/* Right */
	send(&p, &s, 106, 0);
	send(&p, &s, 106, 0);
	send(&p, &s, 106, 0);
	CHECK(p.page == 4, "the last page is page %d", p.page + 1);
	send(&p, &s, 105, 0);	/* Left */
	CHECK(p.page == 3, "back to page %d", p.page + 1);
	shot(&p, "3-page-4");
	send(&p, &s, 19, DESK_MOD_META);	/* Command-R */
	CHECK(p.turn == 1, "turned");
	shot(&p, "4-turned");
	/* Little memory: the page is drawn smaller and shown enlarged. */
	p.budget = 20000;
	send(&p, &s, 38, DESK_MOD_META);
	send(&p, &s, 13, DESK_MOD_META);
	CHECK(p.pic.px && p.pic.w < 150 && (long)p.pic.w * p.pic.h * 2 <= 20000, "small budget: %dx%d", p.pic.w, p.pic.h);
	pv_close(&p);

	/* Text, to look at. */
	snprintf(path, sizeof path, "%s/text.pdf", dir);
	d = preview_map(path, &size);
	if (d) {
		pv_init(&p, d, size, "text.pdf", NULL, 2 << 20);
		pv_probe(&p);
		surface_init(&s, pix, 620, 440, SW);
		pv_resize(&p, 620, 440);
		p.fit = 0;
		p.zoom = 2048;
		CHECK(!pv_load(&p), "load text: %s", p.message);
		pv_resize(&p, 620, 440);
		pv_draw(&p, &s);
		shot(&p, "5-text-200");
		pv_close(&p);
	}
	/* A file that is no PDF inside says so. */
	static const char junk[] = "%PDF-1.4\nnothing\n";
	pv_init(&p, (const uint8_t *)junk, sizeof junk - 1, "junk.pdf", NULL, 1 << 20);
	CHECK(p.kind == PV_PDF && p.message[0] && pv_probe(&p) < 0 && pv_load(&p) < 0, "a broken PDF is refused with a message");
	pv_close(&p);

	/* Quick Look: the first page fitted, with a frame. */
	surface_init(&s, pix, 300, 200, SW);
	gfx_fill(&s, s.clip, C_GRAY2);
	snprintf(path, sizeof path, "%s/filters.pdf", dir);
	CHECK(preview_render(path, NULL, &s, rect_make(20, 20, 100, 160)) == 1, "render a PDF");
	/* 200 x 120 into 100 x 160 is 100 x 60, from y = 20 + 50. */
	const uint8_t *in = desk_palette[pix[80 * SW + 100]];
	CHECK(in[0] == 255 && !in[1] && pix[60 * SW + 60] == C_GRAY2 && pix[140 * SW + 60] == C_GRAY2, "render placement");
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	dir = argv[1];
	shots = argc > 2 ? argv[2] : NULL;
	palette_init();
	shapes("shapes");
	shapes("wrong-table");
	colours("filters", 5, (const int[]){ RED, GREEN, BLUE, YELLOW, RED });
	colours("modern", 3, (const int[]){ RED, GREEN, BLUE });
	colours("update", 1, (const int[]){ GREEN });
	images();
	text();
	refused();
	damage();
	nested_object_streams();
	CHECK(chained_object_streams(3, 256L << 10), "three object streams in a chain, 180 KB of a 256 KB allowance: not opened");
	CHECK(!chained_object_streams(8, 256L << 10), "eight object streams in a chain held 480 KB of a 256 KB allowance");
	CHECK(chained_object_streams(8, 1L << 20), "eight object streams in a chain, 480 KB of 1 MB: not opened");
	negative_object_numbers();
	predictor_rows(100, RED);
	predictor_rows(1000000, WHITE);
	predictor_long_rows();
	predictor_many_short_rows();
	table_names_itself();
	viewer();
	printf("test_pdf: %d failures\n", failures);
	return failures != 0;
}
