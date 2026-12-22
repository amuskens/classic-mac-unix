/*
 * preview.c - Preview (preview.h, docs/preview.md): a window that shows a
 * picture with zooming, turning and scrolling, or the text of a document,
 * and the same rendering for Finder's Quick Look. The application around
 * it is preview_app.c.
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include "preview.h"

/* Linux input key codes (linux/input.h), so that this file also builds
 * for the host tests. */
enum {
	KEY_MINUS = 12, KEY_EQUAL = 13, KEY_9 = 10, KEY_0 = 11, KEY_R = 19, KEY_L = 38, KEY_SPACE = 57,
	KEY_KPMINUS = 74, KEY_KPPLUS = 78, KEY_HOME = 102, KEY_UP = 103, KEY_PAGEUP = 104, KEY_LEFT = 105,
	KEY_RIGHT = 106, KEY_END = 107, KEY_DOWN = 108, KEY_PAGEDOWN = 109
};

/* ------------------------------------------------------------ the file */

int preview_kind(const uint8_t *d, size_t n, const char *name, const char *mactype, int *sub)
{
	int pic = pic_sniff(d, n, name, mactype), doc = pic ? 0 : doc_sniff(d, n, name, mactype);
	if (sub) *sub = pic ? pic : doc;
	if (pic || doc) return pic ? PV_PICTURE : PV_TEXT;
	/* A PDF may have a few bytes before its header. */
	for (size_t i = 0; i + 5 <= n && i < 512; i++)
		if (d[i] == '%' && !memcmp(d + i, "%PDF-", 5)) return PV_PDF;
	return PV_NONE;
}

int preview_file_kind(const char *path, const char *mactype)
{
	uint8_t head[600];
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) return PV_NONE;
	ssize_t n = read(fd, head, sizeof head);
	close(fd);
	const char *leaf = strrchr(path, '/');
	return n > 0 ? preview_kind(head, n, leaf ? leaf + 1 : path, mactype, NULL) : PV_NONE;
}

const char *preview_kind_name(const char *path, const char *mactype)
{
	uint8_t head[600];
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK), sub = 0;
	if (fd < 0) return "";
	ssize_t n = read(fd, head, sizeof head);
	close(fd);
	if (n <= 0) return "";
	int kind = preview_kind(head, n, path, mactype, &sub);
	return kind == PV_PDF ? "PDF document" : kind == PV_TEXT ? doc_kind_name(sub) : pic_kind_name(sub);
}

/* Maps a whole file to read. NULL if it cannot be, or is empty. */
const uint8_t *preview_map(const char *path, size_t *size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	struct stat st;
	void *p = MAP_FAILED;
	if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size < 0x7fffffff) {
		*size = st.st_size;
		p = mmap(NULL, st.st_size, PROT_READ, MAP_PRIVATE, fd, 0);
	}
	if (fd >= 0) close(fd);
	return p == MAP_FAILED ? NULL : p;
}

void pv_init(Preview *p, const uint8_t *data, size_t size, const char *name, const char *mactype, long budget)
{
	memset(p, 0, sizeof *p);
	p->data = data;
	p->size = size;
	snprintf(p->name, sizeof p->name, "%s", name);
	p->budget = budget;
	p->pages = 1;
	p->fit = 1;
	p->zoom = PV_ZOOM_ONE;
	p->scale = 1;
	p->kind = data ? preview_kind(data, size, name, mactype, &p->sub) : PV_NONE;
	if (!data) snprintf(p->message, sizeof p->message, "The file could not be opened.");
	else if (!p->kind) snprintf(p->message, sizeof p->message, "Preview cannot show this kind of file.");
	if (p->kind == PV_PDF) {
		const char *err = NULL;
		p->pdf = pdf_open(data, size, budget, &err);
		if (!p->pdf) snprintf(p->message, sizeof p->message, "%s", err ? err : "The PDF document cannot be opened.");
		else p->pages = pdf_pages(p->pdf);
	}
}

static int fit_zoom(const Preview *p);
static int pdf_fit(const Preview *p) { return fit_zoom(p); }

/* A PDF page's size at 100%: a pixel a point. */
static int pdf_size(Preview *p)
{
	if (!p->pdf) return -1;
	if (pdf_page_size(p->pdf, p->page, &p->full_w, &p->full_h)) {
		snprintf(p->message, sizeof p->message, "Page %d cannot be shown.", p->page + 1);
		return -1;
	}
	return 0;
}

int pv_probe(Preview *p)
{
	/* A document's size is its text's, which only reading it tells. */
	if (p->kind == PV_TEXT) return 0;
	if (p->kind == PV_PDF) return pdf_size(p);
	if (p->kind != PV_PICTURE) return -1;
	PicSink s = { .probe = 1 };
	if (pic_decode(p->sub, p->data, p->size, p->page, &s)) {
		snprintf(p->message, sizeof p->message, "%s", s.err ? s.err : "The picture cannot be shown.");
		return -1;
	}
	p->full_w = s.pic.full_w;
	p->full_h = s.pic.full_h;
	p->turn = s.pic.turn;
	p->pages = s.pages;
	return 0;
}

int pv_load(Preview *p)
{
	pv_free(p);
	p->small_k = p->partial = 0;
	if (p->kind == PV_TEXT) {
		if (doc_load(p->sub, p->data, p->size, p->budget / 4, p->budget, &p->doc)) {
			snprintf(p->message, sizeof p->message, "%s", p->doc.err ? p->doc.err : "The document cannot be shown.");
			return -1;
		}
		p->message[0] = 0;
		p->partial = p->doc.partial;
		p->fit = p->turn = 0;
		p->zoom = PV_ZOOM_ONE;
		p->anchor = p->head = 0;
		return 0;
	}
	if (p->kind == PV_PDF) {
		/* Draw the page at the size it is shown, so that it is sharp
		 * at any zoom; smaller if that would not fit the memory. */
		const char *err = NULL;
		int gray = gfx_screen_gray, w, h;
		if (pdf_size(p)) return -1;
		if (p->fit && p->w) p->zoom = pdf_fit(p);
		w = (int)((long long)p->full_w * p->zoom / PV_ZOOM_ONE);
		h = (int)((long long)p->full_h * p->zoom / PV_ZOOM_ONE);
		while ((long long)w * h * (gray ? 1 : 2) > p->budget || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE) {
			w = w * 7 / 8;
			h = h * 7 / 8;
		}
		if (pdf_render(p->pdf, p->page, w < 1 ? 1 : w, h < 1 ? 1 : h, gray, &p->pic, &err, &p->skipped)) {
			snprintf(p->message, sizeof p->message, "%s", err ? err : "The page cannot be shown.");
			return -1;
		}
		p->message[0] = 0;
		p->drawn_zoom = p->zoom;
		p->drawn_turn = p->turn;
		return 0;
	}
	if (p->kind != PV_PICTURE) return -1;
	PicSink s = { .max_bytes = p->budget };
	if (pic_decode(p->sub, p->data, p->size, p->page, &s)) {
		snprintf(p->message, sizeof p->message, "%s", s.err ? s.err : "The picture cannot be shown.");
		return -1;
	}
	p->message[0] = 0;
	p->pic = s.pic;
	p->full_w = s.pic.full_w;
	p->full_h = s.pic.full_h;
	p->partial = s.partial;
	p->pages = s.pages;
	return 0;
}

void pv_free(Preview *p)
{
	pic_free(&p->pic);
	pic_free(&p->small);
	doc_free(&p->doc);
	free(p->line);
	p->line = NULL;
	p->lines = p->line_cap = 0;
}

void pv_close(Preview *p)
{
	pv_free(p);
	pdf_close(p->pdf);
	p->pdf = NULL;
}

int pv_stale(const Preview *p)
{
	return p->kind == PV_PDF && p->pic.px && p->zoom != p->drawn_zoom;
}

static int loaded(const Preview *p)
{
	return p->pic.px || p->doc.text;
}

/* ------------------------------------------------------------ geometry */

static Rect content(const Preview *p)
{
	return rect_make(0, PV_TOOLBAR_H, p->w - PV_BAR, p->h - PV_TOOLBAR_H - PV_BAR);
}

/* The page as it stands after turning. */
static void turned(const Preview *p, int *w, int *h)
{
	*w = p->turn & 1 ? p->full_h : p->full_w;
	*h = p->turn & 1 ? p->full_w : p->full_h;
}

static void shown(const Preview *p, int *dw, int *dh)
{
	int w, h;
	turned(p, &w, &h);
	long long a = (long long)w * p->zoom / PV_ZOOM_ONE, b = (long long)h * p->zoom / PV_ZOOM_ONE;
	*dw = a < 1 ? 1 : (int)a;
	*dh = b < 1 ? 1 : (int)b;
}

static int fit_zoom(const Preview *p)
{
	int w, h;
	Rect a = content(p);
	turned(p, &w, &h);
	if (w < 1 || h < 1) return PV_ZOOM_ONE;
	long long zx = (long long)(a.x1 - a.x0) * PV_ZOOM_ONE / w, zy = (long long)(a.y1 - a.y0) * PV_ZOOM_ONE / h;
	long long z = zx < zy ? zx : zy;
	return z > PV_ZOOM_ONE ? PV_ZOOM_ONE : z < 1 ? 1 : (int)z;
}

static void limits(const Preview *p, int *mx, int *my)
{
	int dw, dh;
	Rect a = content(p);
	shown(p, &dw, &dh);
	*mx = dw > a.x1 - a.x0 ? dw - (a.x1 - a.x0) : 0;
	*my = dh > a.y1 - a.y0 ? dh - (a.y1 - a.y0) : 0;
}

static void clamp_scroll(Preview *p)
{
	int mx, my;
	limits(p, &mx, &my);
	if (p->sx > mx) p->sx = mx;
	if (p->sy > my) p->sy = my;
	if (p->sx < 0) p->sx = 0;
	if (p->sy < 0) p->sy = 0;
}

/* Change the zoom about the middle of what is in view. */
static void set_zoom(Preview *p, int zoom, int fit)
{
	Rect a = content(p);
	int aw = a.x1 - a.x0, ah = a.y1 - a.y0, w, h;
	turned(p, &w, &h);
	if (fit) zoom = fit_zoom(p);
	if (zoom > 8 * PV_ZOOM_ONE) zoom = 8 * PV_ZOOM_ONE;
	while (zoom > 16 && ((long long)w * zoom / PV_ZOOM_ONE > PIC_MAX_SIDE || (long long)h * zoom / PV_ZOOM_ONE > PIC_MAX_SIDE))
		zoom /= 2;
	if (zoom < 8) zoom = 8;
	long long cx = (long long)(p->sx + aw / 2) * PV_ZOOM_ONE / p->zoom, cy = (long long)(p->sy + ah / 2) * PV_ZOOM_ONE / p->zoom;
	p->zoom = zoom;
	p->fit = fit;
	p->sx = (int)(cx * zoom / PV_ZOOM_ONE) - aw / 2;
	p->sy = (int)(cy * zoom / PV_ZOOM_ONE) - ah / 2;
	clamp_scroll(p);
}

static const int steps[] = { 64, 128, 256, 341, 512, 683, 1024, 1536, 2048, 3072, 4096, 8192 };
enum { NSTEPS = sizeof steps / sizeof steps[0] };

static void zoom_step(Preview *p, int dir)
{
	int z = p->zoom;
	if (dir > 0) {
		for (int i = 0; i < NSTEPS; i++)
			if (steps[i] > z) { z = steps[i]; break; }
	} else
		for (int i = NSTEPS - 1; i >= 0; i--)
			if (steps[i] < z) { z = steps[i]; break; }
	set_zoom(p, z, 0);
}

/* ----------------------------------------------------- a document's text */

enum { TEXT_MARGIN = 10, TEXT_TAB = 36 };

static int line_height(const Preview *p)
{
	return (FONT_HEIGHT + 2) * p->scale;
}

static size_t line_start(const Preview *p, int i)
{
	return p->line[i] & 0x7fffffff;
}

/* The line that holds an offset into the text. */
static int line_of(const Preview *p, size_t at)
{
	int lo = 0, hi = p->lines - 1;
	while (lo < hi) {
		int mid = (lo + hi + 1) / 2;
		if (line_start(p, mid) <= at) lo = mid;
		else hi = mid - 1;
	}
	return lo;
}

/* Where a character that starts at x ends, before scaling. */
static int advance(const Preview *p, int x, unsigned c, int bold)
{
	return c == '\t' ? (x / TEXT_TAB + 1) * TEXT_TAB : x + p->width[bold][c];
}

static int add_line(Preview *p, size_t start, int bold)
{
	if (p->lines + 2 > p->line_cap) {
		int cap = p->line_cap ? p->line_cap * 2 : 256;
		uint32_t *line = realloc(p->line, cap * sizeof *line);
		if (!line) return -1;
		p->line = line;
		p->line_cap = cap;
	}
	p->line[p->lines++] = (uint32_t)start | (uint32_t)bold << 31;
	p->line[p->lines] = p->doc.n;
	return 0;
}

/* Break the text into lines of at most `width` pixels, at blanks where
 * there are any. */
static void layout(Preview *p, int width)
{
	const unsigned char *t = (const unsigned char *)p->doc.text;
	size_t n = p->doc.n, start = 0, brk = 0;
	int limit = width / p->scale, rom = gfx_rom_fonts(), bold = 0, brk_bold = 0, x = 0;
	if (limit < 40) limit = 40;
	for (int b = 0; b < 2; b++)
		for (int c = 0; c < 256; c++) {
			char ch = rom ? c : doc_ascii(c);
			int w = c < 32 ? 0 : gfx_text_width_n(&ch, 1, b);
			p->width[b][c] = w > 255 ? 255 : w;
		}
	p->lines = 0;
	if (add_line(p, 0, 0)) return;
	for (size_t i = 0; i < n; i++) {
		unsigned c = t[i];
		if (c == DOC_BOLD_ON || c == DOC_BOLD_OFF) {
			bold = c == DOC_BOLD_ON;
			continue;
		}
		if (c == '\n') {
			if (add_line(p, i + 1, bold)) return;
			start = i + 1;
			x = 0;
			brk = 0;
			continue;
		}
		int nx = advance(p, x, c, bold);
		if (nx > limit && c != ' ' && i > start) {
			if (brk > start) {
				i = brk;
				bold = brk_bold;
			}
			if (add_line(p, i, bold)) return;
			start = i--;
			x = 0;
			brk = 0;
			continue;
		}
		x = nx;
		if (c == ' ' || c == '\t' || c == '-') {
			brk = i + 1;
			brk_bold = bold;
		}
	}
}

/* Lay the text out for the window, keeping the line at the top in view.
 * was: the height of a line in the layout there is now. */
static void text_layout(Preview *p, int was)
{
	Rect a = content(p);
	int row = (p->sy + was / 2) / was;
	size_t top = p->lines ? line_start(p, row < p->lines ? row : p->lines - 1) : 0;
	layout(p, a.x1 - a.x0 - 2 * TEXT_MARGIN);
	p->full_w = a.x1 - a.x0 > 1 ? a.x1 - a.x0 : 1;
	p->full_h = p->lines * line_height(p) + 2 * TEXT_MARGIN;
	p->zoom = PV_ZOOM_ONE;
	p->fit = p->turn = 0;
	p->sx = 0;
	p->sy = top && p->lines ? line_of(p, top) * line_height(p) : 0;
}

/* Where an offset is in line i, before scaling. */
static int text_x(const Preview *p, int i, size_t to)
{
	const unsigned char *t = (const unsigned char *)p->doc.text;
	int bold = p->line[i] >> 31, x = 0;
	for (size_t k = line_start(p, i), end = line_start(p, i + 1); k < end && k < to; k++) {
		if (t[k] == DOC_BOLD_ON || t[k] == DOC_BOLD_OFF) bold = t[k] == DOC_BOLD_ON;
		else if (t[k] == '\n') break;
		else x = advance(p, x, t[k], bold);
	}
	return x;
}

static void draw_line(const Preview *p, Surface *s, int i, int left, int top)
{
	const unsigned char *t = (const unsigned char *)p->doc.text;
	size_t start = line_start(p, i), end = line_start(p, i + 1);
	int bold = p->line[i] >> 31, x = 0, from = 0, len = 0, sc = p->scale, rom = gfx_rom_fonts();
	char buf[96];
	for (size_t k = start; k <= end; k++) {
		unsigned c = k < end ? t[k] : '\n';
		if (c < 32 || len == sizeof buf - 1) {
			if (len) {
				buf[len] = 0;
				gfx_text_scaled(s, left + from * sc, top + (FONT_ASCENT + 1) * sc, buf, C_BLACK, bold, sc);
				len = 0;
			}
			if (c == '\n') break;
			if (c == DOC_BOLD_ON || c == DOC_BOLD_OFF) bold = c == DOC_BOLD_ON;
			if (c < 32) {
				x = advance(p, x, c, bold);
				continue;
			}
		}
		if (!len) from = x;
		buf[len++] = rom ? c : doc_ascii(c);
		x += p->width[bold][c];
	}
	size_t a = p->anchor < p->head ? p->anchor : p->head, b = p->anchor < p->head ? p->head : p->anchor;
	if (a < start) a = start;
	if (b > end) b = end;
	if (p->anchor == p->head || a >= b) return;
	/* A selected line end shows as a little more than the text. */
	int x0 = text_x(p, i, a), x1 = text_x(p, i, b) + (b == end && t[end - 1] == '\n' ? 4 : 0);
	gfx_invert(s, rect_make(left + x0 * sc, top, (x1 - x0) * sc, line_height(p)));
}

/* The text in area a, scrolled by sy. Draws what lies in clip. */
static void draw_text(const Preview *p, Surface *s, Rect a, int sy, Rect clip)
{
	int lh = line_height(p), top = a.y0 - sy + TEXT_MARGIN;
	gfx_set_clip(s, clip);
	gfx_fill(s, clip, C_WHITE);
	int first = clip.y0 > top ? (clip.y0 - top) / lh : 0, last = clip.y1 > top ? (clip.y1 - 1 - top) / lh : -1;
	if (last >= p->lines) last = p->lines - 1;
	for (int i = first; i <= last; i++) draw_line(p, s, i, a.x0 + TEXT_MARGIN, top + i * lh);
}

/* The offset in the text under a point of the window. */
static size_t text_hit(const Preview *p, int x, int y)
{
	const unsigned char *t = (const unsigned char *)p->doc.text;
	Rect a = content(p);
	int row = y - a.y0 + p->sy - TEXT_MARGIN, i = row < 0 ? 0 : row / line_height(p);
	if (!p->lines) return 0;
	if (i >= p->lines) return p->doc.n;
	int want = x - a.x0 - TEXT_MARGIN, bold = p->line[i] >> 31, at = 0;
	size_t k = line_start(p, i), end = line_start(p, i + 1);
	want = want < 0 ? -1 : want / p->scale;
	for (; k < end; k++) {
		if (t[k] == DOC_BOLD_ON || t[k] == DOC_BOLD_OFF) {
			bold = t[k] == DOC_BOLD_ON;
			continue;
		}
		if (t[k] == '\n') break;
		int next = advance(p, at, t[k], bold);
		if (want < (at + next + 1) / 2) break;
		at = next;
	}
	return k;
}

/* Move the end of the selection and draw the lines that changed. */
static void select_to(Preview *p, Surface *s, size_t head, Rect *damage)
{
	Rect a = content(p);
	size_t old = p->head;
	p->head = head;
	if (old == head) return;
	int lh = line_height(p), i0 = line_of(p, old < head ? old : head), i1 = line_of(p, old < head ? head : old);
	Rect r = rect_isect(a, rect_make(a.x0, a.y0 - p->sy + TEXT_MARGIN + i0 * lh, a.x1 - a.x0, (i1 - i0 + 1) * lh));
	if (rect_empty(r)) return;
	draw_text(p, s, a, p->sy, r);
	*damage = rect_empty(*damage) ? r : rect_make(0, PV_TOOLBAR_H, p->w, p->h - PV_TOOLBAR_H);
}

unsigned pv_edit(const Preview *p)
{
	return p->doc.text ? DESK_EDIT_ALL | (p->anchor != p->head ? DESK_EDIT_COPY : 0) : 0;
}

void pv_select_all(Preview *p)
{
	if (!p->doc.text) return;
	p->anchor = 0;
	p->head = p->doc.n;
}

char *pv_copy(const Preview *p, size_t *n)
{
	size_t a = p->anchor < p->head ? p->anchor : p->head, b = p->anchor < p->head ? p->head : p->anchor, used = 0;
	if (!p->doc.text || a == b) return NULL;
	char *out = malloc(b - a);
	if (!out) return NULL;
	for (size_t i = a; i < b; i++) {
		char c = p->doc.text[i];
		if (c == DOC_BOLD_ON || c == DOC_BOLD_OFF) continue;
		out[used++] = c == '\n' ? '\r' : c;
	}
	*n = used;
	return out;
}

void pv_resize(Preview *p, int w, int h)
{
	p->w = w;
	p->h = h;
	if (p->doc.text) text_layout(p, line_height(p));
	else if (p->fit) p->zoom = fit_zoom(p);
	clamp_scroll(p);
}

void pv_best_size(const Preview *p, int max_w, int max_h, int *w, int *h)
{
	int fw, fh;
	turned(p, &fw, &fh);
	if (p->kind == PV_TEXT) {
		/* A column that reads well, as tall as the screen allows. */
		*w = max_w < 500 ? max_w : 500;
		*h = max_h < 150 ? 150 : max_h;
		return;
	}
	if (fw < 1 || fh < 1) {
		fw = 320;
		fh = 120;
	}
	int aw = max_w - PV_BAR, ah = max_h - PV_TOOLBAR_H - PV_BAR, dw, dh;
	pic_fit(fw, fh, aw, ah, &dw, &dh);
	*w = dw + PV_BAR;
	*h = dh + PV_TOOLBAR_H + PV_BAR;
	if (*w < 340) *w = 340;
	if (*h < 150) *h = 150;
	if (*w > max_w) *w = max_w;
	if (*h > max_h) *h = max_h;
}

/* ------------------------------------------------------------- toolbar */

enum { B_OUT = 1, B_IN, B_FIT, B_ONE, B_TURN, B_PREV, B_NEXT, B_COUNT };
static const char *const labels[B_COUNT] = { "", "-", "+", "Fit", "100%", "Turn", "<", ">" };

static Rect button(const Preview *p, int id)
{
	static const uint8_t x[B_COUNT] = { 0, 6, 30, 58, 96, 142, 196, 220 };
	static const uint8_t w[B_COUNT] = { 0, 22, 22, 34, 42, 42, 22, 22 };
	if (id >= B_PREV && p->pages < 2) return rect_make(0, 0, 0, 0);
	return rect_make(x[id], 4, w[id], 18);
}

static int enabled(const Preview *p, int id)
{
	if (!loaded(p)) return 0;
	if (p->doc.text) return id == B_OUT ? p->scale > 1 : id == B_IN ? p->scale < 3 : id == B_ONE ? p->scale != 1 : 0;
	if (id == B_PREV) return p->page > 0;
	if (id == B_NEXT) return p->page + 1 < p->pages;
	if (id == B_FIT) return !p->fit;
	if (id == B_ONE) return p->zoom != PV_ZOOM_ONE;
	return 1;
}

static void draw_toolbar(const Preview *p, Surface *s)
{
	Rect bar = rect_make(0, 0, p->w, PV_TOOLBAR_H);
	gfx_set_clip(s, bar);
	gfx_fill(s, bar, gfx_screen_bits == 1 ? C_WHITE : C_GRAY1);
	gfx_hline(s, 0, p->w, PV_TOOLBAR_H - 1, C_BLACK);
	int x = 0;
	for (int id = 1; id < B_COUNT; id++) {
		Rect r = button(p, id);
		if (rect_empty(r)) continue;
		gfx_button(s, r, labels[id], (p->pressed == id ? BUTTON_DOWN : 0) | (enabled(p, id) ? 0 : BUTTON_DISABLED));
		x = r.x1;
	}
	char text[96];
	x += 10;
	if (p->pages > 1) {
		snprintf(text, sizeof text, "Page %d of %d", p->page + 1, p->pages);
		if (x + gfx_text_width(text, 0) < p->w - 4) x = gfx_text(s, x, 17, text, C_BLACK, 0) + 12;
	}
	if (p->doc.text) {
		snprintf(text, sizeof text, "Text only%s  %d%%", p->partial ? ", cut short" : "", p->scale * 100);
		int tw = gfx_text_width(text, 0);
		if (x + tw < p->w - 6) gfx_text(s, p->w - 6 - tw, 17, text, gfx_screen_bits == 1 ? C_BLACK : C_GRAY5, 0);
	} else if (p->pic.px) {
		if (p->kind == PV_PDF)
			snprintf(text, sizeof text, "%s%d%%", p->skipped ? "Not all is shown  " : "", (p->zoom * 100 + PV_ZOOM_ONE / 2) / PV_ZOOM_ONE);
		else
			snprintf(text, sizeof text, "%d x %d  %d%%%s", p->full_w, p->full_h, (p->zoom * 100 + PV_ZOOM_ONE / 2) / PV_ZOOM_ONE,
				 p->partial ? "  damaged" : "");
		int tw = gfx_text_width(text, 0);
		if (x + tw < p->w - 6) gfx_text(s, p->w - 6 - tw, 17, text, gfx_screen_bits == 1 ? C_BLACK : C_GRAY5, 0);
	}
}

/* ------------------------------------------------------------- content */

/* The stored picture, or a reduced copy when it is shown at less than
 * half its stored size: sampling every third pixel would look ragged. */
static const Pic *source(Preview *p, int dw)
{
	int k = (p->turn & 1 ? p->pic.h : p->pic.w) / dw;
	if (k < 2) return &p->pic;
	if (p->small.px && p->small_k == k) return &p->small;
	pic_free(&p->small);
	p->small_k = 0;
	if (pic_reduce(&p->pic, k, &p->small)) return &p->pic;
	p->small_k = k;
	return &p->small;
}

static void draw_content(Preview *p, Surface *s, Rect clip)
{
	Rect a = content(p);
	clip = rect_isect(a, clip);
	if (rect_empty(clip)) return;
	if (p->doc.text) {
		draw_text(p, s, a, p->sy, clip);
		return;
	}
	gfx_set_clip(s, clip);
	if (!p->pic.px) {
		gfx_fill(s, clip, C_WHITE);
		/* The message, a line at a time, in the middle. */
		int lines = 1;
		for (const char *c = p->message; *c; c++) lines += *c == '\n';
		int y = (a.y0 + a.y1) / 2 - lines * FONT_HEIGHT / 2 + FONT_ASCENT;
		for (const char *c = p->message; *c; y += FONT_HEIGHT) {
			int n = strcspn(c, "\n");
			gfx_text_n(s, (a.x0 + a.x1 - gfx_text_width_n(c, n, 0)) / 2, y, c, n, C_BLACK, 0);
			c += n + (c[n] == '\n');
		}
		return;
	}
	int dw, dh, aw = a.x1 - a.x0, ah = a.y1 - a.y0;
	shown(p, &dw, &dh);
	if (dw < aw || dh < ah) gfx_fill(s, clip, gfx_screen_bits == 1 ? C_WHITE : C_GRAY2);
	int ox = dw < aw ? a.x0 + (aw - dw) / 2 : a.x0 - p->sx, oy = dh < ah ? a.y0 + (ah - dh) / 2 : a.y0 - p->sy;
	pic_draw(s, source(p, dw), ox, oy, dw, dh, p->turn, clip);
	if (gfx_screen_bits == 1 && (dw < aw || dh < ah)) gfx_frame(s, rect_make(ox - 1, oy - 1, dw + 2, dh + 2), C_BLACK);
}

/* ---------------------------------------------------------- scroll bars */

typedef struct {
	Rect r;
	int vertical, pos, max, page;
} Bar;

static Bar bar_of(const Preview *p, int vertical)
{
	Bar b = { .vertical = vertical };
	Rect a = content(p);
	int mx, my;
	limits(p, &mx, &my);
	if (vertical) {
		b.r = rect_make(p->w - PV_BAR, PV_TOOLBAR_H, PV_BAR, p->h - PV_TOOLBAR_H - PV_BAR);
		b.pos = p->sy;
		b.max = my;
		b.page = a.y1 - a.y0;
	} else {
		b.r = rect_make(0, p->h - PV_BAR, p->w - PV_BAR, PV_BAR);
		b.pos = p->sx;
		b.max = mx;
		b.page = a.x1 - a.x0;
	}
	return b;
}

static int bar_len(const Bar *b) { return b->vertical ? b->r.y1 - b->r.y0 : b->r.x1 - b->r.x0; }
static int bar_travel(const Bar *b) { return bar_len(b) - 3 * PV_BAR; }
/* Where the scroll box starts, along the bar. */
static int bar_thumb(const Bar *b)
{
	int t = bar_travel(b);
	return PV_BAR + (b->max > 0 && t > 0 ? (int)((long long)b->pos * t / b->max) : 0);
}

static void draw_bar(Surface *s, const Bar *b)
{
	Rect r = b->r;
	int len = bar_len(b), on = b->max > 0 && bar_travel(b) > 0;
	uint8_t ink = on ? C_BLACK : gfx_screen_bits == 1 ? C_BLACK : C_GRAY4;
	gfx_set_clip(s, r);
	gfx_fill(s, r, C_WHITE);
	if (on) {
		static const uint8_t gray[8] = { 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55 };
		Rect track = b->vertical ? rect_make(r.x0, r.y0 + PV_BAR, PV_BAR, len - 2 * PV_BAR) :
					   rect_make(r.x0 + PV_BAR, r.y0, len - 2 * PV_BAR, PV_BAR);
		if (gfx_screen_bits == 1) gfx_pattern(s, track, gray, C_BLACK, C_WHITE);
		else gfx_fill(s, track, C_GRAY2);
		int t = bar_thumb(b);
		Rect thumb = b->vertical ? rect_make(r.x0, r.y0 + t, PV_BAR, PV_BAR) : rect_make(r.x0 + t, r.y0, PV_BAR, PV_BAR);
		gfx_fill(s, thumb, C_WHITE);
		gfx_frame(s, rect_make(thumb.x0, thumb.y0, PV_BAR + !b->vertical, PV_BAR + b->vertical), C_BLACK);
	}
	if (b->vertical) {
		gfx_vline(s, r.x0, r.y0, r.y1, C_BLACK);
		gfx_hline(s, r.x0, r.x1, r.y0 + PV_BAR - 1, C_BLACK);
		gfx_hline(s, r.x0, r.x1, r.y1 - PV_BAR, C_BLACK);
		gfx_hline(s, r.x0, r.x1, r.y1 - 1, C_BLACK);
		for (int i = 0; i < 5; i++) {
			gfx_hline(s, r.x0 + 7 - i, r.x0 + 8 + i, r.y0 + 4 + i, ink);
			gfx_hline(s, r.x0 + 7 - i, r.x0 + 8 + i, r.y1 - 5 - i, ink);
		}
	} else {
		gfx_hline(s, r.x0, r.x1, r.y0, C_BLACK);
		gfx_vline(s, r.x0 + PV_BAR - 1, r.y0, r.y1, C_BLACK);
		gfx_vline(s, r.x1 - PV_BAR, r.y0, r.y1, C_BLACK);
		gfx_vline(s, r.x1 - 1, r.y0, r.y1, C_BLACK);
		for (int i = 0; i < 5; i++) {
			gfx_vline(s, r.x0 + 4 + i, r.y0 + 7 - i, r.y0 + 8 + i, ink);
			gfx_vline(s, r.x1 - 5 - i, r.y0 + 7 - i, r.y0 + 8 + i, ink);
		}
	}
}

static void draw_bars(const Preview *p, Surface *s)
{
	Bar v = bar_of(p, 1), h = bar_of(p, 0);
	draw_bar(s, &v);
	draw_bar(s, &h);
	gfx_set_clip(s, rect_make(0, 0, p->w, p->h));
	gfx_grow_box(s);
}

void pv_draw(Preview *p, Surface *s)
{
	draw_toolbar(p, s);
	draw_content(p, s, content(p));
	draw_bars(p, s);
	gfx_set_clip(s, rect_make(0, 0, p->w, p->h));
}

/* Scroll to nx, ny. The pixels in view move and only the strip that
 * comes into view is drawn. Returns 1 if anything changed. */
static int scroll_to(Preview *p, Surface *s, int nx, int ny, Rect *damage)
{
	int mx, my, dw, dh;
	limits(p, &mx, &my);
	nx = nx < 0 ? 0 : nx > mx ? mx : nx;
	ny = ny < 0 ? 0 : ny > my ? my : ny;
	int dx = nx - p->sx, dy = ny - p->sy;
	if (!dx && !dy) return 0;
	p->sx = nx;
	p->sy = ny;
	Rect a = content(p);
	int aw = a.x1 - a.x0, ah = a.y1 - a.y0;
	shown(p, &dw, &dh);
	*damage = rect_make(0, PV_TOOLBAR_H, p->w, p->h - PV_TOOLBAR_H);
	if (!loaded(p) || abs(dx) >= aw || abs(dy) >= ah || (dx && dw < aw) || (dy && dh < ah)) {
		draw_content(p, s, a);
	} else {
		int n = aw - abs(dx), from = a.x0 + (dx > 0 ? dx : 0), to = a.x0 + (dx < 0 ? -dx : 0);
		if (dy >= 0)
			for (int y = a.y0; y < a.y1 - dy; y++)
				memmove(s->pix + (size_t)y * s->stride + to, s->pix + (size_t)(y + dy) * s->stride + from, n);
		else
			for (int y = a.y1 - 1; y >= a.y0 - dy; y--)
				memmove(s->pix + (size_t)y * s->stride + to, s->pix + (size_t)(y + dy) * s->stride + from, n);
		if (dy > 0) draw_content(p, s, rect_make(a.x0, a.y1 - dy, aw, dy));
		if (dy < 0) draw_content(p, s, rect_make(a.x0, a.y0, aw, -dy));
		if (dx > 0) draw_content(p, s, rect_make(a.x1 - dx, a.y0, dx, ah));
		if (dx < 0) draw_content(p, s, rect_make(a.x0, a.y0, -dx, ah));
	}
	draw_bars(p, s);
	return 1;
}

/* --------------------------------------------------------------- events */

static int act(Preview *p, int id)
{
	if (!enabled(p, id)) return 0;
	if (p->doc.text) {
		int was = line_height(p);
		p->scale = id == B_ONE ? 1 : id == B_IN ? p->scale + 1 : p->scale - 1;
		text_layout(p, was);
		clamp_scroll(p);
		return PV_REDRAW;
	}
	switch (id) {
	case B_OUT: zoom_step(p, -1); break;
	case B_IN: zoom_step(p, 1); break;
	case B_FIT: set_zoom(p, 0, 1); break;
	case B_ONE: set_zoom(p, PV_ZOOM_ONE, 0); break;
	case B_TURN:
		p->turn = (p->turn + 1) & 3;
		p->sx = p->sy = 0;
		if (p->fit) p->zoom = fit_zoom(p);
		clamp_scroll(p);
		break;
	case B_PREV:
	case B_NEXT:
		p->page += id == B_NEXT ? 1 : -1;
		p->sx = p->sy = 0;
		return PV_REDRAW | PV_RELOAD;
	}
	return PV_REDRAW;
}

static int bar_press(Preview *p, Surface *s, const Bar *b, int at, Rect *damage)
{
	int len = bar_len(b), t = bar_thumb(b), to = b->pos;
	if (b->max <= 0 || bar_travel(b) <= 0) return 0;
	if (at < PV_BAR) to -= 24;
	else if (at >= len - PV_BAR) to += 24;
	else if (at < t) to -= b->page - 24;
	else if (at >= t + PV_BAR) to += b->page - 24;
	else {
		p->grab = b->vertical ? 2 : 3;
		p->grab_x = at - t;
		return 0;
	}
	return scroll_to(p, s, b->vertical ? p->sx : to, b->vertical ? to : p->sy, damage) ? PV_REDRAW : 0;
}

int pv_event(Preview *p, Surface *s, const struct desk_event *e, Rect *damage)
{
	Rect a = content(p);
	*damage = rect_make(0, 0, 0, 0);
	switch (e->kind) {
	case DESK_EV_MOUSE_DOWN: {
		if (e->code) return 0;
		if (e->y < PV_TOOLBAR_H) {
			for (int id = 1; id < B_COUNT; id++)
				if (rect_contains(button(p, id), e->x, e->y) && enabled(p, id)) {
					p->pressed = id;
					draw_toolbar(p, s);
					*damage = rect_make(0, 0, p->w, PV_TOOLBAR_H);
					return PV_REDRAW;
				}
			return 0;
		}
		Bar v = bar_of(p, 1), h = bar_of(p, 0);
		if (rect_contains(v.r, e->x, e->y)) return bar_press(p, s, &v, e->y - v.r.y0, damage);
		if (rect_contains(h.r, e->x, e->y)) return bar_press(p, s, &h, e->x - h.r.x0, damage);
		if (rect_contains(a, e->x, e->y) && p->doc.text) {
			/* Select text. Shift extends what is selected. */
			size_t at = text_hit(p, e->x, e->y), old = p->anchor != p->head;
			p->grab = 4;
			if (!(e->mods & DESK_MOD_SHIFT)) p->anchor = p->head = at;
			else p->head = at;
			if (old || p->anchor != p->head) {
				draw_content(p, s, a);
				*damage = a;
			}
			return rect_empty(*damage) ? 0 : PV_REDRAW;
		}
		if (rect_contains(a, e->x, e->y)) {
			p->grab = 1;
			p->grab_x = e->x + p->sx;
			p->grab_y = e->y + p->sy;
		}
		return 0;
	}
	case DESK_EV_MOUSE_MOVE:
		if (p->grab == 1) return scroll_to(p, s, p->grab_x - e->x, p->grab_y - e->y, damage) ? PV_REDRAW : 0;
		if (p->grab == 4) {
			/* Past the top or the bottom, the text follows. */
			int y = e->y < a.y0 ? a.y0 : e->y >= a.y1 ? a.y1 - 1 : e->y;
			if (y != e->y) scroll_to(p, s, 0, p->sy + (e->y < a.y0 ? -1 : 1) * line_height(p), damage);
			select_to(p, s, text_hit(p, e->x, y), damage);
			return rect_empty(*damage) ? 0 : PV_REDRAW;
		}
		if (p->grab) {
			Bar b = bar_of(p, p->grab == 2);
			int t = bar_travel(&b), at = (b.vertical ? e->y - b.r.y0 : e->x - b.r.x0) - p->grab_x - PV_BAR;
			int to = t > 0 ? (int)((long long)(at < 0 ? 0 : at > t ? t : at) * b.max / t) : 0;
			return scroll_to(p, s, b.vertical ? p->sx : to, b.vertical ? to : p->sy, damage) ? PV_REDRAW : 0;
		}
		return 0;
	case DESK_EV_MOUSE_UP: {
		int id = p->pressed, flags = 0;
		p->grab = p->pressed = 0;
		if (!id) return 0;
		if (e->value != DESK_CANCEL && rect_contains(button(p, id), e->x, e->y)) flags = act(p, id);
		return flags | PV_REDRAW;
	}
	case DESK_EV_DEACTIVATE:
		p->grab = 0;
		if (p->pressed) {
			p->pressed = 0;
			return PV_REDRAW;
		}
		return 0;
	case DESK_EV_SCROLL:
		if (e->mods & DESK_MOD_SHIFT) return scroll_to(p, s, p->sx + e->value * 24, p->sy, damage) ? PV_REDRAW : 0;
		return scroll_to(p, s, p->sx, p->sy + e->value * 24, damage) ? PV_REDRAW : 0;
	case DESK_EV_KEY: {
		if (!e->value) return 0;
		int page = a.y1 - a.y0 - 24, mx, my;
		limits(p, &mx, &my);
		if (e->mods & DESK_MOD_META) {
			switch (e->code) {
			case KEY_EQUAL: case KEY_KPPLUS: return act(p, B_IN);
			case KEY_MINUS: case KEY_KPMINUS: return act(p, B_OUT);
			case KEY_0: return act(p, B_ONE);
			case KEY_9: return act(p, B_FIT);
			case KEY_R: return act(p, B_TURN);
			case KEY_L:
				/* three quarters right is one quarter left */
				if (p->pic.px) p->turn = (p->turn + 2) & 3;
				return act(p, B_TURN);
			}
			return 0;
		}
		switch (e->code) {
		case KEY_UP: return scroll_to(p, s, p->sx, p->sy - 24, damage) ? PV_REDRAW : 0;
		case KEY_DOWN: return scroll_to(p, s, p->sx, p->sy + 24, damage) ? PV_REDRAW : 0;
		case KEY_LEFT:
			if (!mx) return act(p, B_PREV);
			return scroll_to(p, s, p->sx - 24, p->sy, damage) ? PV_REDRAW : 0;
		case KEY_RIGHT:
			if (!mx) return act(p, B_NEXT);
			return scroll_to(p, s, p->sx + 24, p->sy, damage) ? PV_REDRAW : 0;
		case KEY_PAGEUP:
			if (!p->sy) return act(p, B_PREV);
			return scroll_to(p, s, p->sx, p->sy - page, damage) ? PV_REDRAW : 0;
		case KEY_PAGEDOWN: case KEY_SPACE:
			if (p->sy >= my) return act(p, B_NEXT);
			return scroll_to(p, s, p->sx, p->sy + page, damage) ? PV_REDRAW : 0;
		case KEY_HOME: return scroll_to(p, s, p->sx, 0, damage) ? PV_REDRAW : 0;
		case KEY_END: return scroll_to(p, s, p->sx, my, damage) ? PV_REDRAW : 0;
		}
		if (e->ch == '+' || e->ch == '=') return act(p, B_IN);
		if (e->ch == '-') return act(p, B_OUT);
		return 0;
	}
	}
	return 0;
}

/* ----------------------------------------------------------- Quick Look */

int preview_render(const char *path, const char *mactype, Surface *s, Rect area)
{
	size_t size;
	const uint8_t *d = preview_map(path, &size);
	if (!d) return 0;
	const char *leaf = strrchr(path, '/');
	int sub, done = 0, aw = area.x1 - area.x0, ah = area.y1 - area.y0;
	int kind = preview_kind(d, size, leaf ? leaf + 1 : path, mactype, &sub);
	if (kind == PV_TEXT) {
		/* The start of the text on a sheet of paper. */
		Preview v;
		memset(&v, 0, sizeof v);
		v.scale = 1;
		if (!doc_load(sub, d, size, 6000, 512L << 10, &v.doc)) {
			Rect old = s->clip, page = rect_make(area.x0 + (aw > 420 ? (aw - 420) / 2 : 0), area.y0, aw > 420 ? 420 : aw, ah);
			layout(&v, page.x1 - page.x0 - 2 * TEXT_MARGIN);
			if (v.lines) {
				draw_text(&v, s, page, 0, rect_isect(page, old));
				gfx_frame(s, page, gfx_screen_bits == 1 ? C_BLACK : C_GRAY4);
				done = 1;
			}
			gfx_set_clip(s, old);
		}
		pv_free(&v);
	} else if (kind == PV_PDF) {
		const char *err;
		Pdf *pdf = pdf_open(d, size, 2L << 20, &err);
		int w, h, dw, dh;
		Pic page;
		if (pdf && !pdf_page_size(pdf, 0, &w, &h)) {
			pic_fit(w, h, aw, ah, &dw, &dh);
			if (!pdf_render(pdf, 0, dw, dh, gfx_screen_gray, &page, &err, NULL)) {
				Rect at = rect_make(area.x0 + (aw - dw) / 2, area.y0 + (ah - dh) / 2, dw, dh);
				pic_draw(s, &page, at.x0, at.y0, dw, dh, 0, area);
				gfx_frame(s, at, gfx_screen_bits == 1 ? C_BLACK : C_GRAY4);
				pic_free(&page);
				done = 1;
			}
		}
		pdf_close(pdf);
	} else if (kind == PV_PICTURE) {
		PicSink sink = { .max_bytes = (long)aw * ah * 8, .want_w = aw, .want_h = ah };
		if (!pic_decode(sub, d, size, 0, &sink)) {
			Pic *p = &sink.pic;
			int odd = p->turn & 1, dw, dh;
			pic_fit(odd ? p->full_h : p->full_w, odd ? p->full_w : p->full_h, aw, ah, &dw, &dh);
			pic_draw(s, p, area.x0 + (aw - dw) / 2, area.y0 + (ah - dh) / 2, dw, dh, p->turn, area);
			pic_free(p);
			done = 1;
		}
	}
	munmap((void *)d, size);
	return done;
}
