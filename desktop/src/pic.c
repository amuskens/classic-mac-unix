/*
 * pic.c - storing, reducing and drawing pictures (pic.h).
 */
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "pic.h"

/* ------------------------------------------------------------- storing */

static int ceil_div(int a, int b) { return (a + b - 1) / b; }

void pic_fit(int w, int h, int aw, int ah, int *dw, int *dh)
{
	long long tw = w, th = h;
	if (tw > aw) { th = th * aw / tw; tw = aw; }
	if (th > ah) { tw = tw * ah / th; th = ah; }
	*dw = tw < 1 ? 1 : (int)tw;
	*dh = th < 1 ? 1 : (int)th;
}

int pic_size(PicSink *s, int w, int h)
{
	s->pic.full_w = w;
	s->pic.full_h = h;
	return s->probe;
}

int pic_begin(PicSink *s, int w, int h, int gray, int dct)
{
	Pic *p = &s->pic;
	if (s->probe) {
		if (w > 0 && h > 0 && w <= PIC_MAX_SIDE && h <= PIC_MAX_SIDE) pic_size(s, w, h);
		p->gray = gray;
		return 0;
	}
	if (p->px || w < 1 || h < 1 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE) {
		if (!s->err) s->err = "The picture's size is not valid.";
		return 0;
	}
	int bytes = gray ? 1 : 2, n = 1, d = 1;
	long max = s->max_bytes > 64 ? s->max_bytes : 64;
	/* Far larger than the place it is shown in: keep only what shows. */
	if (s->want_w > 0 && s->want_h > 0) {
		int fw, fh;
		pic_fit(w, h, s->want_w, s->want_h, &fw, &fh);
		n = w / fw < h / fh ? w / fw : h / fh;
		if (n < 1) n = 1;
	}
	while ((long long)ceil_div(w, n) * ceil_div(h, n) * bytes > max) n++;
	if (dct) {
		d = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
		n = 1;
		while ((long long)ceil_div(ceil_div(w, d), n) * ceil_div(ceil_div(h, d), n) * bytes > max) n++;
	}
	s->in_w = ceil_div(w, d);
	s->in_h = ceil_div(h, d);
	s->n = n;
	s->row = -1;
	s->rows = s->got = 0;
	p->full_w = w;
	p->full_h = h;
	p->gray = gray;
	p->w = ceil_div(s->in_w, n);
	p->h = ceil_div(s->in_h, n);
	size_t size = (size_t)p->w * p->h * bytes;
	p->px = malloc(size);
	s->acc = n > 1 ? malloc((size_t)p->w * (gray ? 1 : 3) * sizeof *s->acc) : NULL;
	if (!p->px || (n > 1 && !s->acc)) {
		free(p->px);
		free(s->acc);
		p->px = NULL;
		s->acc = NULL;
		s->err = "There is not enough memory to show the picture.";
		return 0;
	}
	memset(p->px, 0xff, size);	/* rows that never arrive stay white */
	return d;
}

static inline uint16_t rgb565(unsigned r, unsigned g, unsigned b)
{
	return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3;
}

static void flush(PicSink *s)
{
	Pic *p = &s->pic;
	if (s->row < 0 || !s->rows || s->row >= p->h) return;
	int n = s->n, full = s->in_w / n, rest = s->in_w - full * n;
	const uint32_t *a = s->acc;
	if (p->gray) {
		uint8_t *o = p->px + (size_t)s->row * p->w;
		for (int x = 0; x < p->w; x++) o[x] = a[x] / (unsigned)(s->rows * (x < full ? n : rest));
	} else {
		uint16_t *o = (uint16_t *)p->px + (size_t)s->row * p->w;
		for (int x = 0; x < p->w; x++, a += 3) {
			unsigned c = s->rows * (x < full ? n : rest);
			o[x] = rgb565(a[0] / c, a[1] / c, a[2] / c);
		}
	}
}

void pic_row(PicSink *s, int y, const uint8_t *row)
{
	Pic *p = &s->pic;
	if (!p->px || y < 0 || y >= s->in_h) return;
	int n = s->n;
	s->got++;
	if (n == 1) {
		if (p->gray) memcpy(p->px + (size_t)y * p->w, row, p->w);
		else {
			uint16_t *o = (uint16_t *)p->px + (size_t)y * p->w;
			for (int x = 0; x < p->w; x++, row += 3) o[x] = rgb565(row[0], row[1], row[2]);
		}
		return;
	}
	int ch = p->gray ? 1 : 3;
	if (y / n != s->row) {
		flush(s);
		s->row = y / n;
		s->rows = 0;
		memset(s->acc, 0, (size_t)p->w * ch * sizeof *s->acc);
	}
	uint32_t *a = s->acc;
	for (int x = 0; x < s->in_w; x += n, a += ch) {
		int k = s->in_w - x < n ? s->in_w - x : n;
		if (p->gray) {
			unsigned sum = 0;
			while (k--) sum += *row++;
			a[0] += sum;
		} else {
			unsigned r = 0, g = 0, b = 0;
			for (; k--; row += 3) { r += row[0]; g += row[1]; b += row[2]; }
			a[0] += r;
			a[1] += g;
			a[2] += b;
		}
	}
	s->rows++;
}

void pic_end(PicSink *s)
{
	if (s->pic.px && s->n > 1) flush(s);
	free(s->acc);
	s->acc = NULL;
}

void pic_free(Pic *p)
{
	free(p->px);
	p->px = NULL;
}

int pic_reduce(const Pic *p, int k, Pic *out)
{
	*out = *p;
	out->w = ceil_div(p->w, k);
	out->h = ceil_div(p->h, k);
	out->px = malloc((size_t)out->w * out->h * (p->gray ? 1 : 2));
	if (!out->px) return -1;
	for (int y = 0; y < out->h; y++) {
		int y1 = y * k + k > p->h ? p->h : y * k + k;
		for (int x = 0; x < out->w; x++) {
			int x1 = x * k + k > p->w ? p->w : x * k + k;
			unsigned r = 0, g = 0, b = 0, c = (x1 - x * k) * (y1 - y * k);
			for (int sy = y * k; sy < y1; sy++) {
				if (p->gray) {
					const uint8_t *q = p->px + (size_t)sy * p->w;
					for (int sx = x * k; sx < x1; sx++) g += q[sx];
				} else {
					const uint16_t *q = (const uint16_t *)p->px + (size_t)sy * p->w;
					for (int sx = x * k; sx < x1; sx++) {
						r += q[sx] >> 11;
						g += q[sx] >> 5 & 63;
						b += q[sx] & 31;
					}
				}
			}
			if (p->gray) out->px[(size_t)y * out->w + x] = g / c;
			else ((uint16_t *)out->px)[(size_t)y * out->w + x] = (r / c) << 11 | (g / c) << 5 | b / c;
		}
	}
	return 0;
}

/* ------------------------------------------------------------- drawing */

/*
 * The desktop palette has a 6x6x6 colour cube and sixteen grays. Colour
 * pictures are dithered to the cube and gray ones to the grays with an
 * 8x8 ordered matrix that is fixed to the picture, so a scrolled window
 * can move the pixels it has and draw only the new strip. A gray or
 * black-and-white screen gets grays only: the server turns those into
 * what the screen has (four grays keep four levels here).
 */
static uint8_t bayer[64];
static uint8_t lut_y[64][256], lut_r[64][32], lut_g[64][64], lut_b[64][32], cube[216];
static uint16_t luma_r[32], luma_g[64], luma_b[32];
static int lut_for = -1;

static int level(int v, int levels, int t)
{
	int s = v * (levels - 1), q = s / 255, f = s % 255;
	return q + (f * 128 > (2 * t + 1) * 255);
}

static void build_luts(void)
{
	int bits = gfx_screen_bits, grays = bits == 2 ? 4 : 16;
	int key = bits << 1 | (gfx_screen_gray != 0);
	if (lut_for == key) return;
	lut_for = key;
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++) {
			int v = 0;
			for (int b = 0; b < 3; b++) {
				int xb = x >> b & 1, yb = y >> b & 1;
				v = v << 2 | (xb ^ yb) << 1 | yb;
			}
			bayer[y * 8 + x] = v;
		}
	uint8_t gray[16];
	for (int k = 0; k < grays; k++) {
		int v = k * 255 / (grays - 1);
		gray[k] = palette_nearest(v, v, v);
	}
	for (int t = 0; t < 64; t++) {
		for (int v = 0; v < 256; v++) lut_y[t][v] = gray[level(v, grays, t)];
		for (int v = 0; v < 32; v++) {
			int l = level(v << 3 | v >> 2, 6, t);
			lut_r[t][v] = l * 36;
			lut_b[t][v] = l;
		}
		for (int v = 0; v < 64; v++) lut_g[t][v] = level(v << 2 | v >> 4, 6, t) * 6;
	}
	for (int k = 0; k < 216; k++) cube[k] = k ? 215 - k : 255;
	cube[215] = 0;
	for (int v = 0; v < 32; v++) {
		luma_r[v] = 77 * (v << 3 | v >> 2);
		luma_b[v] = 29 * (v << 3 | v >> 2);
	}
	for (int v = 0; v < 64; v++) luma_g[v] = 150 * (v << 2 | v >> 4);
}

void pic_draw(Surface *s, const Pic *p, int ox, int oy, int dw, int dh, int turn, Rect clip)
{
	if (!p->px || dw < 1 || dh < 1) return;
	Rect r = rect_isect(rect_isect(clip, s->clip), rect_make(ox, oy, dw, dh));
	if (rect_empty(r)) return;
	build_luts();
	turn &= 3;
	int cols = r.x1 - r.x0;
	/* Even turns: a window row reads along a picture row. Odd turns: it
	 * reads down a picture column. col[] holds the step along the row. */
	int32_t *col = malloc(cols * sizeof *col);
	if (!col) return;
	for (int i = 0; i < cols; i++) {
		long long u = r.x0 - ox + i;
		if (turn == 0) col[i] = u * p->w / dw;
		else if (turn == 2) col[i] = (dw - 1 - u) * p->w / dw;
		else if (turn == 1) col[i] = (int32_t)((dw - 1 - u) * p->h / dw) * p->w;
		else col[i] = (int32_t)(u * p->h / dw) * p->w;
	}
	int gray_out = p->gray || gfx_screen_gray || gfx_screen_bits < 4;
	for (int y = r.y0; y < r.y1; y++) {
		long long v = y - oy;
		size_t base;
		if (turn == 0) base = (size_t)(v * p->h / dh) * p->w;
		else if (turn == 2) base = (size_t)((dh - 1 - v) * p->h / dh) * p->w;
		else if (turn == 1) base = v * p->w / dh;
		else base = (dh - 1 - v) * p->w / dh;
		uint8_t *dst = s->pix + (size_t)y * s->stride + r.x0;
		const uint8_t *th = bayer + ((int)v & 7) * 8;
		int u = r.x0 - ox;
		if (p->gray) {
			const uint8_t *src = p->px + base;
			for (int i = 0; i < cols; i++) dst[i] = lut_y[th[(u + i) & 7]][src[col[i]]];
		} else if (gray_out) {
			const uint16_t *src = (const uint16_t *)p->px + base;
			for (int i = 0; i < cols; i++) {
				unsigned c = src[col[i]];
				dst[i] = lut_y[th[(u + i) & 7]][(luma_r[c >> 11] + luma_g[c >> 5 & 63] + luma_b[c & 31]) >> 8];
			}
		} else {
			const uint16_t *src = (const uint16_t *)p->px + base;
			for (int i = 0; i < cols; i++) {
				unsigned c = src[col[i]], t = th[(u + i) & 7];
				dst[i] = cube[lut_r[t][c >> 11] + lut_g[t][c >> 5 & 63] + lut_b[t][c & 31]];
			}
		}
	}
	free(col);
}

/* ------------------------------------------------------------ dispatch */

static int has_ext(const char *name, const char *list)
{
	const char *e = name ? strrchr(name, '.') : NULL;
	if (!e || !e[1]) return 0;
	size_t n = strlen(++e);
	for (const char *p = list; *p; p += strlen(p) + 1)
		if (strlen(p) == n && !strcasecmp(p, e)) return 1;
	return 0;
}

int pic_sniff(const uint8_t *d, size_t n, const char *name, const char *mactype)
{
	if (n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return PIC_PNG;
	if (n >= 3 && d[0] == 0xff && d[1] == 0xd8 && d[2] == 0xff) return PIC_JPEG;
	if (n >= 6 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6))) return PIC_GIF;
	if (n >= 4 && (!memcmp(d, "II*\0", 4) || !memcmp(d, "MM\0*", 4))) return PIC_TIFF;
	if (n >= 26 && d[0] == 'B' && d[1] == 'M') {
		uint32_t h = pic_le32(d + 14);
		if (h == 12 || h == 40 || h == 52 || h == 56 || h == 64 || h == 108 || h == 124) return PIC_BMP;
	}
	if (n >= 3 && d[0] == 'P' && d[1] >= '1' && d[1] <= '6' && (d[2] == ' ' || d[2] == '\n' || d[2] == '\r' || d[2] == '\t'))
		return PIC_PNM;
	/* A picture file: 512 bytes for the application, the size and frame,
	 * then the version opcode. */
	if (n >= 526 && ((d[522] == 0 && d[523] == 0x11 && d[524] == 2 && d[525] == 0xff) ||
			 (d[522] == 0x11 && d[523] == 1)))
		return PIC_PICT;
	if (mactype && !memcmp(mactype, "PICT", 4) && n > 522) return PIC_PICT;
	if (n > 512 && ((mactype && !memcmp(mactype, "PNTG", 4)) || has_ext(name, "pntg\0mac\0pnt\0"))) return PIC_PAINT;
	return PIC_NONE;
}

const char *pic_kind_name(int kind)
{
	static const char *const names[PIC_KINDS] = { "", "PNG picture", "JPEG picture", "GIF picture", "BMP picture",
						       "Portable pixmap", "TIFF picture", "PICT picture",
						       "MacPaint picture" };
	return kind > 0 && kind < PIC_KINDS ? names[kind] : "";
}

int pic_decode(int kind, const uint8_t *d, size_t n, int page, PicSink *s)
{
	int rc = -1;
	s->pic = (Pic){0};
	s->err = NULL;
	s->partial = 0;
	s->pages = 1;
	s->acc = NULL;
	s->got = 0;
	switch (kind) {
	case PIC_PNG: rc = png_decode(d, n, s); break;
	case PIC_JPEG: rc = jpeg_decode(d, n, s); break;
	case PIC_GIF: rc = gif_decode(d, n, s); break;
	case PIC_BMP: rc = bmp_decode(d, n, s); break;
	case PIC_PNM: rc = pnm_decode(d, n, s); break;
	case PIC_TIFF: rc = tiff_decode(d, n, page, s); break;
	case PIC_PICT: rc = pict_decode(d, n, s); break;
	case PIC_PAINT: rc = paint_decode(d, n, s); break;
	}
	if (s->probe) return s->pic.full_w > 0 ? 0 : -1;
	pic_end(s);
	if (rc && s->pic.px && s->got) {
		/* Show what there is of a damaged file. */
		s->partial = 1;
		return 0;
	}
	if (rc) {
		pic_free(&s->pic);
		if (!s->err) s->err = "The picture is damaged or of a kind Preview cannot show.";
	}
	return rc;
}
