/*
 * test_pdf.c - host test of the PDF reader and renderer (pdf.h) and of
 * Preview showing pages: test_pdf PDFS [SHOTS]. Reads desktop/tests/pdfs,
 * which tools/mkpdfs.py wrote.
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
	viewer();
	printf("test_pdf: %d failures\n", failures);
	return failures != 0;
}
