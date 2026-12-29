/*
 * web_layout.c - setting a page in lines and drawing it (web.h).
 *
 * The items of a page become fragments: a piece of one item on one line.
 * Words break at blanks; a word made of several items (a link and the
 * comma after it) moves to the next line whole. Integer arithmetic only.
 */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include "doc.h"
#include "web.h"

enum {
	LINE_H = FONT_HEIGHT + 2, ASC = FONT_ASCENT + 1,
	FIELD_H = 18, FIELD_ASC = 13, TOGGLE = 16, GAP_W = 14, MIN_LINE = 80,
	SLANT_W = 512		/* the widest piece of slanted text drawn at once */
};

/* The advance of each character in each face, once for each layout:
 * measuring and drawing both go by these tables. */
static void widths(WebLayout *l)
{
	l->rom = gfx_rom_fonts();
	memset(l->cw, 0, sizeof l->cw);
	for (int f = 0; f < WEB_FACES; f++) {
		if (web_face_bundled(f)) {
			web_face_widths(f, l->cw[f]);
			continue;
		}
		for (int c = 32; c < 256; c++) {
			char ch = (char)(l->rom ? c : doc_ascii(c));
			l->cw[f][c] = (uint8_t)gfx_text_width_n(&ch, 1, f & 1);
		}
	}
}

/* Big text has lines twice as tall. */
static inline int scale_of(int style) { return style & WS_BIG ? 2 : 1; }

static inline const uint8_t *cw_of(const WebLayout *l, int style) { return l->cw[web_face(style)]; }

static int text_w(const WebLayout *l, const char *t, int n, int style)
{
	const uint8_t *cw = cw_of(l, style);
	int w = 0;
	for (int i = 0; i < n; i++) w += cw[(unsigned char)t[i]];
	return w;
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
	return alt[0] ? alt : it->link >= 0 || im->state == WIMG_OFF ? "Picture" : "";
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
			/* one that waits for a click has a heavier frame */
			*w = str_w(l, label, 0) + (im->state == WIMG_OFF ? 10 : 8);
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
	int origin, base;	/* where lines start, and the indent counted from there (in a cell: its own) */
	int top;		/* no blank space is owed above this */
	int nolines;		/* in a table's cell: its lines are not listed, the row is */
	int tables;		/* tables being set, one in another */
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
		if (L->nolines) {
		} else if (l->n_lines >= l->cap_lines) {
			int nc = l->cap_lines ? l->cap_lines * 2 : 128;
			WebLine *p = realloc(l->lines, (size_t)nc * sizeof *p);
			if (p) {
				l->lines = p;
				l->cap_lines = nc;
			}
		}
		if (!L->nolines && l->n_lines < l->cap_lines) {
			WebLine *ln = &l->lines[l->n_lines++];
			ln->y = L->y;
			ln->h = asc + desc;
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
	int room = L->right - L->origin, min = room / 2 < MIN_LINE ? room / 2 : MIN_LINE;
	L->left = L->origin + (it->indent - L->base) * WEB_INDENT;
	if (L->left > L->right - min) L->left = L->right - min;
	if (L->left < L->origin) L->left = L->origin;
	L->x = L->left;
	L->align = it->style & WS_CENTER ? 1 : it->style & WS_RIGHT ? 2 : 0;
	if (L->y > L->top) L->y += L->pending;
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
	const uint8_t *cw = cw_of(L->l, it->style);
	int h = LINE_H * sc, asc = ASC * sc, spw = cw[' '];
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
			while (k < we - 1 && w + cw[t[k]] <= L->right - L->x) w += cw[t[k++]];
			if (k == sp) w = cw[t[k++]];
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

/* Text kept as written: a line too long for the window is cut where it
 * ends, at whatever character that is. */
static void place_pre(Lay *L, int idx)
{
	const WebItem *it = &L->d->items[idx];
	const unsigned char *t = (const unsigned char *)L->d->pool + it->text;
	const uint8_t *cw = cw_of(L->l, it->style);
	int n = (int)it->len, sc = scale_of(it->style), pos = 0;
	begin(L, it);
	L->word = -1;
	while (pos < n) {
		int k = pos, w = 0;
		while (k < n && L->x + w + cw[t[k]] <= L->right) w += cw[t[k++]];
		if (k == pos) {
			if (L->x > L->left) {
				new_line(L, it);
				continue;
			}
			w = cw[t[k++]];
		}
		add_frag(L, idx, L->x, w, LINE_H * sc, ASC * sc, it->text + (uint32_t)pos, (uint32_t)(k - pos));
		L->x += w;
		pos = k;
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

static int place_table(Lay *L, int ti, int limit);

/* Items [i, end) in lines. */
static void place(Lay *L, int i, int end)
{
	WebLayout *l = L->l;
	const WebDoc *d = L->d;
	for (; i < end; i++) {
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
					if (L->y > L->top) L->y += L->pending;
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
		case WI_TABLE: {
			/* In columns if it fits; else its cells follow each other. */
			int next = place_table(L, i, end);
			if (next > i) i = next - 1;
			break;
		}
		}
	}
}

/* ------------------------------------------------------------- tables */

enum { MAX_COLS = 64, CELL_GAP = 6, MAX_NEST = 6 };

typedef struct {
	int item;		/* its WI_CELL, or the WI_ROW for what a row holds outside its cells */
	int first, end;		/* what it holds */
	int row, col, span;
	int mn, mx;		/* the narrowest it can be, and its width on unbroken lines */
} Cell;

typedef struct {
	Cell *c;
	int n, cap;
	int *row_item;		/* each row's WI_ROW, or -1 */
	int rows, rows_cap, cols;
	int end;		/* the WI_TABLE_END, or where the table stops for want of one */
	int first_row;		/* items before it (a caption) are set above the rows */
} Grid;

static void free_grid(Grid *g)
{
	free(g->c);
	free(g->row_item);
	g->c = NULL;
	g->row_item = NULL;
}

/* Room for one more row, and one more cell. */
static int more_rows(Grid *g)
{
	if (g->rows < g->rows_cap) return 1;
	int nc = g->rows_cap ? g->rows_cap * 2 : 32;
	int *p = realloc(g->row_item, (size_t)nc * sizeof *p);
	if (!p) return 0;
	g->row_item = p;
	g->rows_cap = nc;
	return 1;
}

static int more_cells(Grid *g)
{
	if (g->n < g->cap) return 1;
	int nc = g->cap ? g->cap * 2 : 32;
	Cell *p = realloc(g->c, (size_t)nc * sizeof *p);
	if (!p) return 0;
	g->c = p;
	g->cap = nc;
	return 1;
}

static int table_end(const WebDoc *d, int ti, int limit)
{
	int depth = 0;
	for (int j = ti + 1; j < limit; j++) {
		if (d->items[j].kind == WI_TABLE) depth++;
		else if (d->items[j].kind == WI_TABLE_END && !depth--) return j;
	}
	return limit;
}

static void close_cell(const WebDoc *d, Grid *g, int at)
{
	if (!g->n || g->c[g->n - 1].end >= 0) return;
	Cell *c = &g->c[g->n - 1];
	while (at > c->first && (d->items[at - 1].kind == WI_GAP || d->items[at - 1].kind == WI_BREAK)) at--;
	c->end = at;
}

/* The rows and cells of the table at ti. 0 if it has none to set, or
 * there is not the memory to list them all: then it is set as lines, and
 * nothing of it is lost. */
static int grid(const WebDoc *d, int ti, int limit, Grid *g)
{
	memset(g, 0, sizeof *g);
	g->end = table_end(d, ti, limit);
	g->first_row = g->end;
	/* open: the row's WI_ROW while it has no cell yet; has: something to
	 * show came since. Text right in a row (<tr>text</tr>) is in no cell
	 * of the page's: it gets one of its own, standing on the WI_ROW. */
	int col = 0, open = -1, has = 0;
	for (int j = ti + 1; j <= g->end; j++) {
		int k = j < g->end ? d->items[j].kind : WI_ROW;
		if (k == WI_TABLE) {
			has = 1;
			j = table_end(d, j, g->end);
			continue;
		}
		if (k != WI_ROW && k != WI_CELL) {
			if (k != WI_GAP && k != WI_BREAK) has = 1;
			continue;
		}
		if (open >= 0 && has) {
			if (!more_cells(g)) goto fail;
			g->c[g->n++] = (Cell){ .item = open, .first = open + 1, .end = -1, .row = g->rows - 1, .col = col, .span = 1 };
			if (++col > g->cols) g->cols = col;
		}
		close_cell(d, g, j);
		if (j == g->end) break;
		open = k == WI_ROW ? j : -1;
		has = 0;
		if (k == WI_ROW || !g->rows) {
			if (!more_rows(g)) goto fail;
			if (g->first_row == g->end) g->first_row = j;
			g->row_item[g->rows++] = k == WI_ROW ? j : -1;
			col = 0;
			if (k == WI_ROW) continue;
		}
		if (!more_cells(g)) goto fail;
		int span = d->items[j].ref < 1 ? 1 : d->items[j].ref;
		g->c[g->n++] = (Cell){ .item = j, .first = j + 1, .end = -1, .row = g->rows - 1, .col = col, .span = span };
		col += span;
		if (col > g->cols) g->cols = col;
	}
	if (!g->n || g->cols > MAX_COLS) goto fail;
	for (int i = 0; i < g->n; i++)
		if (g->c[i].col + g->c[i].span > g->cols) g->c[i].span = g->cols - g->c[i].col;
	return 1;
fail:
	free_grid(g);
	return 0;
}

static void measure_table(Lay *L, int ti, int limit, int depth, int *mn, int *mx);

/* How wide items [from, to) want to be: the widest word or picture, and
 * the longest line when no line is broken. depth is the number of tables
 * they are set in (Lay.tables). */
static void measure(Lay *L, int from, int to, int base, int depth, int *mn, int *mx)
{
	const WebDoc *d = L->d;
	int line = 0, lo = 0, hi = 0;
	for (int i = from; i < to; i++) {
		const WebItem *it = &d->items[i];
		int ind = (it->indent - base) * WEB_INDENT, w, h;
		if (ind < 0) ind = 0;
		switch (it->kind) {
		case WI_TEXT: {
			if (it->text + it->len > d->pool_n) break;
			const unsigned char *t = (const unsigned char *)d->pool + it->text;
			int n = (int)it->len;
			if (it->style & WS_PRE) {
				w = text_w(L->l, (const char *)t, n, it->style);
				line += w;
				if (line + ind > lo) lo = line + ind > 400 ? 400 : line + ind;
				break;
			}
			const uint8_t *cw = cw_of(L->l, it->style);
			for (int k = 0; k < n;) {
				int ww = 0;
				if (t[k] == ' ') {
					line += cw[' '];
					k++;
					continue;
				}
				while (k < n && t[k] != ' ') ww += cw[t[k++]];
				line += ww;
				if (ww + ind > lo) lo = ww + ind;
			}
			break;
		}
		case WI_BREAK:
			if (line + ind > hi) hi = line + ind;
			line = 0;
			break;
		case WI_IMAGE:
			if (it->ref < 0 || it->ref >= d->n_images) break;
			image_box(L->l, d, it, 4000, &w, &h);
			line += w + (it->space ? L->l->cw[0][' '] : 0);
			if (w + ind > lo) lo = w + ind;
			break;
		case WI_CONTROL:
			if (it->ref < 0 || it->ref >= d->n_controls) break;
			control_box(L->l, d, &d->controls[it->ref], 4000, &w, &h);
			line += w + 4;
			if (w + ind > lo) lo = w + ind;
			break;
		case WI_RULE:
			if (20 > lo) lo = 20;
			break;
		case WI_TABLE: {
			int a, b;
			if (line + ind > hi) hi = line + ind;
			line = 0;
			measure_table(L, i, to, depth, &a, &b);
			if (a + ind > lo) lo = a + ind;
			if (b + ind > hi) hi = b + ind;
			i = table_end(d, i, to);
			break;
		}
		}
	}
	if (line > hi) hi = line;
	*mn = lo;
	*mx = hi > lo ? hi : lo;
}

/* The widths of the columns of the table at ti, set in depth tables: the
 * narrowest each can be, and the widest it wants. Returns the cell
 * padding. */
static int columns(Lay *L, int ti, Grid *g, int depth, int *cmn, int *cmx)
{
	const WebDoc *d = L->d;
	int pad = d->items[ti].space + 2;
	for (int c = 0; c < g->cols; c++) cmn[c] = cmx[c] = 0;
	for (int pass = 0; pass < 2; pass++)
		for (int i = 0; i < g->n; i++) {
			Cell *c = &g->c[i];
			if ((c->span > 1) != pass) continue;
			if (!pass) {
				measure(L, c->first, c->end, d->items[c->item].indent, depth + 1, &c->mn, &c->mx);
				int want = (int)d->items[c->item].len;
				if (want > 0 && want < 2000) {
					if (want > c->mx) c->mx = want;
					if (want > c->mn && want < 200) c->mn = want;
				}
				c->mn += 2 * pad;
				c->mx += 2 * pad;
				if (c->mn > cmn[c->col]) cmn[c->col] = c->mn;
				if (c->mx > cmx[c->col]) cmx[c->col] = c->mx;
				continue;
			}
			measure(L, c->first, c->end, d->items[c->item].indent, depth + 1, &c->mn, &c->mx);
			c->mn += 2 * pad;
			c->mx += 2 * pad;
			int lo = (c->span - 1) * CELL_GAP, hi = lo;
			for (int k = c->col; k < c->col + c->span; k++) lo += cmn[k], hi += cmx[k];
			for (int k = c->col; k < c->col + c->span; k++) {
				if (c->mn > lo) cmn[k] += (c->mn - lo + c->span - 1) / c->span;
				if (c->mx > hi) cmx[k] += (c->mx - hi + c->span - 1) / c->span;
			}
		}
	if (g->first_row > ti + 1) {
		/* A caption is set across the table, which is at least as wide
		 * as its widest word: what more it needs is shared out. */
		int cap, unused, lo = (g->cols - 1) * CELL_GAP;
		measure(L, ti + 1, g->first_row, d->items[ti].indent, depth + 1, &cap, &unused);
		for (int c = 0; c < g->cols; c++) lo += cmn[c];
		for (int c = 0; c < g->cols && cap > lo; c++) cmn[c] += (cap - lo) / g->cols + (c < (cap - lo) % g->cols);
	}
	for (int c = 0; c < g->cols; c++)
		if (cmx[c] < cmn[c]) cmx[c] = cmn[c];
	return pad;
}

/* How wide the table at ti, set in depth tables, wants to be. It goes by
 * the same rules as place_table: as lines from MAX_NEST tables deep. */
static void measure_table(Lay *L, int ti, int limit, int depth, int *mn, int *mx)
{
	Grid g;
	*mn = *mx = 0;
	if (depth >= MAX_NEST || !grid(L->d, ti, limit, &g)) {
		/* set as lines: as wide as its contents are */
		int end = table_end(L->d, ti, limit);
		measure(L, ti + 1, end, L->d->items[ti].indent, depth, mn, mx);
		return;
	}
	int cmn[MAX_COLS], cmx[MAX_COLS];
	columns(L, ti, &g, depth, cmn, cmx);
	*mn = *mx = (g.cols - 1) * CELL_GAP;
	for (int c = 0; c < g.cols; c++) *mn += cmn[c], *mx += cmx[c];
	int want = L->d->items[ti].ref;
	if (want > 0 && want > *mx) *mx = want;
	free_grid(&g);
}

/* A background or a frame drawn behind a row or a cell. */
static int box_frag(Lay *L, int item)
{
	int f = add_frag(L, item, 0, 0, 0, 0, 0, 0);
	if (f >= 0) L->content--;
	return f;
}

/* Where a background lies down the page. A row of a long article in one
 * cell is taller than h holds: the whole height is kept in `text`. */
static void set_box(WebFrag *b, int y, int h)
{
	b->y = y;
	b->h = (int16_t)(h > 32767 ? 32767 : h);
	b->text = (uint32_t)h;
	b->asc = -1;
}

/* The table at ti in columns. Returns the item after it, or ti if it is
 * to be set as lines (it is too wide, or has no cells). */
static int place_table(Lay *L, int ti, int limit)
{
	WebLayout *l = L->l;
	const WebDoc *d = L->d;
	const WebItem *t = &d->items[ti];
	if (L->tables >= MAX_NEST) return ti;
	Grid gr, *g = &gr;
	if (!grid(d, ti, limit, g)) return ti;
	int cmn[MAX_COLS], cmx[MAX_COLS], wid[MAX_COLS], x0[MAX_COLS + 1];
	int pad = columns(L, ti, g, L->tables, cmn, cmx);
	int left = L->origin + (t->indent - L->base) * WEB_INDENT, avail = L->right - left;
	int lo = (g->cols - 1) * CELL_GAP, hi = lo;
	for (int c = 0; c < g->cols; c++) lo += cmn[c], hi += cmx[c];
	if (lo > avail || avail < 40) {
		free_grid(g);
		return ti;
	}
	int target = t->ref > 0 ? (t->ref < avail ? t->ref : avail) : t->ref < 0 ? avail * -t->ref / 100 : hi < avail ? hi : avail;
	if (target < lo) target = lo;
	for (int c = 0; c < g->cols; c++) {
		if (hi <= target) {
			/* room to spare: what a width the page asked for adds is shared */
			int extra = target - hi;
			wid[c] = cmx[c] + (t->ref && hi > lo ? (int)((long)extra * cmx[c] / (hi - (g->cols - 1) * CELL_GAP)) : t->ref ? extra / g->cols : 0);
		} else wid[c] = cmn[c] + (int)((long)(target - lo) * (cmx[c] - cmn[c]) / (hi - lo));
	}
	int tw = (g->cols - 1) * CELL_GAP;
	for (int c = 0; c < g->cols; c++) tw += wid[c];
	if (t->style & WS_CENTER && tw < avail) left += (avail - tw) / 2;
	x0[0] = left;
	for (int c = 0; c < g->cols; c++) x0[c + 1] = x0[c] + wid[c] + CELL_GAP;

	if (!line_empty(L)) end_line(L, l->n_frags);
	if (L->y > L->top) L->y += L->pending;
	L->pending = 0;
	L->word = -1;
	Lay keep = *L;
	/* a caption, or what comes before the first row */
	if (g->first_row > ti + 1) {
		L->origin = left;
		L->right = left + tw;
		L->base = t->indent;
		L->tables = keep.tables + 1;
		place(L, ti + 1, g->first_row);
		end_line(L, l->n_frags);
	}
	int y = L->y, ci = 0;
	for (int r = 0; r < g->rows && ci <= g->n; r++) {
		int row_frag = l->n_frags, rowh = 0;
		int rbox = g->row_item[r] >= 0 && d->items[g->row_item[r]].style & WS_BG ? box_frag(L, g->row_item[r]) : -1;
		int from = ci;
		int fbox[MAX_COLS], ffirst[MAX_COLS + 1], fh[MAX_COLS];
		for (; ci < g->n && g->c[ci].row == r; ci++) {
			Cell *c = &g->c[ci];
			int k = ci - from;
			if (k >= MAX_COLS) continue;
			fbox[k] = d->items[c->item].style & WS_BG || d->items[ti].len ? box_frag(L, c->item) : -1;
			ffirst[k] = l->n_frags;
			int cx = x0[c->col], cw = x0[c->col + c->span] - CELL_GAP - cx;
			L->origin = L->left = L->x = cx + pad;
			L->right = cx + cw - pad;
			if (L->right <= L->origin) L->right = L->origin + 1;
			L->base = d->items[c->item].indent;
			L->top = L->y = y + pad;
			L->first = l->n_frags;
			L->content = L->pending = 0;
			L->word = -1;
			L->nolines = 1;
			L->tables = keep.tables + 1;
			place(L, c->first, c->end);
			end_line(L, l->n_frags);
			fh[k] = L->y - y + pad;
			if (fh[k] > rowh) rowh = fh[k];
		}
		int n = ci - from < MAX_COLS ? ci - from : MAX_COLS;
		ffirst[n] = l->n_frags;
		for (int k = 0; k < n; k++) {
			/* cells sit in the middle of their row unless they ask */
			const Cell *c = &g->c[from + k];
			int v = d->items[c->item].space, shift = v == 1 ? 0 : v == 2 ? rowh - fh[k] : (rowh - fh[k]) / 2;
			int stop = k + 1 < n ? (fbox[k + 1] >= 0 ? fbox[k + 1] : ffirst[k + 1]) : ffirst[n];
			for (int f = ffirst[k]; f < stop && shift > 0; f++) l->frags[f].y += shift;
			if (fbox[k] >= 0) {
				WebFrag *b = &l->frags[fbox[k]];
				b->x = (int16_t)x0[c->col];
				b->w = (int16_t)(x0[c->col + c->span] - CELL_GAP - x0[c->col]);
				set_box(b, y, rowh);
				b->len = d->items[ti].len;	/* the table's border */
			}
		}
		if (rbox >= 0) {
			WebFrag *b = &l->frags[rbox];
			b->x = (int16_t)left;
			b->w = (int16_t)tw;
			set_box(b, y, rowh);
		}
		if (!keep.nolines && l->n_frags > row_frag) {
			if (l->n_lines >= l->cap_lines) {
				int nc = l->cap_lines ? l->cap_lines * 2 : 128;
				WebLine *p = realloc(l->lines, (size_t)nc * sizeof *p);
				if (p) {
					l->lines = p;
					l->cap_lines = nc;
				}
			}
			if (l->n_lines < l->cap_lines) l->lines[l->n_lines++] = (WebLine){ .y = y, .h = rowh, .first = (uint32_t)row_frag };
		}
		y += rowh + (d->items[ti].len ? 1 : 2);
	}
	*L = keep;
	L->y = y;
	L->first = l->n_frags;
	L->content = 0;
	L->word = -1;
	L->x = L->left;
	L->pending = 6;
	int end = g->end;
	free_grid(g);
	return end < limit ? end + 1 : end;
}

void web_layout(WebLayout *l, const WebDoc *d, int width)
{
	Lay lay = { .l = l, .d = d, .y = WEB_MARGIN, .word = -1, .origin = WEB_MARGIN, .top = WEB_MARGIN }, *L = &lay;
	l->n_frags = l->n_lines = 0;
	l->width = width;
	widths(l);
	L->right = width - WEB_MARGIN;
	if (L->right < WEB_MARGIN + MIN_LINE) L->right = WEB_MARGIN + MIN_LINE;
	L->left = L->x = WEB_MARGIN;
	place(L, 0, d->n_items);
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
		if (f->asc < 0) continue;	/* a row's or a cell's background */
		if (x >= f->x && x < f->x + f->w && y >= f->y && y < f->y + f->h) return i;
	}
	return -1;
}

/* A table's row is one line, as tall as the row: inside it, go by the
 * fragments. */
int web_layout_item_y(const WebLayout *l, int item)
{
	for (int i = 0; i < l->n_lines; i++)
		for (int k = (int)l->lines[i].first; k < line_end(l, i); k++)
			if ((int)l->frags[k].item >= item && l->frags[k].asc >= 0)
				return l->frags[k].y > l->lines[i].y ? l->frags[k].y : l->lines[i].y;
	return l->height;
}

int web_layout_item_at(const WebLayout *l, int y)
{
	int line = line_at(l, y), best = -1;
	if (line >= l->n_lines) return -1;
	for (int k = (int)l->lines[line].first; k < line_end(l, line); k++) {
		const WebFrag *f = &l->frags[k];
		if (f->asc >= 0 && f->y + f->h > y && (best < 0 || (int)f->item < best)) best = (int)f->item;
	}
	return best >= 0 ? best : (int)l->frags[l->lines[line].first].item;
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

/* Upright text, n characters of it (at most 63 in the desktop's font). */
static void draw_upright(const WebLayout *l, Surface *s, int x, int base, const unsigned char *t, int n, int style, uint8_t ink)
{
	int face = web_face(style);
	if (web_face_bundled(face)) {
		web_face_draw(s, face, x, base, t, n, ink, l->cw[face]);
		return;
	}
	char buf[64];
	if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
	for (int i = 0; i < n; i++) buf[i] = (char)(l->rom ? t[i] : doc_ascii(t[i]));
	buf[n] = 0;
	gfx_text_scaled(s, x, base, buf, ink, face & 1, 1);
}

/* Slanted type: the text is set upright aside and copied row by row,
 * the upper rows further to the right. PAD rows above the line leave
 * room for accents on big capitals. */
static void draw_slanted(const WebLayout *l, Surface *s, int x, int base, const unsigned char *t, int n, int w, int style, uint8_t ink)
{
	enum { TW = SLANT_W, PAD = 6, TH = 2 * LINE_H + PAD };
	static uint8_t tmp[TW * TH];
	int sc = scale_of(style), h = LINE_H * sc + PAD, asc = ASC * sc + PAD;
	Surface up;
	if (w > TW) w = TW;
	if (w <= 0) return;
	for (int r = 0; r < h; r++) memset(tmp + r * TW, 0, (size_t)w);
	surface_init(&up, tmp, w, h, TW);
	draw_upright(l, &up, 0, asc, t, n, style, 1);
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
	const uint8_t *cw = cw_of(l, style);
	/* in pieces that the desktop's font and the slanting can take */
	int room = style & WS_ITALIC ? SLANT_W - 8 : 1 << 30;
	for (int i = 0; i < n;) {
		int k = 0, w = 0;
		while (i + k < n && k < 63 && (!k || w + cw[t[i + k]] <= room)) w += cw[t[i + k++]];
		/* the bundled faces reach a pixel or two before the pen */
		if (x - 4 < s->clip.x1 && x + w + 4 > s->clip.x0) {
			if (style & WS_ITALIC) draw_slanted(l, s, x, base, t + i, k, w + 2, style, ink);
			else draw_upright(l, s, x, base, t + i, k, style, ink);
		}
		i += k;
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
	Rect r = rect_make(x, y, f->w, web_frag_h(f));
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
			int off = im->state == WIMG_OFF;
			gfx_frame(s, r, it->link >= 0 ? link_ink() : soft_ink());
			/* a picture that is off takes a click: its frame is twice as heavy */
			if (off) gfx_frame(s, rect_inset(r, 1), it->link >= 0 ? link_ink() : soft_ink());
			gfx_set_clip(s, rect_isect(old, rect_inset(r, 1 + off)));
			draw_text(l, s, x + 4 + off, y + 1 + ASC, (const unsigned char *)label, (int)strlen(label), 0,
				  it->link >= 0 ? link_ink() : soft_ink());
			gfx_set_clip(s, old);
		}
		break;
	}
	case WI_CONTROL:
		if (it->ref >= 0 && it->ref < d->n_controls) draw_control(l, d, s, r, it->ref, m);
		return;
	case WI_ROW: case WI_CELL:
		if (it->style & WS_BG && (gfx_screen_bits > 1 || (web_lum(it->bg) < 128) != (web_lum(d->bg) < 128)))
			gfx_fill(s, r, gfx_screen_bits == 1 ? (web_lum(it->bg) < 128 ? C_BLACK : C_WHITE) : it->bg);
		if (f->len) gfx_frame(s, r, soft_ink());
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
			if (ox + f->x - 4 < clip.x1 && ox + f->x + f->w + 4 > clip.x0 && oy + f->y < clip.y1 && oy + f->y + web_frag_h(f) + 2 > clip.y0)
				draw_frag(l, d, s, f, ox, oy, m);
		}
}

int web_layout_range(const WebLayout *l, const WebDoc *d, uint32_t from, uint32_t to, int y0, int y1, Rect *out, int max)
{
	int n = 0;
	if (from >= to) return 0;
	for (int i = line_at(l, y0); i < l->n_lines && l->lines[i].y < y1; i++)
		for (int k = (int)l->lines[i].first; k < line_end(l, i); k++) {
			const WebFrag *f = &l->frags[k];
			if (f->asc < 0 || f->item >= (uint32_t)d->n_items || d->items[f->item].kind != WI_TEXT) continue;
			/* a table's row is one tall line: only what is in the band counts */
			if (f->y + f->h <= y0 || f->y >= y1) continue;
			uint32_t a = f->text, b = f->text + f->len;
			if (b > d->pool_n || b <= from || a >= to) continue;
			uint32_t s = from > a ? from : a, e = to < b ? to : b;
			int style = d->items[f->item].style;
			int x0 = f->x + text_w(l, d->pool + a, (int)(s - a), style);
			int x1 = f->x + text_w(l, d->pool + a, (int)(e - a), style);
			if (n == max) return n;
			out[n++] = rect_make(x0, f->y, x1 - x0, f->h);
		}
	return n;
}

/* How far a point is from a fragment: across lines counts more. */
static long frag_distance(const WebFrag *f, int x, int y)
{
	long dx = x < f->x ? f->x - x : x >= f->x + f->w ? x - (f->x + f->w) + 1 : 0;
	long dy = y < f->y ? f->y - y : y >= f->y + f->h ? y - (f->y + f->h) + 1 : 0;
	return dx + dy * 64;
}

long web_layout_text_at(const WebLayout *l, const WebDoc *d, int x, int y)
{
	if (!l->n_lines) return -1;
	int line = line_at(l, y);
	if (line >= l->n_lines) line = l->n_lines - 1;
	/* the nearest text on this line, or failing that on the next lines
	 * down, then up */
	const WebFrag *best = NULL;
	for (int step = 0; step < 40 && !best; step++) {
		int at = step < 20 ? line + step : line - (step - 19);
		if (at < 0 || at >= l->n_lines) continue;
		long dist = 0;
		for (int k = (int)l->lines[at].first; k < line_end(l, at); k++) {
			const WebFrag *f = &l->frags[k];
			if (f->asc < 0 || f->item >= (uint32_t)d->n_items || d->items[f->item].kind != WI_TEXT) continue;
			if (f->text + f->len > d->pool_n) continue;
			long dd = frag_distance(f, x, y);
			if (!best || dd < dist) best = f, dist = dd;
		}
	}
	if (!best) return -1;
	/* above or below the text: its start or its end */
	if (y < best->y && x < best->x + best->w) return best->text;
	const char *t = d->pool + best->text;
	int style = d->items[best->item].style, at = x - best->x, w = 0;
	for (uint32_t i = 0; i < best->len; i++) {
		int cw = text_w(l, t + i, 1, style);
		if (at < w + cw / 2) return best->text + i;
		w += cw;
	}
	return best->text + best->len;
}
