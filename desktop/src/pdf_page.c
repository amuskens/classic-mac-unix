/*
 * pdf_page.c - draw a page of a PDF into a picture (pdf.h).
 *
 * What is drawn: filled and stroked paths with smoothed edges, images
 * (through the picture decoders), and text. Text is drawn with the
 * desktop's own bitmap font, each word stretched into the place and size
 * the PDF gives it: the fonts in the file are not read, so words sit where
 * they should and can be read, in the wrong typeface.
 *
 * Numbers are 16.16 fixed point in the page's units and 24.8 in pixels.
 */
#include <stdlib.h>
#include <string.h>
#include "doc.h"
#include "gfx.h"
#include "pdf.h"

typedef struct {
	int32_t a, b, c, d;	/* 16.16 */
	int64_t e, f;
} Mat;

typedef struct {
	uint8_t r, g, b;
} Rgb;

typedef struct {
	int32_t x, y;		/* pixels, 24.8 */
	uint8_t move;
} Pt;

typedef struct {
	int32_t x, dx;		/* 16.16 pixels at the current sample row, and a row on */
	int32_t s0, s1;		/* first and last sample row: four to a pixel */
	int8_t dir;
} Edge;

typedef struct {
	uint16_t lo, hi, uni;
} Range;

typedef struct {
	int key;		/* the font's object number */
	uint8_t type0, type3, known, bold;
	uint8_t mac[256];	/* a simple font's codes as MacRoman, 0 for none */
	int16_t w[256];
	int dw;
	Range *cw, *tu;		/* widths and Unicode values of two-byte codes */
	int ncw, ntu;
} Font;

enum { CS_PLAIN, CS_TINT, CS_INDEXED, CS_PATTERN, CS_LAB };
enum { K_GRAY, K_RGB, K_CMYK, K_INDEXED, K_TINT, K_LAB };

typedef struct {
	Mat ctm;
	Rgb fill, stroke;
	uint8_t fill_cs, stroke_cs, alpha;
	int32_t lw;
	Rect clip;
	int32_t tc, tw, tz, tl, ts, tfs;
	int tr;
	Font *font;
} GState;

typedef struct {
	Pdf *pdf;
	Pic *pic;
	int skipped, depth;
	long ops;
	GState gs[24], *g;
	int ngs;
	Pt *pt;
	int npt, ptcap, pending_clip;
	int32_t cx, cy, sx, sy;	/* the current point and the subpath's start, in pixels */
	Edge *edge;
	int *active, edgecap;
	int16_t *cov;
	Mat tm, tlm;
	Font fonts[12];
	int nfonts;
	/* the word being collected */
	char word[64];
	int nword;
	int64_t pen, word_x;	/* along the text line, 16.16 text units */
	uint8_t *bits;
} Ctx;

/* ---------------------------------------------------------- arithmetic */

static int32_t clamp32(int64_t v)
{
	return v > 0x7fffffff ? 0x7fffffff : v < -0x7fffffff ? -0x7fffffff : (int32_t)v;
}

static int32_t mul(int32_t x, int32_t y)
{
	return clamp32(((int64_t)x * y) >> 16);
}

/* First m, then n. */
static Mat mat_mul(const Mat *m, const Mat *n)
{
	Mat r;
	r.a = clamp32((((int64_t)m->a * n->a) + ((int64_t)m->b * n->c)) >> 16);
	r.b = clamp32((((int64_t)m->a * n->b) + ((int64_t)m->b * n->d)) >> 16);
	r.c = clamp32((((int64_t)m->c * n->a) + ((int64_t)m->d * n->c)) >> 16);
	r.d = clamp32((((int64_t)m->c * n->b) + ((int64_t)m->d * n->d)) >> 16);
	int64_t e = m->e, f = m->f, lim = (int64_t)1 << 40;
	e = e > lim ? lim : e < -lim ? -lim : e;
	f = f > lim ? lim : f < -lim ? -lim : f;
	r.e = ((e * n->a + f * n->c) >> 16) + n->e;
	r.f = ((e * n->b + f * n->d) >> 16) + n->f;
	return r;
}

/* A point in page units to pixels (24.8), kept within reason. */
static void apply(const Mat *m, int32_t x, int32_t y, int32_t *px, int32_t *py)
{
	int64_t X = ((((int64_t)m->a * x + (int64_t)m->c * y) >> 16) + m->e) >> 8;
	int64_t Y = ((((int64_t)m->b * x + (int64_t)m->d * y) >> 16) + m->f) >> 8;
	int64_t lim = 20000 << 8;
	*px = X > lim ? lim : X < -lim ? -lim : (int32_t)X;
	*py = Y > lim ? lim : Y < -lim ? -lim : (int32_t)Y;
}

static uint32_t isqrt(uint64_t v)
{
	uint64_t r = 0, bit = (uint64_t)1 << 62;
	while (bit > v) bit >>= 2;
	for (; bit; bit >>= 2) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else
			r >>= 1;
	}
	return (uint32_t)r;
}

/* How much a matrix enlarges lengths, 16.16. */
static int32_t mat_scale(const Mat *m)
{
	int64_t det = ((int64_t)m->a * m->d - (int64_t)m->b * m->c) >> 16;
	return isqrt((uint64_t)(det < 0 ? -det : det) << 16);
}

/* ------------------------------------------------------------- pixels */

static inline void blend(Pic *pic, int x, int y, Rgb c, int a)
{
	if (a <= 0) return;
	a += a >> 7;
	if (pic->gray) {
		uint8_t *p = pic->px + (size_t)y * pic->w + x;
		int l = (c.r * 77 + c.g * 151 + c.b * 28) >> 8;
		*p = a >= 256 ? l : *p + (((l - *p) * a) >> 8);
		return;
	}
	uint16_t *p = (uint16_t *)pic->px + (size_t)y * pic->w + x;
	if (a >= 256) {
		*p = (c.r >> 3) << 11 | (c.g >> 2) << 5 | c.b >> 3;
		return;
	}
	int r = *p >> 11, g = *p >> 5 & 63, b = *p & 31;
	r += (((c.r >> 3) - r) * a) >> 8;
	g += (((c.g >> 2) - g) * a) >> 8;
	b += (((c.b >> 3) - b) * a) >> 8;
	*p = r << 11 | g << 5 | b;
}

/* --------------------------------------------------------------- paths */

static int add_pt(Ctx *c, int32_t x, int32_t y, int move)
{
	if (c->npt == c->ptcap) {
		int cap = c->ptcap ? c->ptcap * 2 : 256;
		Pt *pt = cap > 400000 ? NULL : realloc(c->pt, cap * sizeof *pt);
		if (!pt) return -1;
		c->pt = pt;
		c->ptcap = cap;
	}
	c->pt[c->npt].x = x;
	c->pt[c->npt].y = y;
	c->pt[c->npt++].move = move;
	c->cx = x;
	c->cy = y;
	if (move) {
		c->sx = x;
		c->sy = y;
	}
	return 0;
}

static void curve(Ctx *c, int32_t x1, int32_t y1, int32_t x2, int32_t y2, int32_t x3, int32_t y3)
{
	int32_t x0 = c->cx, y0 = c->cy;
	long len = labs(x1 - x0) + labs(y1 - y0) + labs(x2 - x1) + labs(y2 - y1) + labs(x3 - x2) + labs(y3 - y2);
	int n = 4 + (int)(len >> 11);
	if (n > 40) n = 40;
	int64_t n3 = (int64_t)n * n * n;
	for (int t = 1; t <= n; t++) {
		int64_t u = n - t, w0 = u * u * u, w1 = 3 * u * u * t, w2 = 3 * u * t * t, w3 = (int64_t)t * t * t;
		add_pt(c, (int32_t)((w0 * x0 + w1 * x1 + w2 * x2 + w3 * x3) / n3), (int32_t)((w0 * y0 + w1 * y1 + w2 * y2 + w3 * y3) / n3), 0);
	}
}

static int by_start(const void *a, const void *b)
{
	const Edge *x = a, *y = b;
	return x->s0 < y->s0 ? -1 : x->s0 > y->s0;
}

/* Fill a path. Each pixel row is sampled four times down, and across by
 * how much of each pixel a span covers. */
static void fill(Ctx *c, const Pt *pt, int n, int evenodd, Rgb col)
{
	Pic *pic = c->pic;
	Rect clip = c->g->clip;
	if (n < 2 || rect_empty(clip)) return;
	if (n + 2 > c->edgecap) {
		int cap = n + 64;
		Edge *e = realloc(c->edge, cap * sizeof *e);
		if (!e) return;
		c->edge = e;
		int *act = realloc(c->active, cap * sizeof *act);
		if (!act) return;
		c->active = act;
		c->edgecap = cap;
	}
	Edge *edge = c->edge;
	int ne = 0, smin = clip.y0 * 4, smax = clip.y1 * 4 - 1, start = 0;
	for (int i = 1; i <= n; i++) {
		/* The side from the point before; at the end of a subpath, the
		 * side that closes it. */
		int close = i == n || pt[i].move;
		const Pt *p = &pt[i - 1], *q = close ? &pt[start] : &pt[i];
		if (close) start = i;
		if (p->y == q->y) continue;
		int dir = p->y < q->y ? 1 : -1;
		if (dir < 0) { const Pt *t = p; p = q; q = t; }
		int s0 = (p->y + 31) >> 6, s1 = ((q->y + 31) >> 6) - 1;
		if (s0 > s1 || s1 < smin || s0 > smax) continue;
		int64_t dx = (int64_t)(q->x - p->x) * 16384 / (q->y - p->y);
		int64_t x = (int64_t)p->x * 256 + (int64_t)(q->x - p->x) * (s0 * 64 + 32 - p->y) * 256 / (q->y - p->y);
		if (s0 < smin) {
			x += dx * (smin - s0);
			s0 = smin;
		}
		Edge *e = &edge[ne++];
		e->x = clamp32(x);
		e->dx = clamp32(dx);
		e->s0 = s0;
		e->s1 = s1 > smax ? smax : s1;
		e->dir = dir;
	}
	if (!ne) return;
	qsort(edge, ne, sizeof *edge, by_start);
	int *act = c->active, na = 0, next = 0, lo = clip.x1, hi = clip.x0 - 1, alpha = c->g->alpha;
	int16_t *cov = c->cov;
	int32_t cx0 = clip.x0 << 16, cx1 = clip.x1 << 16;
	for (int s = edge[0].s0; s <= smax && (na || next < ne); s++) {
		while (next < ne && edge[next].s0 <= s) act[na++] = next++;
		/* Keep the crossings in order from the left. */
		for (int i = 1; i < na; i++) {
			int v = act[i], j = i;
			for (; j > 0 && edge[act[j - 1]].x > edge[v].x; j--) act[j] = act[j - 1];
			act[j] = v;
		}
		int wind = 0;
		int32_t from = 0;
		for (int i = 0; i < na; i++) {
			Edge *e = &edge[act[i]];
			int was = wind;
			wind = evenodd ? !wind : wind + e->dir;
			if (!was && wind) from = e->x;
			if (!was || wind) continue;
			int32_t xa = from < cx0 ? cx0 : from, xb = e->x > cx1 ? cx1 : e->x;
			if (xa >= xb) continue;
			int ia = xa >> 16, ib = xb >> 16;
			if (ia < lo) lo = ia;
			if (ia == ib) cov[ia] += (xb - xa) >> 10;
			else {
				cov[ia] += (0x10000 - (xa & 0xffff)) >> 10;
				for (int k = ia + 1; k < ib; k++) cov[k] += 64;
				if (xb & 0xffff) cov[ib] += (xb & 0xffff) >> 10;
				else ib--;
			}
			if (ib > hi) hi = ib;
		}
		int kept = 0;
		for (int i = 0; i < na; i++) {
			Edge *e = &edge[act[i]];
			if (e->s1 <= s) continue;
			e->x = clamp32((int64_t)e->x + e->dx);
			act[kept++] = act[i];
		}
		na = kept;
		if ((s & 3) == 3 || s == smax || (!na && next >= ne) || (!na && edge[next].s0 > (s | 3))) {
			int y = s >> 2;
			if (hi >= clip.x1) hi = clip.x1 - 1;
			for (int k = lo; k <= hi; k++) {
				int a = cov[k];
				cov[k] = 0;
				if (a) blend(pic, k, y, col, (a >= 255 ? 255 : a) * alpha / 255);
			}
			lo = clip.x1;
			hi = clip.x0 - 1;
			/* Nothing until the next side starts. */
			if (!na && next < ne && edge[next].s0 > s) s = edge[next].s0 - 1;
		}
	}
}

static void stroke(Ctx *c)
{
	int32_t half = mul(c->g->lw, mat_scale(&c->g->ctm)) >> 9;	/* half the width, 24.8 */
	if (half < 128) half = 128;
	for (int i = 1; i < c->npt; i++) {
		const Pt *p = &c->pt[i - 1], *q = &c->pt[i];
		if (q->move) continue;
		int64_t dx = q->x - p->x, dy = q->y - p->y;
		int64_t len = isqrt((uint64_t)(dx * dx + dy * dy));
		if (!len) continue;
		int32_t ux = (int32_t)(dx * half / len), uy = (int32_t)(dy * half / len);
		/* A rectangle around the segment, longer by half the width at
		 * each end so that corners close. */
		Pt quad[4] = { { p->x - ux + uy, p->y - uy - ux, 1 }, { q->x + ux + uy, q->y + uy - ux, 0 },
			       { q->x + ux - uy, q->y + uy + ux, 0 }, { p->x - ux - uy, p->y - uy + ux, 0 } };
		fill(c, quad, 4, 0, c->g->stroke);
	}
}

static Rect path_box(const Ctx *c)
{
	int32_t x0 = 0x7fffffff, y0 = 0x7fffffff, x1 = -0x7fffffff, y1 = -0x7fffffff;
	for (int i = 0; i < c->npt; i++) {
		if (c->pt[i].x < x0) x0 = c->pt[i].x;
		if (c->pt[i].x > x1) x1 = c->pt[i].x;
		if (c->pt[i].y < y0) y0 = c->pt[i].y;
		if (c->pt[i].y > y1) y1 = c->pt[i].y;
	}
	if (!c->npt) return rect_make(0, 0, 0, 0);
	Rect r = { (x0 + 64) >> 8, (y0 + 64) >> 8, (x1 + 192) >> 8, (y1 + 192) >> 8 };
	return r;
}

/* ------------------------------------------- pictures placed by a matrix */

typedef struct {
	const Pic *pic, *alpha;
	const uint8_t *bits;	/* a word: one byte a pixel, C_WHITE where there is none */
	int stride, mask;	/* mask: the picture's grays say how much colour to lay */
	Rgb col;
} Src;

static int sample(const Src *s, int w, int h, int64_t u, int64_t t, Rgb *col)
{
	if (u < 0 || t < 0) return 0;
	int x = (int)(u >> 16), y = (int)(t >> 16);
	if (x >= w || y >= h) return 0;
	if (s->bits) return s->bits[y * s->stride + x] != C_WHITE ? 255 : 0;
	const Pic *p = s->pic;
	if (p->gray) {
		int v = p->px[(size_t)y * p->w + x];
		if (s->mask) return v;
		col->r = col->g = col->b = v;
	} else {
		unsigned v = ((const uint16_t *)p->px)[(size_t)y * p->w + x];
		col->r = (v >> 11) << 3 | v >> 13;
		col->g = (v >> 5 & 63) << 2 | (v >> 9 & 3);
		col->b = (v & 31) << 3 | (v >> 2 & 7);
	}
	if (!s->alpha) return 255;
	/* The soft mask has its own size over the same square. */
	return s->alpha->px[(size_t)(t * s->alpha->h / h >> 16) * s->alpha->w + (size_t)(u * s->alpha->w / w >> 16)];
}

/* Draw a source of w x h pixels where m puts the unit square. */
static void draw_affine(Ctx *c, const Mat *m, const Src *s, int w, int h)
{
	Rect clip = c->g->clip;
	int64_t xs[4] = { m->e, m->e + m->a, m->e + m->c, m->e + m->a + m->c }, ys[4] = { m->f, m->f + m->b, m->f + m->d, m->f + m->b + m->d };
	int64_t x0 = xs[0], x1 = xs[0], y0 = ys[0], y1 = ys[0];
	for (int i = 1; i < 4; i++) {
		if (xs[i] < x0) x0 = xs[i];
		if (xs[i] > x1) x1 = xs[i];
		if (ys[i] < y0) y0 = ys[i];
		if (ys[i] > y1) y1 = ys[i];
	}
	int64_t big = (int64_t)30000 << 16;
	if (x0 > big || y0 > big || x1 < -big || y1 < -big) return;
	Rect r = { (int)(x0 >> 16), (int)(y0 >> 16), (int)((x1 >> 16) + 1), (int)((y1 >> 16) + 1) };
	r = rect_isect(r, clip);
	int64_t det = ((int64_t)m->a * m->d - (int64_t)m->b * m->c) >> 16;
	if (rect_empty(r) || !det || w < 1 || h < 1) return;
	/* Source pixels for one pixel across and one down. */
	int64_t ux = (int64_t)m->d * w * 65536 / det, uy = -((int64_t)m->c * w * 65536 / det);
	int64_t tx = (int64_t)m->b * h * 65536 / det, ty = -((int64_t)m->a * h * 65536 / det);
	int soft = s->bits != NULL, alpha = c->g->alpha;
	for (int y = r.y0; y < r.y1; y++) {
		int64_t px = ((int64_t)r.x0 << 16) + 32768 - m->e, py = ((int64_t)y << 16) + 32768 - m->f;
		/* Rows of the source run down from the top of the square. */
		int64_t u = (px * ux + py * uy) >> 16, t = ((int64_t)h << 16) + ((px * tx + py * ty) >> 16);
		for (int x = r.x0; x < r.x1; x++, u += ux, t += tx) {
			Rgb col = s->col;
			int a;
			if (soft) {
				/* Four samples a pixel smooth a stretched word. */
				int64_t ax = ux / 4, ay = uy / 4, bx = tx / 4, by = ty / 4;
				a = (sample(s, w, h, u - ax - ay, t - bx - by, &col) + sample(s, w, h, u + ax - ay, t + bx - by, &col) +
				     sample(s, w, h, u - ax + ay, t - bx + by, &col) + sample(s, w, h, u + ax + ay, t + bx + by, &col)) / 4;
			} else
				a = sample(s, w, h, u, t, &col);
			if (s->mask) col = s->col;
			if (a) blend(c->pic, x, y, col, a * alpha / 255);
		}
	}
}

/* -------------------------------------------------------------- colour */

static Rgb rgb(int r, int g, int b)
{
	Rgb c = { r < 0 ? 0 : r > 255 ? 255 : r, g < 0 ? 0 : g > 255 ? 255 : g, b < 0 ? 0 : b > 255 ? 255 : b };
	return c;
}

static int unit(const PdfObj *o)	/* a number from 0 to 1 as 0 to 255 */
{
	int32_t v = pdf_fix(o);
	return v <= 0 ? 0 : v >= 65536 ? 255 : (v * 255 + 32768) >> 16;
}

static Rgb colour_of(const PdfObj *st, int n, int cs)
{
	if (cs == CS_PATTERN || !n || st[n - 1].type == P_NAME) return rgb(128, 128, 128);
	if (cs == CS_TINT) {
		int v = 255 - unit(&st[0]);
		return rgb(v, v, v);
	}
	if (cs == CS_LAB) {
		int v = pdf_int(&st[0]) * 255 / 100;
		return rgb(v, v, v);
	}
	if (n >= 4) {
		int k = unit(&st[3]);
		return rgb(255 - unit(&st[0]) - k, 255 - unit(&st[1]) - k, 255 - unit(&st[2]) - k);
	}
	if (n == 3) return rgb(unit(&st[0]), unit(&st[1]), unit(&st[2]));
	return rgb(unit(&st[0]), unit(&st[0]), unit(&st[0]));
}

typedef struct {
	int kind, n;
	uint8_t pal[768];
	int npal;
} Space;

static int space_of(Ctx *c, const PdfObj *res, const PdfObj *o, Space *sp, int depth)
{
	PdfObj v, t, base;
	sp->kind = K_GRAY;
	sp->n = 1;
	if (depth > 4) return -1;
	if (o->type == P_NAME) {
		if (pdf_is(o, "DeviceGray") || pdf_is(o, "G") || pdf_is(o, "CalGray")) return 0;
		if (pdf_is(o, "DeviceRGB") || pdf_is(o, "RGB") || pdf_is(o, "CalRGB")) return sp->kind = K_RGB, sp->n = 3, 0;
		if (pdf_is(o, "DeviceCMYK") || pdf_is(o, "CMYK")) return sp->kind = K_CMYK, sp->n = 4, 0;
		if (pdf_is(o, "Pattern")) return -1;
		char name[64];
		size_t len = o->end - o->p;
		if (len >= sizeof name || !pdf_get(c->pdf, res, "ColorSpace", &v)) return -1;
		memcpy(name, o->p, len);
		name[len] = 0;
		if (!pdf_get(c->pdf, &v, name, &t)) return -1;
		return space_of(c, res, &t, sp, depth + 1);
	}
	if (o->type != P_ARRAY) return -1;
	const uint8_t *at = o->p;
	if (!pdf_next(c->pdf, o, &at, &t)) return -1;
	if (pdf_is(&t, "ICCBased")) {
		if (!pdf_next(c->pdf, o, &at, &v) || !pdf_get(c->pdf, &v, "N", &t)) return -1;
		sp->n = pdf_int(&t);
		sp->kind = sp->n == 3 ? K_RGB : sp->n == 4 ? K_CMYK : K_GRAY;
		return sp->n == 1 || sp->n == 3 || sp->n == 4 ? 0 : -1;
	}
	if (pdf_is(&t, "CalRGB") || pdf_is(&t, "DeviceRGB")) return sp->kind = K_RGB, sp->n = 3, 0;
	if (pdf_is(&t, "CalGray") || pdf_is(&t, "DeviceGray")) return 0;
	if (pdf_is(&t, "DeviceCMYK")) return sp->kind = K_CMYK, sp->n = 4, 0;
	if (pdf_is(&t, "Lab")) return sp->kind = K_LAB, sp->n = 3, 0;
	if (pdf_is(&t, "Separation")) return sp->kind = K_TINT, 0;
	if (pdf_is(&t, "DeviceN")) {
		int n = 0;
		if (!pdf_next(c->pdf, o, &at, &v) || v.type != P_ARRAY) return -1;
		for (const uint8_t *k = v.p; pdf_next(c->pdf, &v, &k, &t);) n++;
		sp->kind = K_TINT;
		sp->n = n;
		return n >= 1 && n <= 8 ? 0 : -1;
	}
	if (pdf_is(&t, "Indexed") || pdf_is(&t, "I")) {
		Space b;
		uint8_t raw[1024], *own = NULL;
		const uint8_t *data = raw;
		size_t len = 0;
		if (!pdf_next(c->pdf, o, &at, &base) || space_of(c, res, &base, &b, depth + 1) || b.kind > K_CMYK) return -1;
		if (!pdf_next(c->pdf, o, &at, &v) || !pdf_next(c->pdf, o, &at, &t)) return -1;
		if (t.type == P_STREAM) data = own = pdf_stream_all(c->pdf, &t, &len, 1024);
		else len = pdf_string(&t, raw, sizeof raw);
		if (!data) return -1;
		sp->kind = K_INDEXED;
		sp->npal = (int)(len / b.n) < pdf_int(&v) + 1 ? (int)(len / b.n) : pdf_int(&v) + 1;
		if (sp->npal > 256) sp->npal = 256;
		for (int i = 0; i < sp->npal; i++) {
			const uint8_t *q = data + i * b.n;
			Rgb col = b.kind == K_RGB ? rgb(q[0], q[1], q[2]) : b.kind == K_CMYK ? rgb(255 - q[0] - q[3], 255 - q[1] - q[3], 255 - q[2] - q[3]) : rgb(q[0], q[0], q[0]);
			sp->pal[i * 3] = col.r;
			sp->pal[i * 3 + 1] = col.g;
			sp->pal[i * 3 + 2] = col.b;
		}
		free(own);
		return 0;
	}
	return -1;
}

/* What sc and scn mean after cs. */
static int paint_space(Ctx *c, const PdfObj *res, const PdfObj *o)
{
	Space sp;
	if (pdf_is(o, "Pattern")) return CS_PATTERN;
	if (space_of(c, res, o, &sp, 0)) return CS_PATTERN;
	return sp.kind == K_TINT ? CS_TINT : sp.kind == K_INDEXED ? CS_INDEXED : sp.kind == K_LAB ? CS_LAB : CS_PLAIN;
}

/* -------------------------------------------------------------- images */

static int get2(Ctx *c, const PdfObj *d, const char *key, const char *abbr, PdfObj *out)
{
	return pdf_get(c->pdf, d, key, out) || (d->type == P_DICT && pdf_get(c->pdf, d, abbr, out));
}

/* An image as a stored picture no larger than it will be drawn.
 * mask: a stencil or a soft mask, kept as how much to lay. */
static int image_pic(Ctx *c, const PdfObj *res, const PdfObj *img, int want_w, int want_h, int mask, Pic *out)
{
	PdfObj v;
	PdfStream st;
	PicSink sink = { .max_bytes = pdf_max_work(c->pdf) / 2, .want_w = want_w, .want_h = want_h };
	int w = get2(c, img, "Width", "W", &v) ? pdf_int(&v) : 0, h = get2(c, img, "Height", "H", &v) ? pdf_int(&v) : 0;
	int bpc = get2(c, img, "BitsPerComponent", "BPC", &v) ? pdf_int(&v) : 8;
	int stencil = get2(c, img, "ImageMask", "IM", &v) && v.num, invert = 0;
	memset(out, 0, sizeof *out);
	if (w < 1 || h < 1 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE || pdf_stream_open(c->pdf, img, &st)) return -1;
	if (st.image == 'D') {
		int r = jpeg_decode(st.in, st.end - st.in, &sink);
		pdf_stream_close(&st);
		pic_end(&sink);
		*out = sink.pic;
		if (r || !out->px) {
			/* A damaged picture is not drawn, and not kept either. */
			pic_free(out);
			return -1;
		}
		return 0;
	}
	if (st.image) {
		pdf_stream_close(&st);
		return -1;
	}
	Space sp = { K_GRAY, 1 };
	if (stencil) bpc = 1;
	else if (!get2(c, img, "ColorSpace", "CS", &v) || space_of(c, res, &v, &sp, 0)) {
		pdf_stream_close(&st);
		return -1;
	}
	if (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16) bpc = 8;
	if (get2(c, img, "Decode", "D", &v) && v.type == P_ARRAY) {
		PdfObj first;
		const uint8_t *at = v.p;
		invert = pdf_next(c->pdf, &v, &at, &first) && pdf_fix(&first) > 0 && sp.kind != K_INDEXED;
	}
	int gray = mask || stencil || sp.kind == K_GRAY || sp.kind == K_TINT || sp.kind == K_LAB;
	size_t rowbytes = ((size_t)w * sp.n * bpc + 7) / 8;
	uint8_t *raw = malloc(rowbytes + 1), *row = malloc((size_t)w * 3);
	int ok = raw && row && pic_begin(&sink, w, h, gray, 0);
	for (int y = 0; ok && y < h; y++) {
		long got = 0, r;
		while (got < (long)rowbytes && (r = pdf_stream_read(&st, raw + got, rowbytes - got)) > 0) got += r;
		if (got <= 0) break;
		memset(raw + got, 0, rowbytes - got);
		const uint8_t *in = raw;
		int bit = 0, max = (1 << (bpc > 8 ? 8 : bpc)) - 1;
		for (int x = 0; x < w; x++) {
			int s[8];
			for (int k = 0; k < sp.n; k++) {
				if (bpc == 8) s[k] = *in++;
				else if (bpc == 16) s[k] = *in, in += 2;
				else {
					s[k] = (*in >> (8 - bpc - bit)) & max;
					if ((bit += bpc) == 8) bit = 0, in++;
				}
				if (bpc < 8 && sp.kind != K_INDEXED) s[k] = s[k] * 255 / max;
			}
			if (stencil) row[x] = (s[0] ? 0 : 255) ^ (invert ? 255 : 0);
			else if (sp.kind == K_GRAY) row[x] = invert ? 255 - s[0] : s[0];
			else if (sp.kind == K_TINT) row[x] = invert ? s[0] : 255 - s[0];
			else if (sp.kind == K_LAB) row[x] = s[0];
			else {
				Rgb col;
				if (sp.kind == K_INDEXED) {
					int i = s[0] < sp.npal ? s[0] : 0;
					col = rgb(sp.pal[i * 3], sp.pal[i * 3 + 1], sp.pal[i * 3 + 2]);
				} else if (sp.kind == K_CMYK) col = rgb(255 - s[0] - s[3], 255 - s[1] - s[3], 255 - s[2] - s[3]);
				else col = rgb(s[0], s[1], s[2]);
				if (gray) row[x] = (col.r * 77 + col.g * 151 + col.b * 28) >> 8;
				else {
					row[x * 3] = col.r;
					row[x * 3 + 1] = col.g;
					row[x * 3 + 2] = col.b;
				}
			}
		}
		if (bit) in++;
		pic_row(&sink, y, row);
	}
	free(raw);
	free(row);
	pdf_stream_close(&st);
	pic_end(&sink);
	*out = sink.pic;
	if (!ok || !out->px) {
		pic_free(out);
		return -1;
	}
	return 0;
}

static void draw_image(Ctx *c, const PdfObj *res, const PdfObj *img)
{
	PdfObj v;
	Pic pic, alpha;
	Mat m = c->g->ctm;
	Src src = { .col = c->g->fill };
	int stencil = get2(c, img, "ImageMask", "IM", &v) && v.num;
	/* About as many pixels as it will cover. */
	int ww = (int)((llabs(m.a) + llabs(m.c)) >> 16) + 1, wh = (int)((llabs(m.b) + llabs(m.d)) >> 16) + 1;
	memset(&alpha, 0, sizeof alpha);
	if (image_pic(c, res, img, ww, wh, 0, &pic)) {
		/* What cannot be read leaves a gray place. */
		Pt quad[4];
		int32_t x[4] = { 0, 65536, 65536, 0 }, y[4] = { 0, 0, 65536, 65536 };
		for (int i = 0; i < 4; i++) {
			apply(&m, x[i], y[i], &quad[i].x, &quad[i].y);
			quad[i].move = !i;
		}
		fill(c, quad, 4, 0, rgb(210, 210, 210));
		c->skipped++;
		return;
	}
	if (!stencil && pdf_get(c->pdf, img, "SMask", &v) && v.type == P_STREAM && !image_pic(c, res, &v, ww, wh, 1, &alpha)) src.alpha = &alpha;
	src.pic = &pic;
	src.mask = stencil;
	draw_affine(c, &m, &src, pic.w, pic.h);
	pic_free(&pic);
	pic_free(&alpha);
}

/* --------------------------------------------------------------- fonts */

/* Glyph names for MacRoman 0x20 to 0x7e without letters, and 0x80 to 0xff. */
static const char names_low[] =
	"space exclam quotedbl numbersign dollar percent ampersand quotesingle parenleft parenright asterisk plus comma hyphen "
	"period slash zero one two three four five six seven eight nine colon semicolon less equal greater question at ";
static const char names_mid[] = "bracketleft backslash bracketright asciicircum underscore grave ";
static const char names_end[] = "braceleft bar braceright asciitilde ";
static const char names_high[] =
	"Adieresis Aring Ccedilla Eacute Ntilde Odieresis Udieresis aacute agrave acircumflex adieresis atilde aring ccedilla eacute egrave "
	"ecircumflex edieresis iacute igrave icircumflex idieresis ntilde oacute ograve ocircumflex odieresis otilde uacute ugrave "
	"ucircumflex udieresis dagger degree cent sterling section bullet paragraph germandbls registered copyright trademark acute "
	"dieresis notequal AE Oslash infinity plusminus lessequal greaterequal yen mu partialdiff summation product pi integral "
	"ordfeminine ordmasculine Omega ae oslash questiondown exclamdown logicalnot radical florin approxequal Delta guillemotleft "
	"guillemotright ellipsis nbspace Agrave Atilde Otilde OE oe endash emdash quotedblleft quotedblright quoteleft quoteright divide "
	"lozenge ydieresis Ydieresis fraction Euro guilsinglleft guilsinglright fi fl daggerdbl periodcentered quotesinglbase "
	"quotedblbase perthousand Acircumflex Ecircumflex Aacute Edieresis Egrave Iacute Icircumflex Idieresis Igrave Oacute "
	"Ocircumflex apple Ograve Uacute Ucircumflex Ugrave dotlessi circumflex tilde macron breve dotaccent ring cedilla hungarumlaut "
	"ogonek caron ";

static int in_list(const char *list, int first, const uint8_t *name, size_t n)
{
	for (int code = first; *list; code++) {
		const char *e = strchr(list, ' ');
		if ((size_t)(e - list) == n && !memcmp(list, name, n)) return code;
		list = e + 1;
	}
	return 0;
}

static int glyph_name(const uint8_t *name, size_t n)
{
	static const struct {
		const char *name;
		uint8_t code;
	} more[] = { { "nonbreakingspace", 0xca }, { "minus", '-' }, { "sfthyphen", '-' }, { "middot", 0xe1 }, { "currency", 0xdb },
		     { "Scaron", 'S' }, { "scaron", 's' }, { "Zcaron", 'Z' }, { "zcaron", 'z' }, { "Lslash", 'L' }, { "lslash", 'l' },
		     { "Eth", 'D' }, { "eth", 'd' }, { "Yacute", 'Y' }, { "yacute", 'y' }, { "multiply", 'x' }, { "brokenbar", '|' },
		     { "ff", 'f' }, { "mu1", 0xb5 }, { "Delta1", 0xc6 }, { "Omega1", 0xbd }, { "Euro1", 0xdb } };
	int code;
	if (n == 1) return name[0];
	if ((code = in_list(names_low, 0x20, name, n)) || (code = in_list(names_mid, 0x5b, name, n)) ||
	    (code = in_list(names_end, 0x7b, name, n)) || (code = in_list(names_high, 0x80, name, n)))
		return code;
	for (unsigned i = 0; i < sizeof more / sizeof more[0]; i++)
		if (strlen(more[i].name) == n && !memcmp(more[i].name, name, n)) return more[i].code;
	if (n >= 7 && !memcmp(name, "uni", 3)) {
		unsigned v = 0;
		for (int i = 3; i < 7; i++) v = v * 16 + (name[i] <= '9' ? name[i] - '0' : (name[i] | 32) - 'a' + 10);
		return doc_macroman(v & 0xffff);
	}
	return 0;
}

/* Adobe's standard encoding above 0xa0, as Unicode. */
static const uint16_t standard_high[96] = {
	0, 0xa1, 0xa2, 0xa3, 0x2044, 0xa5, 0x192, 0xa7, 0xa4, 0x27, 0x201c, 0xab, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0, 0x2013, 0x2020, 0x2021, 0xb7, 0, 0xb6, 0x2022, 0x201a, 0x201e, 0x201d, 0xbb, 0x2026, 0x2030, 0, 0xbf,
	0, 0x60, 0xb4, 0x2c6, 0x2dc, 0xaf, 0x2d8, 0x2d9, 0xa8, 0, 0x2da, 0xb8, 0, 0x2dd, 0x2db, 0x2c7,
	0x2014, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0xc6, 0, 0xaa, 0, 0, 0, 0, 0x141, 0xd8, 0x152, 0xba, 0, 0, 0, 0,
	0, 0xe6, 0, 0, 0, 0x131, 0, 0, 0x142, 0xf8, 0x153, 0xdf, 0, 0, 0, 0
};

/* The Symbol font's characters that MacRoman has. */
static int symbol_char(int code)
{
	static const uint8_t pairs[] = { 0xb9, 0xad, 0xa3, 0xb2, 0xb3, 0xb3, 0xa5, 0xb0, 0xb1, 0xb1, 0xb6, 0xb6, 0xe5, 0xb7, 0xd5, 0xb8, 0x70, 0xb9,
					 0xf2, 0xba, 0x57, 0xbd, 0xd6, 0xc3, 0xbb, 0xc5, 0x44, 0xc6, 0xe0, 0xd7, 0xb7, 0xa5, 0xa4, 0xda, 0x6d, 0xb5,
					 0xb4, 'x', 0xb8, 0xd6, 0xd8, 0xc2, 0xbc, 0xc9, 0xd2, 0xa8, 0xd3, 0xa9, 0xd4, 0xaa, 0xb0, 0xa1 };
	if (code == 32 || (code >= '0' && code <= '9') || strchr("!#%&()+,./:;<=>?[]_{|}", code)) return code;
	for (unsigned i = 0; i < sizeof pairs; i += 2)
		if (pairs[i] == code) return pairs[i + 1];
	return '?';
}

/* Widths of ASCII 32 to 126 in thousandths, as print/src/pdf.cpp has them. */
static const uint16_t helv_w[95] = {
	278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278, 556, 556, 556, 556, 556, 556, 556, 556,
	556, 556, 278, 278, 584, 584, 584, 556, 1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778,
	667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556, 333, 556, 556, 500, 556, 556, 278, 556,
	556, 222, 222, 500, 222, 833, 556, 556, 556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584
};
static const uint16_t times_w[95] = {
	250, 333, 408, 500, 500, 833, 778, 180, 333, 333, 500, 564, 250, 333, 250, 278, 500, 500, 500, 500, 500, 500, 500, 500,
	500, 500, 278, 278, 564, 564, 564, 444, 921, 722, 667, 667, 722, 611, 556, 722, 722, 333, 389, 722, 611, 889, 722, 722,
	556, 722, 667, 556, 611, 722, 722, 944, 722, 722, 611, 333, 278, 333, 469, 500, 333, 444, 500, 444, 500, 444, 333, 500,
	500, 278, 278, 500, 278, 778, 500, 500, 500, 500, 333, 389, 278, 500, 500, 722, 500, 500, 444, 480, 200, 480, 541
};

static int has(const PdfObj *name, const char *part)
{
	size_t n = strlen(part);
	for (const uint8_t *p = name->p; name->type == P_NAME && (size_t)(name->end - p) >= n; p++)
		if (!memcmp(p, part, n)) return 1;
	return 0;
}

static void add_range(Range **list, int *n, unsigned lo, unsigned hi, unsigned v)
{
	if (*n >= 8192 || lo > hi || hi > 0xffff) return;
	if (!(*n & 63)) {
		Range *r = realloc(*list, (*n + 64) * sizeof *r);
		if (!r) return;
		*list = r;
	}
	Range *r = &(*list)[(*n)++];
	r->lo = lo;
	r->hi = hi;
	r->uni = v;
}

static int find_range(const Range *list, int n, unsigned code, int step)
{
	for (int i = 0; i < n; i++)
		if (code >= list[i].lo && code <= list[i].hi) return list[i].uni + (step ? code - list[i].lo : 0);
	return -1;
}

static unsigned code_of(const PdfObj *o)
{
	uint8_t b[4];
	int n = pdf_string(o, b, 4);
	unsigned v = 0;
	for (int i = 0; i < n; i++) v = v << 8 | b[i];
	/* "fi" and "fl" written out are the ligatures MacRoman has. */
	if (n == 4 && b[0] == 0 && b[1] == 'f' && b[2] == 0 && (b[3] == 'i' || b[3] == 'l')) return b[3] == 'i' ? 0xfb01 : 0xfb02;
	return n > 2 ? v >> ((n - 2) * 8) : v;
}

/* The map from codes to Unicode that a font carries for copying text. */
static void to_unicode(Ctx *c, const PdfObj *stream, Font *f)
{
	size_t n;
	uint8_t *buf = pdf_stream_all(c->pdf, stream, &n, 256 << 10);
	if (!buf) return;
	PdfObj a, b, v, t;
	int mode = 0;
	for (const uint8_t *p = buf, *end = buf + n; (p = pdf_token(p, end, &a));) {
		if (a.type == P_OP) {
			mode = pdf_is(&a, "beginbfchar") ? 1 : pdf_is(&a, "beginbfrange") ? 2 : 0;
			continue;
		}
		if (!mode || a.type != P_HEX) continue;
		if (!(p = pdf_token(p, end, &b))) break;
		if (mode == 1) {
			add_range(&f->tu, &f->ntu, code_of(&a), code_of(&a), code_of(&b));
			continue;
		}
		if (!(p = pdf_token(p, end, &v))) break;
		unsigned lo = code_of(&a), hi = code_of(&b);
		if (v.type == P_ARRAY) {
			for (const uint8_t *at = v.p; lo <= hi && pdf_next(c->pdf, &v, &at, &t); lo++) add_range(&f->tu, &f->ntu, lo, lo, code_of(&t));
		} else
			add_range(&f->tu, &f->ntu, lo, hi, code_of(&v));
	}
	free(buf);
}

static void free_font(Font *f)
{
	free(f->cw);
	free(f->tu);
	memset(f, 0, sizeof *f);
}

static Font *load_font(Ctx *c, const PdfObj *res, const PdfObj *name)
{
	PdfObj fonts, raw, fd, v, t, base;
	char key[64];
	size_t len = name->end - name->p;
	if (name->type != P_NAME || len >= sizeof key || !pdf_get(c->pdf, res, "Font", &fonts)) return NULL;
	memcpy(key, name->p, len);
	key[len] = 0;
	if (!pdf_get_raw(&fonts, key, &raw)) return NULL;
	int id = raw.type == P_REF ? raw.num : -1;
	for (int i = 0; i < c->nfonts; i++)
		if (id >= 0 && c->fonts[i].key == id) return &c->fonts[i];
	fd = raw;
	pdf_resolve(c->pdf, &fd);
	if (fd.type != P_DICT) return NULL;
	Font *f = &c->fonts[c->nfonts < 12 ? c->nfonts++ : 11];
	free_font(f);
	f->key = id;
	f->known = 1;
	f->dw = 1000;
	memset(&base, 0, sizeof base);
	pdf_get(c->pdf, &fd, "BaseFont", &base);
	f->bold = has(&base, "Bold") || has(&base, "Black") || has(&base, "Heavy");
	int truetype = 0;
	if (pdf_get(c->pdf, &fd, "Subtype", &v)) {
		f->type0 = pdf_is(&v, "Type0");
		f->type3 = pdf_is(&v, "Type3");
		truetype = pdf_is(&v, "TrueType");
	}
	if (pdf_get(c->pdf, &fd, "ToUnicode", &v) && v.type == P_STREAM) to_unicode(c, &v, f);
	if (f->type0) {
		PdfObj desc, w;
		if (!f->ntu) f->known = 0;
		if (!pdf_get(c->pdf, &fd, "DescendantFonts", &v) || v.type != P_ARRAY) return f;
		const uint8_t *at = v.p;
		if (!pdf_next(c->pdf, &v, &at, &desc) || desc.type != P_DICT) return f;
		if (pdf_get(c->pdf, &desc, "DW", &t)) f->dw = pdf_int(&t);
		if (!pdf_get(c->pdf, &desc, "W", &w) || w.type != P_ARRAY) return f;
		/* c [w1 w2 ...] or first last w */
		for (at = w.p; pdf_next(c->pdf, &w, &at, &v);) {
			unsigned first = pdf_int(&v);
			if (!pdf_next(c->pdf, &w, &at, &t)) break;
			if (t.type == P_ARRAY) {
				PdfObj one;
				for (const uint8_t *k = t.p; pdf_next(c->pdf, &t, &k, &one); first++) add_range(&f->cw, &f->ncw, first, first, pdf_int(&one));
			} else {
				unsigned last = pdf_int(&t);
				if (!pdf_next(c->pdf, &w, &at, &v)) break;
				add_range(&f->cw, &f->ncw, first, last, pdf_int(&v));
			}
		}
		return f;
	}
	/* A font of one-byte codes: what each code is, and how wide. */
	int symbol = has(&base, "Symbol"), enc = truetype ? 1 : 0;	/* 0 standard, 1 Windows, 2 Mac */
	PdfObj e, diff;
	int have_enc = pdf_get(c->pdf, &fd, "Encoding", &e);
	memset(&diff, 0, sizeof diff);
	if (have_enc && e.type == P_DICT) {
		pdf_get(c->pdf, &e, "Differences", &diff);
		if (!pdf_get(c->pdf, &e, "BaseEncoding", &e)) e.type = P_NULL;
	}
	if (e.type == P_NAME && have_enc) enc = pdf_is(&e, "MacRomanEncoding") ? 2 : pdf_is(&e, "WinAnsiEncoding") ? 1 : enc;
	if (has(&base, "Dingbats") || (!have_enc && !f->ntu && truetype && has(&base, "+"))) f->known = 0;
	for (int i = 32; i < 256; i++) {
		if (symbol) f->mac[i] = symbol_char(i);
		else if (enc == 2) f->mac[i] = i;
		else if (enc == 1) f->mac[i] = doc_macroman(doc_cp1252(i));
		else f->mac[i] = i == 0x27 ? 0xd5 : i == 0x60 ? 0xd4 : i < 127 ? i : i >= 0xa0 && standard_high[i - 0xa0] ? doc_macroman(standard_high[i - 0xa0]) : 0;
	}
	if (diff.type == P_ARRAY) {
		int code = 0;
		for (const uint8_t *at = diff.p; pdf_next(c->pdf, &diff, &at, &v);) {
			if (v.type == P_INT) code = v.num;
			else if (v.type == P_NAME && code >= 0 && code < 256) f->mac[code++] = glyph_name(v.p, v.end - v.p);
		}
	}
	for (int i = 0; i < 256 && f->ntu; i++) {
		int u = find_range(f->tu, f->ntu, i, 1);
		if (u > 0) f->mac[i] = doc_macroman(u);
	}
	int first = pdf_get(c->pdf, &fd, "FirstChar", &v) ? pdf_int(&v) : 0, missing = 0;
	if (pdf_get(c->pdf, &fd, "FontDescriptor", &v) && pdf_get(c->pdf, &v, "MissingWidth", &t)) missing = pdf_int(&t);
	if (pdf_get(c->pdf, &fd, "Widths", &v) && v.type == P_ARRAY) {
		for (int i = 0; i < 256; i++) f->w[i] = missing;
		for (const uint8_t *at = v.p; first < 256 && pdf_next(c->pdf, &v, &at, &t); first++)
			if (first >= 0) f->w[first] = pdf_int(&t);
	} else {
		/* One of the fonts every reader is expected to have. */
		const uint16_t *tab = has(&base, "Helvetica") || has(&base, "Arial") ? helv_w : times_w;
		int mono = has(&base, "Courier");
		for (int i = 0; i < 256; i++) {
			int ch = doc_ascii(f->mac[i]);
			f->w[i] = mono ? 600 : ch >= 32 && ch < 127 ? tab[ch - 32] : tab['n' - 32];
		}
	}
	return f;
}

/* ---------------------------------------------------------------- text */

enum { WORD_STRIDE = 1024, WORD_ROWS = FONT_HEIGHT, EM_ROWS = 10 };

/* Draw the collected word, stretched into its place. */
static void flush_word(Ctx *c)
{
	GState *g = c->g;
	int n = c->nword;
	int64_t width = c->pen - c->word_x;
	c->nword = 0;
	if (!n || g->tr == 3 || g->tr == 7 || !g->font || width <= 0 || !g->tfs) return;
	/* The unit square over the word: from below the baseline to above
	 * the tall letters, in the font's rows. */
	Mat box = { clamp32(width), 0, 0, mul(g->tfs, 65536 * WORD_ROWS / EM_ROWS), c->word_x,
		    g->ts - mul(g->tfs, 65536 * (WORD_ROWS - FONT_ASCENT) / EM_ROWS) };
	Mat m = mat_mul(&box, &c->tm);
	m = mat_mul(&m, &g->ctm);
	Rgb col = g->tr == 1 ? g->stroke : g->fill;
	if (!g->font->known || g->font->type3) {
		/* Letters that cannot be told: a gray bar where the word is. */
		Pt quad[4];
		int32_t x[4] = { 0, 65536, 65536, 0 }, y[4] = { 26000, 26000, 46000, 46000 };
		uint8_t alpha = g->alpha;
		for (int i = 0; i < 4; i++) {
			int64_t px = (((int64_t)m.a * x[i] + (int64_t)m.c * y[i]) >> 16) + m.e, py = (((int64_t)m.b * x[i] + (int64_t)m.d * y[i]) >> 16) + m.f;
			quad[i].x = clamp32(px >> 8);
			quad[i].y = clamp32(py >> 8);
			quad[i].move = !i;
		}
		g->alpha = alpha / 2;
		fill(c, quad, 4, 0, col);
		g->alpha = alpha;
		return;
	}
	if (!c->bits && !(c->bits = malloc(WORD_STRIDE * WORD_ROWS))) return;
	if (!gfx_rom_fonts())
		for (int i = 0; i < n; i++) c->word[i] = doc_ascii(c->word[i]);
	int w = gfx_text_width_n(c->word, n, 0);
	if (w < 1) return;
	if (w > WORD_STRIDE - 2) w = WORD_STRIDE - 2;
	Surface s;
	surface_init(&s, c->bits, w + 1, WORD_ROWS, WORD_STRIDE);
	gfx_fill(&s, s.clip, C_WHITE);
	gfx_text_n(&s, 0, FONT_ASCENT, c->word, n, C_BLACK, 0);
	if (g->font->bold)
		for (int y = 0; y < WORD_ROWS; y++)
			for (int x = w; x > 0; x--)
				if (c->bits[y * WORD_STRIDE + x - 1] != C_WHITE) c->bits[y * WORD_STRIDE + x] = C_BLACK;
	Src src = { .bits = c->bits, .stride = WORD_STRIDE, .mask = 1, .col = col };
	draw_affine(c, &m, &src, w, WORD_ROWS);
}

static void show(Ctx *c, const PdfObj *str)
{
	GState *g = c->g;
	Font *f = g->font;
	uint8_t buf[512];
	int n = pdf_string(str, buf, sizeof buf);
	if (!f) return;
	for (int i = 0; i < n; i++) {
		int ch, w, space = 0;
		if (f->type0) {
			if (i + 1 >= n) break;
			unsigned code = buf[i] << 8 | buf[i + 1];
			i++;
			int u = find_range(f->tu, f->ntu, code, 1);
			ch = u > 0 ? doc_macroman(u) : f->known ? 0 : 'x';
			w = find_range(f->cw, f->ncw, code, 0);
			if (w < 0) w = f->dw;
		} else {
			ch = f->known ? f->mac[buf[i]] : buf[i] == 32 ? ' ' : 'x';
			w = f->w[buf[i]];
			space = buf[i] == 32;
		}
		int64_t adv = ((int64_t)w * g->tfs / 1000 + g->tc + (space ? g->tw : 0)) * g->tz >> 16;
		if (ch == ' ' || ch == 0xca || ch == '\t' || ch == '\n') flush_word(c);
		else if (ch) {
			/* A code with no character (an accent set on its own, a
			 * glyph without a name) leaves the word whole. */
			if (c->nword == sizeof c->word - 1) flush_word(c);
			if (!c->nword) c->word_x = c->pen;
			c->word[c->nword++] = ch;
		}
		c->pen += adv;
	}
}

/* The end of a string: move the text matrix along by what was shown. */
static void end_show(Ctx *c)
{
	flush_word(c);
	c->tm.e += (c->pen * c->tm.a) >> 16;
	c->tm.f += (c->pen * c->tm.b) >> 16;
	c->pen = 0;
}

static void text_move(Ctx *c, int32_t x, int32_t y)
{
	Mat t = { 65536, 0, 0, 65536, x, y };
	c->tlm = mat_mul(&t, &c->tlm);
	c->tm = c->tlm;
}

/* ---------------------------------------------------- content operators */

static void run(Ctx *c, const uint8_t *p, const uint8_t *end, const PdfObj *res);

static void push(Ctx *c)
{
	if (c->ngs < 23) {
		c->gs[c->ngs + 1] = c->gs[c->ngs];
		c->g = &c->gs[++c->ngs];
	}
}

static void pop(Ctx *c)
{
	if (c->ngs > 0) c->g = &c->gs[--c->ngs];
}

static Mat mat_of(const PdfObj *st)
{
	Mat m = { pdf_fix(&st[0]), pdf_fix(&st[1]), pdf_fix(&st[2]), pdf_fix(&st[3]), pdf_fix(&st[4]), pdf_fix(&st[5]) };
	return m;
}

static void form(Ctx *c, const PdfObj *xo, const PdfObj *res)
{
	PdfObj v, own, t;
	size_t n;
	if (c->depth >= 8) return;
	uint8_t *buf = pdf_stream_all(c->pdf, xo, &n, pdf_max_work(c->pdf));
	if (!buf) return;
	push(c);
	if (pdf_get(c->pdf, xo, "Matrix", &v) && v.type == P_ARRAY) {
		PdfObj st[6];
		int k = 0;
		for (const uint8_t *at = v.p; k < 6 && pdf_next(c->pdf, &v, &at, &t); k++) st[k] = t;
		if (k == 6) {
			Mat m = mat_of(st);
			c->g->ctm = mat_mul(&m, &c->g->ctm);
		}
	}
	if (pdf_get(c->pdf, xo, "BBox", &v) && v.type == P_ARRAY) {
		int32_t b[4];
		int k = 0;
		for (const uint8_t *at = v.p; k < 4 && pdf_next(c->pdf, &v, &at, &t); k++) b[k] = pdf_fix(&t);
		if (k == 4) {
			int save = c->npt;
			c->npt = 0;
			Pt box[4];
			Pt *keep = c->pt;
			int32_t x[4] = { b[0], b[2], b[2], b[0] }, y[4] = { b[1], b[1], b[3], b[3] };
			for (int i = 0; i < 4; i++) apply(&c->g->ctm, x[i], y[i], &box[i].x, &box[i].y);
			c->pt = box;
			c->npt = 4;
			c->g->clip = rect_isect(c->g->clip, path_box(c));
			c->pt = keep;
			c->npt = save;
		}
	}
	c->depth++;
	run(c, buf, buf + n, pdf_get(c->pdf, xo, "Resources", &own) ? &own : res);
	c->depth--;
	pop(c);
	free(buf);
}

/* BI ... ID data EI. Returns where the content goes on. */
static const uint8_t *inline_image(Ctx *c, const uint8_t *p, const uint8_t *end, const PdfObj *res)
{
	PdfObj img = { .type = P_DICT, .p = p }, t, v;
	const uint8_t *q = p;
	for (;;) {
		if (!(q = pdf_token(q, end, &t))) return end;
		if (pdf_is(&t, "ID")) {
			img.end = t.p;
			break;
		}
	}
	if (q < end) q++;	/* one blank after ID */
	img.data = q;
	/* Unpacked data has a known length; otherwise EI ends it. */
	const uint8_t *e = q;
	if (!get2(c, &img, "Filter", "F", &v)) {
		Space sp = { K_GRAY, 1 };
		int w = get2(c, &img, "Width", "W", &v) ? pdf_int(&v) : 0, h = get2(c, &img, "Height", "H", &v) ? pdf_int(&v) : 0;
		int bpc = get2(c, &img, "BitsPerComponent", "BPC", &v) ? pdf_int(&v) : 1;
		if (get2(c, &img, "ColorSpace", "CS", &v)) space_of(c, res, &v, &sp, 0);
		uint64_t len = ((uint64_t)(w > 0 ? w : 0) * sp.n * (bpc > 0 && bpc <= 16 ? bpc : 1) + 7) / 8 * (h > 0 ? h : 0);
		if (len < (uint64_t)(end - q)) e = q + len;
	}
	for (; end - e >= 2; e++)
		if (e[0] == 'E' && e[1] == 'I' && (e == q || e[-1] == '\n' || e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t' || e == img.data) &&
		    (end - e == 2 || e[2] == '\n' || e[2] == '\r' || e[2] == ' ' || e[2] == '\t'))
			break;
	if (end - e < 2) return end;
	img.data_end = e;
	draw_image(c, res, &img);
	return e + 2;
}

static void paint(Ctx *c, int fill_rule, int do_stroke)
{
	if (fill_rule) fill(c, c->pt, c->npt, fill_rule == 2, c->g->fill);
	if (do_stroke) stroke(c);
	if (c->pending_clip) c->g->clip = rect_isect(c->g->clip, path_box(c));
	c->pending_clip = 0;
	c->npt = 0;
}

static void run(Ctx *c, const uint8_t *p, const uint8_t *end, const PdfObj *res)
{
	PdfObj st[16], t, v, d;
	int n = 0;
	while ((p = pdf_token(p, end, &t))) {
		if (t.type != P_OP) {
			if (n == 16) memmove(st, st + 1, 15 * sizeof *st), n = 15;
			st[n++] = t;
			continue;
		}
		if (++c->ops > 4000000) return;
		GState *g = c->g;
		size_t len = t.end - t.p;
		char op[4] = { len > 0 ? t.p[0] : 0, len > 1 ? t.p[1] : 0, len > 2 ? t.p[2] : 0, 0 };
		int32_t x, y, x2, y2, x3, y3;
#define OP(s) (!strcmp(op, s) && len == sizeof s - 1)
#define NUM(i) pdf_fix(&st[i])
		if (OP("m") && n >= 2) {
			apply(&g->ctm, NUM(n - 2), NUM(n - 1), &x, &y);
			add_pt(c, x, y, 1);
		} else if (OP("l") && n >= 2) {
			apply(&g->ctm, NUM(n - 2), NUM(n - 1), &x, &y);
			add_pt(c, x, y, !c->npt);
		} else if ((OP("c") && n >= 6) || ((OP("v") || OP("y")) && n >= 4)) {
			if (!c->npt) add_pt(c, 0, 0, 1);
			apply(&g->ctm, NUM(n - 2), NUM(n - 1), &x3, &y3);
			if (op[0] == 'c') {
				apply(&g->ctm, NUM(n - 6), NUM(n - 5), &x, &y);
				apply(&g->ctm, NUM(n - 4), NUM(n - 3), &x2, &y2);
			} else if (op[0] == 'v') {
				x = c->cx, y = c->cy;
				apply(&g->ctm, NUM(n - 4), NUM(n - 3), &x2, &y2);
			} else {
				apply(&g->ctm, NUM(n - 4), NUM(n - 3), &x, &y);
				x2 = x3, y2 = y3;
			}
			curve(c, x, y, x2, y2, x3, y3);
		} else if (OP("h")) {
			if (c->npt) add_pt(c, c->sx, c->sy, 0);
		} else if (OP("re") && n >= 4) {
			int32_t rx = NUM(n - 4), ry = NUM(n - 3), rw = NUM(n - 2), rh = NUM(n - 1);
			apply(&g->ctm, rx, ry, &x, &y);
			add_pt(c, x, y, 1);
			apply(&g->ctm, rx + rw, ry, &x2, &y2);
			add_pt(c, x2, y2, 0);
			apply(&g->ctm, rx + rw, ry + rh, &x2, &y2);
			add_pt(c, x2, y2, 0);
			apply(&g->ctm, rx, ry + rh, &x2, &y2);
			add_pt(c, x2, y2, 0);
			add_pt(c, x, y, 0);
		} else if (OP("f") || OP("F")) paint(c, 1, 0);
		else if (OP("f*")) paint(c, 2, 0);
		else if (OP("S")) paint(c, 0, 1);
		else if (OP("s")) {
			if (c->npt) add_pt(c, c->sx, c->sy, 0);
			paint(c, 0, 1);
		} else if (OP("B")) paint(c, 1, 1);
		else if (OP("B*")) paint(c, 2, 1);
		else if (OP("b") || OP("b*")) {
			if (c->npt) add_pt(c, c->sx, c->sy, 0);
			paint(c, op[1] ? 2 : 1, 1);
		} else if (OP("n")) paint(c, 0, 0);
		else if (OP("W") || OP("W*")) c->pending_clip = 1;
		else if (OP("q")) push(c);
		else if (OP("Q")) pop(c);
		else if (OP("cm") && n >= 6) {
			Mat m = mat_of(st + n - 6);
			g->ctm = mat_mul(&m, &g->ctm);
		} else if (OP("w") && n >= 1) g->lw = NUM(n - 1);
		else if (OP("g") && n >= 1) g->fill = colour_of(st + n - 1, 1, CS_PLAIN), g->fill_cs = CS_PLAIN;
		else if (OP("G") && n >= 1) g->stroke = colour_of(st + n - 1, 1, CS_PLAIN), g->stroke_cs = CS_PLAIN;
		else if (OP("rg") && n >= 3) g->fill = colour_of(st + n - 3, 3, CS_PLAIN), g->fill_cs = CS_PLAIN;
		else if (OP("RG") && n >= 3) g->stroke = colour_of(st + n - 3, 3, CS_PLAIN), g->stroke_cs = CS_PLAIN;
		else if (OP("k") && n >= 4) g->fill = colour_of(st + n - 4, 4, CS_PLAIN), g->fill_cs = CS_PLAIN;
		else if (OP("K") && n >= 4) g->stroke = colour_of(st + n - 4, 4, CS_PLAIN), g->stroke_cs = CS_PLAIN;
		else if (OP("cs") && n >= 1) g->fill_cs = paint_space(c, res, &st[n - 1]), g->fill = rgb(0, 0, 0);
		else if (OP("CS") && n >= 1) g->stroke_cs = paint_space(c, res, &st[n - 1]), g->stroke = rgb(0, 0, 0);
		else if (OP("sc") || OP("scn")) g->fill = colour_of(st, n, g->fill_cs);
		else if (OP("SC") || OP("SCN")) g->stroke = colour_of(st, n, g->stroke_cs);
		else if (OP("gs") && n >= 1 && st[n - 1].type == P_NAME && pdf_get(c->pdf, res, "ExtGState", &d)) {
			char key[64];
			size_t k = st[n - 1].end - st[n - 1].p;
			if (k < sizeof key) {
				memcpy(key, st[n - 1].p, k);
				key[k] = 0;
				if (pdf_get(c->pdf, &d, key, &v) && pdf_get(c->pdf, &v, "ca", &d)) g->alpha = unit(&d);
			}
		} else if (OP("sh")) c->skipped++;
		else if (OP("Do") && n >= 1 && st[n - 1].type == P_NAME && pdf_get(c->pdf, res, "XObject", &d)) {
			char key[64];
			size_t k = st[n - 1].end - st[n - 1].p;
			if (k < sizeof key) {
				memcpy(key, st[n - 1].p, k);
				key[k] = 0;
				if (pdf_get(c->pdf, &d, key, &v) && v.type == P_STREAM && pdf_get(c->pdf, &v, "Subtype", &d)) {
					if (pdf_is(&d, "Image")) draw_image(c, res, &v);
					else if (pdf_is(&d, "Form")) form(c, &v, res);
				}
			}
		} else if (OP("BI")) p = inline_image(c, p, end, res);
		else if (OP("BT")) {
			Mat id = { 65536, 0, 0, 65536, 0, 0 };
			c->tm = c->tlm = id;
			c->pen = 0;
		} else if (OP("Tf") && n >= 2) {
			g->font = load_font(c, res, &st[n - 2]);
			g->tfs = NUM(n - 1);
		} else if (OP("Td") && n >= 2) text_move(c, NUM(n - 2), NUM(n - 1));
		else if (OP("TD") && n >= 2) {
			g->tl = -NUM(n - 1);
			text_move(c, NUM(n - 2), NUM(n - 1));
		} else if (OP("Tm") && n >= 6) c->tm = c->tlm = mat_of(st + n - 6);
		else if (OP("T*")) text_move(c, 0, -g->tl);
		else if (OP("Tc") && n >= 1) g->tc = NUM(n - 1);
		else if (OP("Tw") && n >= 1) g->tw = NUM(n - 1);
		else if (OP("Tz") && n >= 1) g->tz = NUM(n - 1) / 100;
		else if (OP("TL") && n >= 1) g->tl = NUM(n - 1);
		else if (OP("Ts") && n >= 1) g->ts = NUM(n - 1);
		else if (OP("Tr") && n >= 1) g->tr = pdf_int(&st[n - 1]);
		else if (OP("Tj") && n >= 1) {
			show(c, &st[n - 1]);
			end_show(c);
		} else if ((OP("'") && n >= 1) || (OP("\"") && n >= 3)) {
			if (op[0] == '"') {
				g->tw = NUM(n - 3);
				g->tc = NUM(n - 2);
			}
			text_move(c, 0, -g->tl);
			show(c, &st[n - 1]);
			end_show(c);
		} else if (OP("TJ") && n >= 1 && st[n - 1].type == P_ARRAY) {
			const uint8_t *at = st[n - 1].p;
			while ((at = pdf_token(at, st[n - 1].end, &v))) {
				if (v.type == P_STR || v.type == P_HEX) show(c, &v);
				else if (v.type == P_INT || v.type == P_REAL) {
					/* A large step back or forth parts words; a small
					 * one is spacing between letters. */
					int64_t move = -(((int64_t)pdf_fix(&v) / 1000 * g->tfs >> 16) * g->tz >> 16);
					if (pdf_fix(&v) < -200 * 65536 || pdf_fix(&v) > 200 * 65536) {
						flush_word(c);
						c->pen += move;
						c->word_x = c->pen;
					} else
						c->pen += move;
				}
			}
			end_show(c);
		}
		n = 0;
	}
}

/* ---------------------------------------------------------------- pages */

int pdf_render(Pdf *pdf, int page, int w, int h, int gray, Pic *out, const char **err, int *skipped)
{
	PdfObj dict, res, contents, t;
	int32_t box[4];
	int rotate;
	memset(out, 0, sizeof *out);
	*err = "The page cannot be shown.";
	if (w < 1 || h < 1 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE || pdf_page(pdf, page, &dict, &res, box, &rotate)) return -1;
	Ctx *c = calloc(1, sizeof *c);
	size_t bytes = (size_t)w * h * (gray ? 1 : 2);
	*err = "There is not enough memory to show the page.";
	if (!c || !(out->px = malloc(bytes)) || !(c->cov = calloc(w + 2, sizeof *c->cov))) {
		free(c);
		free(out->px);
		out->px = NULL;
		return -1;
	}
	memset(out->px, 0xff, bytes);
	out->w = out->full_w = w;
	out->h = out->full_h = h;
	out->gray = gray;
	c->pdf = pdf;
	c->pic = out;
	c->g = &c->gs[0];
	GState *g = c->g;
	/* Page units to pixels: the box fills the picture, y runs down, and
	 * the page is turned as it asks. */
	int64_t bw = box[2] - box[0], bh = box[3] - box[1];
	int side = rotate % 180 != 0;
	int32_t sx = clamp32(((int64_t)w << 32) / (side ? bh : bw)), sy = clamp32(((int64_t)h << 32) / (side ? bw : bh));
	Mat m = { 0, 0, 0, 0, 0, 0 };
	if (rotate == 0) m.a = sx, m.d = -sy, m.e = -(((int64_t)box[0] * sx) >> 16), m.f = ((int64_t)box[3] * sy) >> 16;
	else if (rotate == 90) m.b = sy, m.c = sx, m.e = -(((int64_t)box[1] * sx) >> 16), m.f = -(((int64_t)box[0] * sy) >> 16);
	else if (rotate == 180) m.a = -sx, m.d = sy, m.e = ((int64_t)box[2] * sx) >> 16, m.f = -(((int64_t)box[1] * sy) >> 16);
	else m.b = -sy, m.c = -sx, m.e = ((int64_t)box[3] * sx) >> 16, m.f = ((int64_t)box[2] * sy) >> 16;
	g->ctm = m;
	g->clip = rect_make(0, 0, w, h);
	g->lw = 65536;
	g->tz = 65536;
	g->alpha = 255;
	uint8_t *buf = NULL;
	size_t n = 0, max = pdf_max_work(pdf);
	if (pdf_get(pdf, &dict, "Contents", &contents)) {
		if (contents.type == P_STREAM) buf = pdf_stream_all(pdf, &contents, &n, max);
		else if (contents.type == P_ARRAY)
			for (const uint8_t *at = contents.p; pdf_next(pdf, &contents, &at, &t);) {
				/* The parts are one program, a blank between them. */
				size_t part = 0;
				uint8_t *one = t.type == P_STREAM && n < max ? pdf_stream_all(pdf, &t, &part, max - n) : NULL;
				uint8_t *all = one ? realloc(buf, n + part + 1) : NULL;
				if (all) {
					memcpy(all + n, one, part);
					all[n + part] = '\n';
					n += part + 1;
					buf = all;
				}
				free(one);
			}
	}
	if (buf) run(c, buf, buf + n, &res);
	free(buf);
	if (skipped) *skipped = c->skipped;
	for (int i = 0; i < c->nfonts; i++) free_font(&c->fonts[i]);
	free(c->pt);
	free(c->edge);
	free(c->active);
	free(c->cov);
	free(c->bits);
	free(c);
	*err = NULL;
	return 0;
}
