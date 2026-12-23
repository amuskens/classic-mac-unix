/*
 * web_layout.c - setting a page in lines and drawing it (web.h).
 *
 * The items of a page become fragments: a piece of one item on one line.
 * Words break at blanks; a word made of several items (a link and the
 * comma after it) moves to the next line whole. Integer arithmetic only.
 */
#include <stdlib.h>
#include <string.h>
#include "doc.h"
#include "web.h"

enum {
	LINE_H = FONT_HEIGHT + 2, ASC = FONT_ASCENT + 1,
	FIELD_H = 18, FIELD_ASC = 13, TOGGLE = 16, GAP_W = 14, MIN_LINE = 80
};

static void widths(WebLayout *l)
{
	l->rom = gfx_rom_fonts();
	memset(l->cw, 0, sizeof l->cw);
	for (int b = 0; b < 2; b++)
		for (int c = 32; c < 256; c++) {
			char ch = (char)(l->rom ? c : doc_ascii(c));
			l->cw[b][c] = (uint8_t)gfx_text_width_n(&ch, 1, b);
		}
}

static inline int scale_of(int style) { return style & WS_BIG ? 2 : 1; }

/* The width of a cell of <pre> text. The desktop has no fixed-width
 * font: each character is centred in a cell a digit wide, where the few
 * wider letters (m, W) touch their neighbours. */
static int cell_of(const WebLayout *l, int style)
{
	const uint8_t *cw = l->cw[!!(style & WS_BOLD)];
	int w = (cw['0'] > cw['n'] ? cw['0'] : cw['n']) + 1;
	return (w > 4 ? w : 6) * scale_of(style);
}

static int text_w(const WebLayout *l, const char *t, int n, int style)
{
	if (style & WS_PRE) return n * cell_of(l, style);
	const uint8_t *cw = l->cw[!!(style & WS_BOLD)];
	int w = 0;
	for (int i = 0; i < n; i++) w += cw[(unsigned char)t[i]];
	return w * scale_of(style);
}

static int str_w(const WebLayout *l, const char *t, int bold)
{
	return text_w(l, t, (int)strlen(t), bold ? WS_BOLD : 0);
}

/* What stands for a picture that is not (or not yet) there. */
static const char *image_label(const WebDoc *d, const WebItem *it)
{
	const WebImage *im = &d->images[it->ref];
	const char *alt = web_str(d, im->alt);
	return alt[0] ? alt : it->link >= 0 ? "Picture" : "";
}

static void image_box(const WebLayout *l, const WebDoc *d, const WebItem *it, int max_w, int *w, int *h)
{
	const WebImage *im = &d->images[it->ref];
	long iw = im->attr_w, ih = im->attr_h;
	if (im->state == WIMG_OK && im->pic.full_w > 0 && im->pic.full_h > 0) {
		long fw = im->pic.full_w, fh = im->pic.full_h;
		if (iw && !ih) ih = fh * iw / fw;
		else if (ih && !iw) iw = fw * ih / fh;
		else if (!iw) {
			iw = fw;
			ih = fh;
		}
	} else if (im->state != WIMG_WAIT || !iw || !ih) {
		const char *label = image_label(d, it);
		*w = *h = 0;
		if (label[0]) {
			*w = str_w(l, label, 0) + 8;
			*h = LINE_H + 2;
		} else if (im->state == WIMG_WAIT) *w = *h = 12;
		if (*w > max_w) *w = max_w;
		return;
	}
	if (iw > max_w) {
		ih = ih * max_w / iw;
		iw = max_w;
	}
	if (ih > 4000) ih = 4000;
	*w = iw < 1 ? 1 : (int)iw;
	*h = ih < 1 ? 1 : (int)ih;
}

static const char *control_text(const WebDoc *d, const WebControl *c)
{
	if (c->type == WC_SUBMIT) return web_str(d, c->label);
	if (c->type == WC_SELECT && c->opt_count > 0) {
		int sel = c->opt_sel < 0 || c->opt_sel >= c->opt_count ? 0 : c->opt_sel;
		if (c->opt_first + sel < d->n_options) return web_str(d, d->options[c->opt_first + sel].label);
	}
	return c->edit ? c->edit : "";
}

static void control_box(const WebLayout *l, const WebDoc *d, const WebControl *c, int max_w, int *w, int *h)
{
	*h = FIELD_H;
	switch (c->type) {
	case WC_TEXT: case WC_PASSWORD: *w = c->width; break;
	case WC_SUBMIT: *w = str_w(l, control_text(d, c), 0) + 24; break;
	case WC_CHECK: case WC_RADIO: *w = *h = TOGGLE; break;
	case WC_SELECT: {
		int widest = 30;
		for (int i = 0; i < c->opt_count && c->opt_first + i < d->n_options; i++) {
			int ow = str_w(l, web_str(d, d->options[c->opt_first + i].label), 0);
			if (ow > widest) widest = ow;
		}
		*w = widest + 28;
		break;
	}
	default: *w = *h = 0;
	}
	if (*w > max_w) *w = max_w;
}

/* ------------------------------------------------------------- lines */

typedef struct {
	WebLayout *l;
	const WebDoc *d;
	int right;		/* where lines end */
	int x, y, left;
	int first;		/* the first fragment of the line in hand */
	int content;		/* its fragments other than list marks */
	int pending;		/* blank pixels owed before the next line */
	int align;		/* 0 left, 1 centred, 2 to the right */
	int word, word_x;	/* the fragment where the unbroken word at the end of the line began, or -1 */
	int gap_x;		/* where the last gap between table cells ended */
} Lay;

static int add_frag(Lay *L, int item, int x, int w, int h, int asc, uint32_t text, uint32_t len)
{
	WebLayout *l = L->l;
	if (l->n_frags >= l->cap_frags) {
		int nc = l->cap_frags ? l->cap_frags * 2 : 256;
		WebFrag *p = realloc(l->frags, (size_t)nc * sizeof *p);
		if (!p) return -1;
		l->frags = p;
		l->cap_frags = nc;
	}
	WebFrag *f = &l->frags[l->n_frags];
	f->y = 0;
	f->x = (int16_t)x;
	f->w = (int16_t)(w > 32000 ? 32000 : w);
	f->h = (int16_t)h;
	f->asc = (int16_t)asc;
	f->item = (uint32_t)item;
	f->text = text;
	f->len = len;
	if (L->d->items[item].kind != WI_MARK) L->content++;
	return l->n_frags++;
}

/* Close the line with the fragments before `upto`; those after it are
 * the start of the next line. */
static void end_line(Lay *L, int upto)
{
	WebLayout *l = L->l;
	if (upto > L->first) {
		int asc = 0, desc = 0, used = L->left;
		for (int i = L->first; i < upto; i++) {
			WebFrag *f = &l->frags[i];
			if (f->asc > asc) asc = f->asc;
			if (f->h - f->asc > desc) desc = f->h - f->asc;
			if (f->x + f->w > used) used = f->x + f->w;
		}
		int shift = !L->align || used >= L->right ? 0 : L->align == 1 ? (L->right - used) / 2 : L->right - used;
		for (int i = L->first; i < upto; i++) {
			l->frags[i].y = L->y + asc - l->frags[i].asc;
			l->frags[i].x += (int16_t)shift;
		}
		if (l->n_lines >= l->cap_lines) {
			int nc = l->cap_lines ? l->cap_lines * 2 : 128;
			WebLine *p = realloc(l->lines, (size_t)nc * sizeof *p);
			if (p) {
				l->lines = p;
				l->cap_lines = nc;
			}
		}
		if (l->n_lines < l->cap_lines) {
			WebLine *ln = &l->lines[l->n_lines++];
			ln->y = L->y;
			ln->h = (int16_t)(asc + desc);
			ln->first = (uint32_t)L->first;
		}
		L->y += asc + desc;
	}
	L->first = upto;
	L->content = l->n_frags - upto;
	if (upto == l->n_frags) L->word = -1;
}

static inline int line_empty(const Lay *L) { return L->l->n_frags == L->first; }

/* Before anything is put on a line: where it starts. */
static void begin(Lay *L, const WebItem *it)
{
	if (!line_empty(L)) return;
	L->left = WEB_MARGIN + it->indent * WEB_INDENT;
	if (L->left > L->right - MIN_LINE) L->left = L->right - MIN_LINE;
	if (L->left < WEB_MARGIN) L->left = WEB_MARGIN;
	L->x = L->left;
	L->align = it->style & WS_CENTER ? 1 : it->style & WS_RIGHT ? 2 : 0;
	if (L->y > WEB_MARGIN) L->y += L->pending;
	L->pending = 0;
}

static void new_line(Lay *L, const WebItem *it)
{
	end_line(L, L->l->n_frags);
	begin(L, it);
}

static void place_text(Lay *L, int idx)
{
	const WebItem *it = &L->d->items[idx];
	const unsigned char *t = (const unsigned char *)L->d->pool + it->text;
	int n = (int)it->len, sc = scale_of(it->style);
	const uint8_t *cw = L->l->cw[!!(it->style & WS_BOLD)];
	int h = LINE_H * sc, asc = ASC * sc, spw = cw[' '] * sc;
	int pos = 0;
	int seg = -1, seg_x = 0;	/* the fragment in hand: where its text starts, and its x */
	int last = -1, last_x = 0;	/* the last word in it that a line may break before */
	begin(L, it);
	if (n && t[0] == ' ') L->word = -1;
	while (pos < n) {
		int sp = pos, ww = 0;
		while (sp < n && t[sp] == ' ') sp++;
		int we = sp;
		while (we < n && t[we] != ' ') ww += cw[t[we++]];
		ww *= sc;
		int glued = sp == 0 && L->word >= 0;
		int sw = L->x == L->left ? 0 : (sp - pos) * spw;
		if (L->x > L->left && L->x + sw + ww > L->right) {
			if (seg >= 0) add_frag(L, idx, seg_x, L->x - seg_x, h, asc, it->text + seg, (uint32_t)(pos - seg));
			seg = last = -1;
			if (glued && L->word_x > L->left && L->word >= L->first) {
				/* the word began in an earlier item: take all of it along */
				int dx = L->left - L->word_x, from = L->word;
				end_line(L, from);
				for (int i = from; i < L->l->n_frags; i++) L->l->frags[i].x += (int16_t)dx;
				L->x += dx;
				L->word = from;
				L->word_x = L->left;
				if (L->x + ww > L->right) new_line(L, it);
			} else new_line(L, it);
			sw = 0;
		}
		/* A word wider than a whole line is cut where the line ends. */
		while (L->x == L->left && ww > L->right - L->x && we - sp > 1) {
			int k = sp, w = 0;
			while (k < we - 1 && w + cw[t[k]] * sc <= L->right - L->x) w += cw[t[k++]] * sc;
			if (k == sp) w = cw[t[k++]] * sc;
			add_frag(L, idx, L->x, w, h, asc, it->text + sp, (uint32_t)(k - sp));
			new_line(L, it);
			ww -= w;
			sp = k;
			glued = 0;
		}
		if (seg < 0) {
			seg = sp;
			seg_x = L->x + sw;
		}
		if (!glued) {
			last = sp;
			last_x = L->x + sw;
		}
		L->x += sw + ww;
		pos = we;
	}
	if (seg < 0) return;
	if (last > seg) {
		/* the last word apart, so that it can follow what is joined to it */
		add_frag(L, idx, seg_x, last_x - seg_x, h, asc, it->text + seg, (uint32_t)(last - seg));
		seg = last;
		seg_x = last_x;
	}
	int f = add_frag(L, idx, seg_x, L->x - seg_x, h, asc, it->text + seg, (uint32_t)(n - seg));
	if (last == seg || L->word < 0) {
		L->word = f;
		L->word_x = seg_x;
	}
}

static void place_pre(Lay *L, int idx)
{
	const WebItem *it = &L->d->items[idx];
	int n = (int)it->len, sc = scale_of(it->style), cell = cell_of(L->l, it->style), pos = 0;
	begin(L, it);
	L->word = -1;
	while (pos < n) {
		int fit = (L->right - L->x) / cell;
		if (fit <= 0) {
			if (L->x > L->left) {
				new_line(L, it);
				continue;
			}
			fit = 1;
		}
		int k = n - pos < fit ? n - pos : fit;
		add_frag(L, idx, L->x, k * cell, LINE_H * sc, ASC * sc, it->text + (uint32_t)pos, (uint32_t)k);
		L->x += k * cell;
		pos += k;
		if (pos < n) new_line(L, it);
	}
	L->word = -1;
}

static void place_box(Lay *L, int idx)
{
	const WebDoc *d = L->d;
	const WebItem *it = &d->items[idx];
	int w = 0, h = 0, asc;
	begin(L, it);
	L->word = -1;
	if (it->kind == WI_IMAGE) {
		if (it->ref < 0 || it->ref >= d->n_images) return;
		image_box(L->l, d, it, L->right - L->left, &w, &h);
		asc = h;
	} else {
		if (it->ref < 0 || it->ref >= d->n_controls) return;
		control_box(L->l, d, &d->controls[it->ref], L->right - L->left, &w, &h);
		asc = h == TOGGLE ? FIELD_ASC - 1 : FIELD_ASC;
	}
	if (!w || !h) return;
	int sw = it->space && L->x > L->left ? L->l->cw[0][' '] : 0;
	if (L->x > L->left && L->x + sw + w > L->right) {
		new_line(L, it);
		sw = 0;
	}
	add_frag(L, idx, L->x + sw, w, h, asc, 0, 0);
	L->x += sw + w;
	L->word = -1;
}

void web_layout_free(WebLayout *l)
{
	free(l->frags);
	free(l->lines);
	memset(l, 0, sizeof *l);
}

void web_layout(WebLayout *l, const WebDoc *d, int width)
{
	Lay lay = { .l = l, .d = d, .y = WEB_MARGIN, .word = -1 }, *L = &lay;
	l->n_frags = l->n_lines = 0;
	l->width = width;
	widths(l);
	L->right = width - WEB_MARGIN;
	if (L->right < WEB_MARGIN + MIN_LINE) L->right = WEB_MARGIN + MIN_LINE;
	L->left = L->x = WEB_MARGIN;
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		switch (it->kind) {
		case WI_TEXT:
			if (it->text + it->len > d->pool_n) break;
			if (it->style & WS_PRE) place_pre(L, i);
			else place_text(L, i);
			break;
		case WI_BREAK:
			L->word = -1;
			if (it->style & WS_PRE) {
				if (line_empty(L)) {
					if (L->y > WEB_MARGIN) L->y += L->pending;
					L->pending = 0;
					L->y += LINE_H;
				} else end_line(L, l->n_frags);
			} else {
				if (L->content) end_line(L, l->n_frags);
				if (it->space > L->pending) L->pending = it->space;
			}
			break;
		case WI_MARK: {
			if (it->text + it->len > d->pool_n) break;
			if (!line_empty(L)) end_line(L, l->n_frags);
			begin(L, it);
			int sc = scale_of(it->style), w = text_w(l, d->pool + it->text, (int)it->len, it->style);
			add_frag(L, i, L->left - w - 5, w, LINE_H * sc, ASC * sc, it->text, it->len);
			break;
		}
		case WI_RULE:
			if (!line_empty(L)) end_line(L, l->n_frags);
			begin(L, it);
			add_frag(L, i, L->left, L->right - L->left, 7, 4, 0, 0);
			end_line(L, l->n_frags);
			break;
		case WI_GAP:
			L->word = -1;
			/* empty cells leave one gap, not one each */
			if (!line_empty(L) && L->x > L->left && L->x != L->gap_x) L->gap_x = L->x += GAP_W;
			break;
		case WI_IMAGE: case WI_CONTROL:
			place_box(L, i);
			break;
		}
	}
	end_line(L, l->n_frags);
	l->height = L->y + WEB_MARGIN;
}

/* The first line that reaches below y. */
static int line_at(const WebLayout *l, int y)
{
	int lo = 0, hi = l->n_lines;
	while (lo < hi) {
		int mid = (lo + hi) / 2;
		if (l->lines[mid].y + l->lines[mid].h > y) hi = mid;
		else lo = mid + 1;
	}
	return lo;
}

static int line_end(const WebLayout *l, int line)
{
	return line + 1 < l->n_lines ? (int)l->lines[line + 1].first : l->n_frags;
}

int web_layout_hit(const WebLayout *l, int x, int y)
{
	int line = line_at(l, y);
	if (line >= l->n_lines || y < l->lines[line].y) return -1;
	for (int i = (int)l->lines[line].first; i < line_end(l, line); i++) {
		const WebFrag *f = &l->frags[i];
		if (x >= f->x && x < f->x + f->w && y >= f->y && y < f->y + f->h) return i;
	}
	return -1;
}

int web_layout_item_y(const WebLayout *l, int item)
{
	for (int i = 0; i < l->n_lines; i++)
		for (int k = (int)l->lines[i].first; k < line_end(l, i); k++)
			if ((int)l->frags[k].item >= item) return l->lines[i].y;
	return l->height;
}

int web_layout_item_at(const WebLayout *l, int y)
{
	int line = line_at(l, y);
	return line < l->n_lines ? (int)l->frags[l->lines[line].first].item : -1;
}

/* ------------------------------------------------------------ drawing */

static uint8_t link_ink(void) { return gfx_screen_bits == 1 ? C_BLACK : C_BLUE; }

/* On a screen of one bit, text is black on light and white on dark. */
static uint8_t page_ink(const WebDoc *d)
{
	if (gfx_screen_bits == 1) return web_lum(d->bg) < 128 ? C_BLACK : C_WHITE;
	return d->bg;
}

static uint8_t item_ink(const WebDoc *d, const WebItem *it)
{
	if (gfx_screen_bits == 1) return web_lum(it->style & WS_BG ? it->bg : d->bg) < 128 ? C_WHITE : C_BLACK;
	return it->ink;
}
static uint8_t soft_ink(void) { return gfx_screen_bits == 1 ? C_BLACK : C_GRAY4; }

/* Slanted type: the text is set upright aside and copied row by row,
 * the upper rows further to the right. */
static void draw_slanted(Surface *s, int x, int base, const char *buf, int w, uint8_t ink, int bold, int sc)
{
	enum { TW = 512, TH = 2 * LINE_H };
	static uint8_t tmp[TW * TH];
	int h = LINE_H * sc, asc = ASC * sc;
	Surface t;
	if (w > TW) w = TW;
	if (w <= 0) return;
	for (int r = 0; r < h; r++) memset(tmp + r * TW, 0, (size_t)w);
	surface_init(&t, tmp, w, h, TW);
	gfx_text_scaled(&t, 0, asc, buf, 1, bold, sc);
	for (int r = 0; r < h; r++) {
		int y = base - asc + r, shift = (asc - r + 1) / 4;
		if (y < s->clip.y0 || y >= s->clip.y1) continue;
		const uint8_t *src = tmp + r * TW;
		uint8_t *dst = s->pix + (size_t)y * s->stride;
		for (int i = 0; i < w; i++) {
			int xx = x + i + shift;
			if (src[i] && xx >= s->clip.x0 && xx < s->clip.x1) dst[xx] = ink;
		}
	}
}

static void draw_text(const WebLayout *l, Surface *s, int x, int base, const unsigned char *t, int n, int style, uint8_t ink)
{
	int bold = !!(style & WS_BOLD), sc = scale_of(style);
	const uint8_t *cw = l->cw[bold];
	char buf[64];
	if (style & WS_PRE) {
		int cell = cell_of(l, style);
		buf[1] = 0;
		for (int i = 0; i < n; i++, x += cell) {
			if (t[i] == ' ' || x + cell <= s->clip.x0 || x >= s->clip.x1) continue;
			buf[0] = (char)(l->rom ? t[i] : doc_ascii(t[i]));
			gfx_text_scaled(s, x + (cell - cw[t[i]] * sc) / 2, base, buf, ink, bold, sc);
		}
		return;
	}
	int max = style & WS_ITALIC ? 40 : (int)sizeof buf - 1;
	for (int i = 0; i < n;) {
		int k = 0, w = 0;
		while (i < n && k < max) {
			w += cw[t[i]] * sc;
			buf[k++] = (char)(l->rom ? t[i] : doc_ascii(t[i]));
			i++;
		}
		buf[k] = 0;
		if (x < s->clip.x1 && x + w + 4 > s->clip.x0) {
			if (style & WS_ITALIC) draw_slanted(s, x, base, buf, w + 2, ink, bold, sc);
			else gfx_text_scaled(s, x, base, buf, ink, bold, sc);
		}
		x += w;
	}
}

static int field_w(const WebLayout *l, const char *text, int n, int password)
{
	if (password) return n * l->cw[0][l->rom ? 0xa5 : '*'];
	return text_w(l, text, n, 0);
}

void web_field_draw(const WebLayout *l, Surface *s, Rect r, const char *text, int password,
		    int focus, int caret, int first, int select_all)
{
	Rect old = s->clip, in = rect_make(r.x0 + 2, r.y0 + 1, r.x1 - r.x0 - 4, r.y1 - r.y0 - 2);
	int n = (int)strlen(text), x = r.x0 + 4 - first, base = r.y0 + FIELD_ASC;
	gfx_fill(s, r, C_WHITE);
	gfx_frame(s, r, C_BLACK);
	gfx_set_clip(s, rect_isect(old, in));
	if (password) {
		char dots[WEB_FIELD_MAX];
		int k = n < (int)sizeof dots - 1 ? n : (int)sizeof dots - 1;
		memset(dots, l->rom ? 0xa5 : '*', (size_t)k);
		draw_text(l, s, x, base, (const unsigned char *)dots, k, 0, C_BLACK);
	} else draw_text(l, s, x, base, (const unsigned char *)text, n, 0, C_BLACK);
	if (focus) {
		if (caret > n) caret = n;
		if (select_all && n) gfx_invert(s, rect_make(x, r.y0 + 2, field_w(l, text, n, password), r.y1 - r.y0 - 4));
		else gfx_vline(s, x + field_w(l, text, caret, password) - 1, r.y0 + 3, r.y1 - 3, C_BLACK);
	}
	gfx_set_clip(s, old);
}

int web_field_hit(const WebLayout *l, Rect r, const char *text, int password, int first, int x)
{
	int n = (int)strlen(text), at = x - (r.x0 + 4 - first), w = 0;
	for (int i = 0; i < n; i++) {
		int cw = field_w(l, text + i, 1, password);
		if (at < w + cw / 2) return i;
		w += cw;
	}
	return n;
}

int web_field_scroll(const WebLayout *l, Rect r, const char *text, int password, int caret, int first)
{
	int n = (int)strlen(text), room = r.x1 - r.x0 - 10;
	int cx = field_w(l, text, caret > n ? n : caret, password);
	if (cx - first > room) first = cx - room;
	if (cx - first < 0) first = cx > 30 ? cx - 30 : 0;
	if (field_w(l, text, n, password) <= room) first = 0;
	return first < 0 ? 0 : first;
}

static void draw_control(const WebLayout *l, const WebDoc *d, Surface *s, Rect r, int idx, const WebMarks *m)
{
	const WebControl *c = &d->controls[idx];
	const char *text = control_text(d, c);
	switch (c->type) {
	case WC_TEXT: case WC_PASSWORD:
		web_field_draw(l, s, r, text, c->type == WC_PASSWORD, m->focus == idx, m->caret, m->focus == idx ? m->first : 0,
			       m->focus == idx && m->select_all);
		break;
	case WC_SUBMIT: {
		char label[96];
		int n = 0;
		for (; text[n] && n < (int)sizeof label - 1; n++) label[n] = (char)(l->rom ? text[n] : doc_ascii(text[n]));
		label[n] = 0;
		gfx_button(s, r, label, m->press_control == idx ? BUTTON_DOWN : 0);
		break;
	}
	case WC_CHECK: case WC_RADIO:
		if (gfx_toggle(s, r.x0, r.y0, c->type == WC_RADIO, c->checked, m->press_control == idx, C_BLACK)) break;
		if (c->type == WC_RADIO) {
			gfx_circle(s, r.x0 + 7, r.y0 + 7, 6, C_BLACK);
			if (c->checked) gfx_disc(s, r.x0 + 7, r.y0 + 7, 3, C_BLACK);
		} else {
			Rect b = rect_make(r.x0 + 1, r.y0 + 1, 13, 13);
			gfx_fill(s, b, C_WHITE);
			gfx_frame(s, b, C_BLACK);
			if (c->checked) {
				gfx_line(s, b.x0 + 1, b.y0 + 1, b.x1 - 2, b.y1 - 2, C_BLACK);
				gfx_line(s, b.x0 + 1, b.y1 - 2, b.x1 - 2, b.y0 + 1, C_BLACK);
			}
		}
		break;
	case WC_SELECT: {
		Rect old = s->clip;
		gfx_fill(s, r, C_WHITE);
		gfx_frame(s, r, C_BLACK);
		gfx_hline(s, r.x0 + 2, r.x1, r.y1, C_BLACK);	/* a pop-up menu's shadow */
		gfx_vline(s, r.x1, r.y0 + 2, r.y1 + 1, C_BLACK);
		for (int i = 0; i < 5; i++) gfx_hline(s, r.x1 - 16 + i, r.x1 - 7 - i, r.y0 + 7 + i, C_BLACK);
		gfx_set_clip(s, rect_isect(old, rect_make(r.x0 + 2, r.y0 + 1, r.x1 - r.x0 - 20, r.y1 - r.y0 - 2)));
		draw_text(l, s, r.x0 + 6, r.y0 + FIELD_ASC, (const unsigned char *)text, (int)strlen(text), 0, C_BLACK);
		gfx_set_clip(s, old);
		if (m->press_control == idx) gfx_invert(s, rect_inset(r, 1));
		break;
	}
	}
}

static void draw_frag(const WebLayout *l, const WebDoc *d, Surface *s, const WebFrag *f, int ox, int oy, const WebMarks *m)
{
	if (f->item >= (uint32_t)d->n_items) return;
	const WebItem *it = &d->items[f->item];
	int x = ox + f->x, y = oy + f->y;
	Rect r = rect_make(x, y, f->w, f->h);
	switch (it->kind) {
	case WI_TEXT: case WI_MARK: {
		if (f->text + f->len > d->pool_n) return;
		int sc = scale_of(it->style), base = y + f->asc;
		uint8_t ink = item_ink(d, it);
		if (it->style & WS_BG && (gfx_screen_bits > 1 || (web_lum(it->bg) < 128) != (web_lum(d->bg) < 128)))
			gfx_fill(s, r, gfx_screen_bits == 1 ? (web_lum(it->bg) < 128 ? C_BLACK : C_WHITE) : it->bg);
		draw_text(l, s, x, base, (const unsigned char *)d->pool + f->text, (int)f->len, it->style, ink);
		if (it->kind == WI_TEXT && ((it->link >= 0 && !(it->style & WS_NOUNDER)) || it->style & WS_UNDER))
			gfx_fill(s, rect_make(x, base + sc, f->w, sc), ink);
		if (it->style & WS_STRIKE) gfx_fill(s, rect_make(x, base - 3 * sc, f->w, sc), ink);
		break;
	}
	case WI_RULE:
		gfx_hline(s, x, x + f->w, y + 3, soft_ink());
		break;
	case WI_IMAGE: {
		if (it->ref < 0 || it->ref >= d->n_images) return;
		const WebImage *im = &d->images[it->ref];
		if (im->state == WIMG_OK && im->pic.px) {
			pic_draw(s, &im->pic, x, y, f->w, f->h, 0, rect_isect(s->clip, r));
			if (it->link >= 0 && gfx_screen_bits > 1) gfx_frame(s, r, link_ink());
		} else {
			const char *label = image_label(d, it);
			Rect old = s->clip;
			gfx_frame(s, r, it->link >= 0 ? link_ink() : soft_ink());
			gfx_set_clip(s, rect_isect(old, rect_inset(r, 1)));
			draw_text(l, s, x + 4, y + 1 + ASC, (const unsigned char *)label, (int)strlen(label), 0,
				  it->link >= 0 ? link_ink() : soft_ink());
			gfx_set_clip(s, old);
		}
		break;
	}
	case WI_CONTROL:
		if (it->ref >= 0 && it->ref < d->n_controls) draw_control(l, d, s, r, it->ref, m);
		return;
	}
	if (it->link >= 0 && it->link == m->press_link) gfx_invert(s, r);
}

void web_layout_draw(const WebLayout *l, const WebDoc *d, Surface *s, int ox, int oy, Rect clip, const WebMarks *m)
{
	gfx_set_clip(s, clip);
	clip = s->clip;
	gfx_fill(s, clip, page_ink(d));
	if (rect_empty(clip)) return;
	for (int i = line_at(l, clip.y0 - oy); i < l->n_lines && l->lines[i].y < clip.y1 - oy; i++)
		for (int k = (int)l->lines[i].first; k < line_end(l, i); k++) {
			const WebFrag *f = &l->frags[k];
			if (ox + f->x < clip.x1 && ox + f->x + f->w + 4 > clip.x0) draw_frag(l, d, s, f, ox, oy, m);
		}
}
