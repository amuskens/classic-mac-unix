/*
 * gfx.c - 8-bit indexed drawing, regions, palette, Desk Sans text.
 */
#include <string.h>
#include "gfx.h"
#include "font_data.h"

/* ------------------------------------------------------------ palette */

/*
 * The shared desktop palette is the usual algorithmic 8-bit layout that
 * classic Mac OS also uses as its default colour table: a 6x6x6 colour cube
 * (levels FF CC 99 66 33 00, white first) without black, then ten-step ramps
 * of red, green, blue and gray for the levels between, and black last.
 * Because a Mac in a window starts with exactly this table, its pixels can be
 * shown without any translation in the common case (docs/desktop.md).
 */
uint8_t desk_palette[256][3];
uint8_t C_WHITE, C_BLACK, C_GRAY1, C_GRAY2, C_GRAY3, C_GRAY4, C_GRAY5,
	C_DESK_BG, C_DESK_FG, C_TITLE_BG, C_TITLE_LINE, C_HILITE, C_BLUE, C_RED,
	C_FACE1, C_FACE2, C_FACE3, C_BAR;

void palette_init(void)
{
	static const uint8_t cube[6] = { 0xff, 0xcc, 0x99, 0x66, 0x33, 0x00 };
	static const uint8_t ramp[10] = { 0xee, 0xdd, 0xbb, 0xaa, 0x88, 0x77, 0x55, 0x44, 0x22, 0x11 };
	int i = 0;
	for (int r = 0; r < 6; r++)
		for (int g = 0; g < 6; g++)
			for (int b = 0; b < 6; b++) {
				if (r == 5 && g == 5 && b == 5)
					continue;
				desk_palette[i][0] = cube[r];
				desk_palette[i][1] = cube[g];
				desk_palette[i][2] = cube[b];
				i++;
			}
	for (int c = 0; c < 4; c++)
		for (int k = 0; k < 10; k++, i++) {
			uint8_t v = ramp[k];
			desk_palette[i][0] = (c == 0 || c == 3) ? v : 0;
			desk_palette[i][1] = (c == 1 || c == 3) ? v : 0;
			desk_palette[i][2] = (c == 2 || c == 3) ? v : 0;
		}
	desk_palette[255][0] = desk_palette[255][1] = desk_palette[255][2] = 0;

	C_WHITE = 0;
	C_BLACK = 255;
	C_GRAY1 = palette_nearest(0xee, 0xee, 0xee);
	C_GRAY2 = palette_nearest(0xdd, 0xdd, 0xdd);
	C_GRAY3 = palette_nearest(0xaa, 0xaa, 0xaa);
	C_GRAY4 = palette_nearest(0x77, 0x77, 0x77);
	C_GRAY5 = palette_nearest(0x55, 0x55, 0x55);
	C_DESK_BG = palette_nearest(0x66, 0x66, 0x99);
	C_DESK_FG = palette_nearest(0x99, 0x99, 0xcc);
	C_TITLE_BG = palette_nearest(0xee, 0xee, 0xee);
	C_TITLE_LINE = palette_nearest(0x88, 0x88, 0x88);
	C_HILITE = palette_nearest(0x33, 0x33, 0x66);
	C_BLUE = palette_nearest(0x33, 0x66, 0x99);
	C_RED = palette_nearest(0xcc, 0x33, 0x33);
	C_FACE1 = palette_nearest(0xff, 0xcc, 0x66);
	C_FACE2 = palette_nearest(0x66, 0x99, 0xcc);
	C_FACE3 = palette_nearest(0x33, 0x66, 0x99);
	C_BAR = palette_nearest(0x66, 0x66, 0xcc);
}

int palette_nearest(int r, int g, int b)
{
	int best = 0, bestd = 1 << 30;
	for (int i = 0; i < 256; i++) {
		int dr = r - desk_palette[i][0], dg = g - desk_palette[i][1], db = b - desk_palette[i][2];
		int d = 3 * dr * dr + 4 * dg * dg + 2 * db * db;
		if (d < bestd) { bestd = d; best = i; if (!d) break; }
	}
	return best;
}

/* ------------------------------------------------------------- regions */

void region_set(Region *g, Rect r)
{
	g->n = 0;
	g->overflow = 0;
	if (!rect_empty(r))
		g->r[g->n++] = r;
}

void region_subtract(Region *g, Rect s)
{
	Rect out[REGION_MAX];
	int n = 0;
	if (rect_empty(s))
		return;
	for (int i = 0; i < g->n; i++) {
		Rect a = g->r[i];
		Rect x = rect_isect(a, s);
		if (rect_empty(x)) {
			if (n < REGION_MAX) out[n++] = a; else g->overflow = 1;
			continue;
		}
		/* up to four pieces: above, below, left, right of the hole */
		Rect p[4] = {
			{ a.x0, a.y0, a.x1, x.y0 },
			{ a.x0, x.y1, a.x1, a.y1 },
			{ a.x0, x.y0, x.x0, x.y1 },
			{ x.x1, x.y0, a.x1, x.y1 },
		};
		for (int k = 0; k < 4; k++)
			if (!rect_empty(p[k])) {
				if (n < REGION_MAX) out[n++] = p[k]; else g->overflow = 1;
			}
	}
	memcpy(g->r, out, n * sizeof(Rect));
	g->n = n;
}

/* ------------------------------------------------------------- drawing */

void surface_init(Surface *s, uint8_t *pix, int w, int h, int stride)
{
	s->pix = pix;
	s->w = w;
	s->h = h;
	s->stride = stride;
	s->clip = rect_make(0, 0, w, h);
}

void gfx_set_clip(Surface *s, Rect r)
{
	s->clip = rect_isect(r, rect_make(0, 0, s->w, s->h));
}

void gfx_fill(Surface *s, Rect r, uint8_t c)
{
	r = rect_isect(r, s->clip);
	if (rect_empty(r))
		return;
	uint8_t *p = s->pix + r.y0 * s->stride + r.x0;
	int w = r.x1 - r.x0;
	for (int y = r.y0; y < r.y1; y++, p += s->stride)
		memset(p, c, w);
}

void gfx_pattern(Surface *s, Rect r, const uint8_t pat[8], uint8_t fg, uint8_t bg)
{
	r = rect_isect(r, s->clip);
	if (rect_empty(r))
		return;
	uint8_t row[8][8];	/* expanded pattern rows */
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 8; x++)
			row[y][x] = (pat[y] & (0x80 >> x)) ? fg : bg;
	for (int y = r.y0; y < r.y1; y++) {
		uint8_t *p = s->pix + y * s->stride + r.x0;
		const uint8_t *pr = row[y & 7];
		int x = r.x0;
		while (x < r.x1 && (x & 7)) *p++ = pr[x++ & 7];
		for (; x + 8 <= r.x1; x += 8, p += 8)
			memcpy(p, pr, 8);
		while (x < r.x1) *p++ = pr[x++ & 7];
	}
}

void gfx_hline(Surface *s, int x0, int x1, int y, uint8_t c)
{
	gfx_fill(s, (Rect){ x0, y, x1, y + 1 }, c);
}

void gfx_vline(Surface *s, int x, int y0, int y1, uint8_t c)
{
	gfx_fill(s, (Rect){ x, y0, x + 1, y1 }, c);
}

void gfx_frame(Surface *s, Rect r, uint8_t c)
{
	gfx_hline(s, r.x0, r.x1, r.y0, c);
	gfx_hline(s, r.x0, r.x1, r.y1 - 1, c);
	gfx_vline(s, r.x0, r.y0, r.y1, c);
	gfx_vline(s, r.x1 - 1, r.y0, r.y1, c);
}

static inline void plot(Surface *s, int x, int y, uint8_t c)
{
	if (rect_contains(s->clip, x, y))
		s->pix[y * s->stride + x] = c;
}

void gfx_line(Surface *s, int x0, int y0, int x1, int y1, uint8_t c)
{
	int dx = x1 > x0 ? x1 - x0 : x0 - x1, sx = x0 < x1 ? 1 : -1;
	int dy = y1 > y0 ? y0 - y1 : y1 - y0, sy = y0 < y1 ? 1 : -1;
	int err = dx + dy;
	for (;;) {
		plot(s, x0, y0, c);
		if (x0 == x1 && y0 == y1)
			break;
		int e2 = 2 * err;
		if (e2 >= dy) { err += dy; x0 += sx; }
		if (e2 <= dx) { err += dx; y0 += sy; }
	}
}

void gfx_circle(Surface *s, int cx, int cy, int r, uint8_t c)
{
	int x = r, y = 0, err = 1 - r;
	while (x >= y) {
		plot(s, cx + x, cy + y, c); plot(s, cx - x, cy + y, c);
		plot(s, cx + x, cy - y, c); plot(s, cx - x, cy - y, c);
		plot(s, cx + y, cy + x, c); plot(s, cx - y, cy + x, c);
		plot(s, cx + y, cy - x, c); plot(s, cx - y, cy - x, c);
		y++;
		if (err < 0)
			err += 2 * y + 1;
		else {
			x--;
			err += 2 * (y - x) + 1;
		}
	}
}

void gfx_disc(Surface *s, int cx, int cy, int r, uint8_t c)
{
	int x = r, y = 0, err = 1 - r;
	while (x >= y) {
		gfx_hline(s, cx - x, cx + x + 1, cy + y, c);
		gfx_hline(s, cx - x, cx + x + 1, cy - y, c);
		gfx_hline(s, cx - y, cx + y + 1, cy + x, c);
		gfx_hline(s, cx - y, cx + y + 1, cy - x, c);
		y++;
		if (err < 0)
			err += 2 * y + 1;
		else {
			x--;
			err += 2 * (y - x) + 1;
		}
	}
}

static void xor_dotted_h(Surface *s, int x0, int x1, int y)
{
	for (int x = x0; x < x1; x++)
		if (((x + y) & 1) == 0 && rect_contains(s->clip, x, y))
			s->pix[y * s->stride + x] ^= 0xff;
}

static void xor_dotted_v(Surface *s, int x, int y0, int y1)
{
	for (int y = y0; y < y1; y++)
		if (((x + y) & 1) == 0 && rect_contains(s->clip, x, y))
			s->pix[y * s->stride + x] ^= 0xff;
}

void gfx_xor_outline(Surface *s, Rect r)
{
	xor_dotted_h(s, r.x0, r.x1, r.y0);
	xor_dotted_h(s, r.x0, r.x1, r.y1 - 1);
	xor_dotted_v(s, r.x0, r.y0 + 1, r.y1 - 1);
	xor_dotted_v(s, r.x1 - 1, r.y0 + 1, r.y1 - 1);
}

void gfx_invert(Surface *s, Rect r)
{
	r = rect_isect(r, s->clip);
	for (int y = r.y0; y < r.y1; y++) {
		uint8_t *p = s->pix + y * s->stride;
		for (int x = r.x0; x < r.x1; x++)
			p[x] ^= 0xff;
	}
}

/* ---------------------------------------------------------------- text */

static const unsigned char *glyph(unsigned char ch)
{
	if (ch < FONT_FIRST || ch > FONT_LAST)
		ch = '?';
	return font_glyphs[ch - FONT_FIRST];
}

int gfx_text_width_n(const char *str, int n, int bold)
{
	int w = 0;
	for (int i = 0; i < n && str[i]; i++)
		w += glyph((unsigned char)str[i])[0] + 1 + (bold ? 1 : 0);
	return w;
}

int gfx_text_width(const char *str, int bold)
{
	return gfx_text_width_n(str, 1 << 30, bold);
}

int gfx_text_scaled(Surface *s, int x, int y, const char *str, uint8_t c, int bold, int scale)
{
	int top = y - FONT_ASCENT * scale;
	for (; *str; str++) {
		const unsigned char *g = glyph((unsigned char)*str);
		int w = g[0];
		for (int r = 0; r < FONT_ROWS; r++) {
			unsigned bits = g[1 + r];
			if (bold)
				bits |= bits >> 1;
			for (int b = 0; b < w + (bold ? 1 : 0); b++)
				if (bits & (0x80 >> b)) {
					if (scale == 1)
						plot(s, x + b, top + r, c);
					else
						gfx_fill(s, rect_make(x + b * scale, top + r * scale, scale, scale), c);
				}
		}
		x += (w + 1 + (bold ? 1 : 0)) * scale;
	}
	return x;
}

int gfx_text_n(Surface *s, int x, int y, const char *str, int n, uint8_t c, int bold)
{
	char buf[256];
	if (n > 255) n = 255;
	int i;
	for (i = 0; i < n && str[i]; i++)
		buf[i] = str[i];
	buf[i] = 0;
	return gfx_text_scaled(s, x, y, buf, c, bold, 1);
}

int gfx_text(Surface *s, int x, int y, const char *str, uint8_t c, int bold)
{
	return gfx_text_scaled(s, x, y, str, c, bold, 1);
}

/* ------------------------------------------------------------ pictures */

void gfx_picture(Surface *s, int x, int y, const char *const *rows, int nrows,
		 const char *keys, const uint8_t *colors)
{
	for (int r = 0; r < nrows; r++)
		for (int i = 0; rows[r][i]; i++) {
			const char *k = strchr(keys, rows[r][i]);
			if (k && rows[r][i] != '.')
				plot(s, x + i, y + r, colors[k - keys]);
		}
}

void gfx_blit(Surface *s, int dx, int dy, const uint8_t *src, int sstride, int w, int h, const uint8_t *lut)
{
	Rect r = rect_isect(rect_make(dx, dy, w, h), s->clip);
	if (rect_empty(r))
		return;
	int n = r.x1 - r.x0;
	const uint8_t *sp = src + (r.y0 - dy) * sstride + (r.x0 - dx);
	uint8_t *dp = s->pix + r.y0 * s->stride + r.x0;
	for (int y = r.y0; y < r.y1; y++, sp += sstride, dp += s->stride) {
		if (!lut)
			memcpy(dp, sp, n);
		else
			for (int i = 0; i < n; i++)
				dp[i] = lut[sp[i]];
	}
}

/* --------------------------------------------------------------- trig */

/* sin(k * 6 deg) * 1024 for k = 0..15 (a quarter turn) */
static const short sin_q[16] = { 0, 107, 213, 316, 416, 512, 602, 685, 761, 828, 887, 935, 974, 1002, 1018, 1024 };

int isin60(int i)
{
	i = ((i % 60) + 60) % 60;
	if (i <= 15) return sin_q[i];
	if (i <= 30) return sin_q[30 - i];
	if (i <= 45) return -sin_q[i - 30];
	return -sin_q[60 - i];
}

int icos60(int i) { return isin60(i + 15); }
