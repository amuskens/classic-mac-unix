/*
 * gfx.c - 8-bit indexed drawing, regions, palette, Desk Sans text.
 */
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include "gfx.h"
#include "font_data.h"
#include "sync_row.h"

/* ------------------------------------------------------------ palette */

/*
 * The shared desktop palette is the usual algorithmic 8-bit layout that
 * classic Mac OS also uses as its default colour table: a 6x6x6 colour cube
 * (levels FF CC 99 66 33 00, white first) without black, then ten-step ramps
 * of red, green, blue and gray for the levels between, and black last.
 * Because a Mac in a window starts with exactly this table, its pixels can be
 * shown without any translation in the common case (docs/desktop.md).
 */
int gfx_screen_bits = 8;
int gfx_screen_gray;
int gfx_platinum;
uint8_t desk_palette[256][3];
uint8_t C_WHITE, C_BLACK, C_GRAY1, C_GRAY2, C_GRAY3, C_GRAY4, C_GRAY5,
	C_DESK_BG, C_DESK_FG, C_TITLE_BG, C_TITLE_LINE, C_HILITE, C_BLUE, C_RED,
	C_FACE1, C_FACE2, C_FACE3, C_BAR, C_SELECT;

/* The F1ACAD13 ROM contains packed Macintosh FONT strikes. Read a few
 * kilobytes once per native client. Never import font data into the build. */
typedef struct {
	uint8_t bytes[3200];
	unsigned stride, rows, ascent, last, widths;
} Strike;
static Strike strikes[2];
static int rom_fonts;
static unsigned word(const uint8_t *p) { return (p[0] << 8) | p[1]; }
static int read_strike(int fd, Strike *s, long offset, unsigned size)
{
	uint8_t *b = s->bytes;
	if (size > sizeof s->bytes || pread(fd, b, size, offset) != size || word(b) != 0x9001 ||
	    word(b + 2) || word(b + 8))
		return 0;
	s->last = word(b + 4);
	s->rows = word(b + 14);
	s->ascent = word(b + 18);
	s->stride = 2 * word(b + 24);
	s->widths = 16 + 2 * word(b + 16);
	if (s->rows > 15 || !s->rows || s->ascent > s->rows || s->last < 126 || s->last > 255 ||
	    26 + s->stride * s->rows + 2 * (s->last + 2) > s->widths || s->widths + 2 * (s->last + 1) > size)
		return 0;
	const uint8_t *locations = b + 26 + s->stride * s->rows;
	for (unsigned ch = 0; ch <= s->last; ch++) {
		unsigned l = word(locations + 2 * ch), r = word(locations + 2 * ch + 2);
		unsigned metric = word(b + s->widths + 2 * ch);
		if (r < l || r > s->stride * 8 || r - l > 16 ||
		    (metric != 65535 && ((metric >> 8) > 16 || (metric & 255) > 16)))
			return 0;
	}
	return 1;
}
/* Host tests and tools may point these at local copies. */
#ifndef DESK_ROM_PATH
#define DESK_ROM_PATH "/etc/macbox/ROM"
#endif
#include "rom_controls.h"
static void load_fonts(void)
{
	rom_fonts = have_arrows = have_toggles = have_sbar = 0;
	int fd = open(DESK_ROM_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return;
	uint8_t id[4];
	rom_fonts = read(fd, id, 4) == 4 && !memcmp(id, "\xf1\xac\xad\x13", 4) &&
		    read_strike(fd, &strikes[0], 0x7d130, 2150) &&
		    read_strike(fd, &strikes[1], 0x7dbc0, 3124);
	if (rom_fonts) { load_arrows(fd); load_toggles(); }
	close(fd);
}
int gfx_rom_fonts(void) { return rom_fonts; }
void gfx_fixed_cells(void) { rom_fonts = 0; }
static const uint8_t *metric(const Strike *s, unsigned ch)
{
	if (!rom_fonts || ch > s->last || (ch < 32 && ch != 17 && ch != 20))
		return NULL;
	const uint8_t *p = s->bytes + s->widths + 2 * ch;
	return p[1] && p[1] != 255 ? p : NULL;
}

void palette_init(void)
{
	load_fonts();
	const char *theme = getenv("DESK_PLATINUM");
	gfx_platinum = theme && !strcmp(theme, "1");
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
	C_SELECT = C_BLACK;
	sb_index();
}

static int color_distance(int i, int r, int g, int b)
{
	int dr = r - desk_palette[i][0], dg = g - desk_palette[i][1], db = b - desk_palette[i][2];
	return 3 * dr * dr + 4 * dg * dg + 2 * db * db;
}

int palette_nearest(int r, int g, int b)
{
	if ((unsigned)(r | g | b) > 255) {
		int best = 0, bestd = 1 << 30;
		for (int i = 0; i < 256; i++) {
			int d = color_distance(i, r, g, b);
			if (d < bestd) { best = i; bestd = d; }
		}
		return best;
	}
	/* The distance separates by channel on the 6x6x6 cube. Round each
	 * component independently. Black is at 255 instead of 215. */
	int best = 215 - 36*((r+25)/51) - 6*((g+25)/51) - (b+25)/51;
	if (best == 215) best = 255;
	int bestd = color_distance(best, r, g, b);
	if (!bestd) return best;

	/* Each remaining ramp has one nearest shade. The gray axis uses
	 * the weighted mean. Every third level already belongs to the cube
	 * and cannot improve its result. Break ties in palette order. */
	static const int8_t ramp[16] = {-1,9,8,-1,7,6,-1,5,4,-1,3,2,-1,1,0,-1};
	const int levels[] = {(r+8)/17, (g+8)/17, (b+8)/17, (3*r+4*g+2*b+76)/153};
	for (int k = 0; k < 4; k++) {
		int offset = ramp[levels[k]];
		if (offset < 0) continue;
		int i = 215 + k*10 + offset;
		int d = color_distance(i, r, g, b);
		if (d < bestd || (d == bestd && i < best)) {
			best = i;
			bestd = d;
		}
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

#if defined(__powerpc__)
uint8_t *gfx_uncached, *gfx_uncached_end;
void gfx_fill_uncached(uint8_t *p, uint8_t c, size_t n) { fill_uncached(p, c, n); }
#endif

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
	if (w == s->stride) {
		gfx_memset(p, c, (size_t)w * (r.y1 - r.y0));
		return;
	}
	/* Frame borders need one store per row, not a call to memset. */
	if (w == 1) {
		for (int y = r.y0; y < r.y1; y++, p += s->stride)
			*p = c;
		return;
	}
	for (int y = r.y0; y < r.y1; y++, p += s->stride)
		gfx_memset(p, c, w);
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
	if (y < s->clip.y0 || y >= s->clip.y1) return;
	if (x0 < s->clip.x0) x0 = s->clip.x0;
	if (x1 > s->clip.x1) x1 = s->clip.x1;
	if (x0 >= x1) return;
	uint8_t *p = s->pix + y * s->stride + x0;
	if (x1 == x0+1) *p = c;
	else gfx_memset(p, c, x1-x0);
}

void gfx_vline(Surface *s, int x, int y0, int y1, uint8_t c)
{
	if (x < s->clip.x0 || x >= s->clip.x1) return;
	if (y0 < s->clip.y0) y0 = s->clip.y0;
	if (y1 > s->clip.y1) y1 = s->clip.y1;
	if (y0 >= y1) return;
	int offset = y0*s->stride + x;
	for (int y = y0; y < y1; y++, offset += s->stride)
		s->pix[offset] = c;
}

void gfx_grow_box(Surface *s)
{
	int x = s->w - 15, y = s->h - 15;
	gfx_fill(s, rect_make(x, y, 15, 15), C_WHITE);
	gfx_vline(s, x, y, s->h, C_BLACK);
	gfx_hline(s, x, s->w, y, C_BLACK);
	gfx_frame(s, rect_make(x+3, y+3, 7, 7), C_BLACK);
	Rect grip = rect_make(x+6, y+6, 7, 7);
	gfx_fill(s, grip, C_WHITE);
	gfx_frame(s, grip, C_BLACK);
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
	/* MacRoman trademark, common in classic application names. */
	static const unsigned char tm[1 + FONT_ROWS] = { 8, 0, 0xeb, 0x4f, 0x4f, 0x4b, 0x4b };
	if (ch == 0xaa) return tm;
	if (ch < FONT_FIRST || ch > FONT_LAST)
		ch = '?';
	return font_glyphs[ch - FONT_FIRST];
}

/* Toolbox catalog entries are UTF-8. Shared folder names are MacRoman. */
static int utf8_tm(const char *s)
{
	return (unsigned char)s[0] == 0xe2 && (unsigned char)s[1] == 0x84 &&
	       (unsigned char)s[2] == 0xa2;
}

static inline int glyph_advance(const Strike *font, unsigned ch, int bold)
{
	const uint8_t *m = metric(font, ch);
	return m ? m[1] : glyph(ch)[0] + 1 + !!bold;
}

const char *gfx_text_tail(const char *text, int width, int bold)
{
	const Strike *font = &strikes[!!bold];
	const char *p = text + strlen(text);
	while (p > text && width > 0) {
		unsigned ch = (unsigned char)p[-1];
		int tm = ch == 0xa2 && p - text >= 3 && utf8_tm(p - 3);
		int w = glyph_advance(font, tm ? 0xaa : ch, bold);
		if (w > width) break;
		width -= w;
		p -= tm ? 3 : 1;
	}
	return p;
}

int gfx_text_width_n(const char *str, int n, int bold)
{
	const Strike *font = &strikes[!!bold];
	int w = 0;
	for (int i = 0; i < n && str[i]; i++) {
		unsigned ch = (unsigned char)str[i];
		if (ch == 0xe2 && n - i >= 3 && utf8_tm(str + i)) {
			ch = 0xaa;
			i += 2;
		}
		w += glyph_advance(font, ch, bold);
	}
	return w;
}

int gfx_text_width(const char *str, int bold)
{
	return gfx_text_width_n(str, 1 << 30, bold);
}

/* BFFFO on the 68030/040 skips transparent pixels, including empty rows. */
static inline void draw_bits(uint8_t *dst, unsigned bits, uint8_t ink)
{
	while (bits) {
		unsigned i = __builtin_clz(bits);
		dst[i] = ink;
		bits &= 0x7fffffffu >> i;
	}
}

int gfx_text_scaled(Surface *s, int x, int y, const char *str, uint8_t c, int bold, int scale)
{
	if (gfx_screen_bits == 1 && (c == C_GRAY5 || c == C_RED)) c = C_BLACK;
	int top = y - FONT_ASCENT * scale;
	for (; *str; str++) {
		unsigned ch = (unsigned char)*str;
		if (ch == 0xe2 && utf8_tm(str)) {
			ch = 0xaa;
			str += 2;
		}
		const Strike *font = &strikes[!!bold];
		const uint8_t *m = metric(font, ch);
		if (m) {
			const uint8_t *row = font->bytes + 26;
			const uint8_t *loc = row + font->stride * font->rows + 2 * ch;
			int first = word(loc), end = word(loc + 2);
			/* Menu tracking often damages only a few columns. Clip the
			 * glyph once, preserving its advance even outside the damage. */
			if (scale == 1) {
				int left = x + m[0], base = y - (int)font->ascent;
				Rect r = rect_isect(rect_make(left, base, end-first, font->rows), s->clip);
				x += m[1];
				if (rect_empty(r)) continue;
				unsigned start = first + r.x0 - left;
				unsigned mask = ~0u << (32 - (r.x1-r.x0));
				row += (r.y0 - base) * font->stride + start/8;
				int offset = r.y0*s->stride + r.x0;
				for (int py = r.y0; py < r.y1; py++, row += font->stride, offset += s->stride) {
					/* A glyph spans up to 16 bits starting at any bit offset.
					 * The validated location table follows the final row, so
					 * a four-byte read always stays inside the strike. */
					uint32_t bits;
					memcpy(&bits, row, sizeof bits);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
					bits = __builtin_bswap32(bits);
#endif
					draw_bits(s->pix+offset, (bits << (start & 7)) & mask, c);
				}
				continue;
			}
			for (int j = 0; j < font->rows; j++, row += font->stride) {
				int py = y + (j - (int)font->ascent) * scale;
				for (int bit = first; bit < end; bit++) {
					if (!(row[bit / 8] & (128 >> (bit % 8))))
						continue;
					int px = x + (bit - first + m[0]) * scale;
					gfx_fill(s, rect_make(px, py, scale, scale), c);
				}
			}
			x += m[1] * scale;
			continue;
		}
		const unsigned char *g = glyph(ch);
		int w = g[0];
		int advance = (w + 1 + (bold ? 1 : 0)) * scale;
		if (x >= s->clip.x1 || x + advance <= s->clip.x0 ||
		    top >= s->clip.y1 || top + FONT_ROWS * scale <= s->clip.y0) {
			x += advance;
			continue;
		}
		if (scale == 1) {
			/* The widest fallback glyph is already eight bits before bold. */
			int width = w + !!bold;
			if (width > 8) width = 8;
			Rect r = rect_isect(rect_make(x, top, width, FONT_ROWS), s->clip);
			if (!rect_empty(r)) {
				unsigned mask = ~0u << (32 - (r.x1-r.x0));
				int offset = r.y0*s->stride + r.x0;
				for (int py = r.y0; py < r.y1; py++, offset += s->stride) {
					unsigned bits = g[1+py-top];
					if (bold) bits |= bits >> 1;
					draw_bits(s->pix+offset, (bits << (24+r.x0-x)) & mask, c);
				}
			}
			x += advance;
			continue;
		}
		for (int r = 0; r < FONT_ROWS; r++) {
			unsigned bits = g[1 + r];
			if (bold)
				bits |= bits >> 1;
			for (int b = 0; b < w + (bold ? 1 : 0); b++)
				if (bits & (0x80 >> b))
					gfx_fill(s, rect_make(x + b * scale, top + r * scale, scale, scale), c);
		}
		x += advance;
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
	if (!lut) {
		copy_indexed_rows(sp, dp, n, r.y1 - r.y0, sstride, s->stride);
		return;
	}
	for (int y = r.y0; y < r.y1; y++, sp += sstride, dp += s->stride)
		sync_mapped_row(sp, dp, n, lut, NULL, NULL);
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

/* Classic push-button corners, in scanline order from the top or bottom.
 * Fill the middle in one operation even on a monochrome 68030 desktop. */
static void button_face(Surface *s, Rect r, uint8_t ink, int grow)
{
	static const uint8_t face[] = {5, 3, 2, 1, 1};
	static const uint8_t gap[] = {6, 4, 3, 2, 1, 1};
	static const uint8_t outer[] = {9, 6, 5, 4, 3, 2, 1, 1, 1};
	const uint8_t *inset = grow == 4 ? outer : grow ? gap : face;
	int n = 5 + grow;
	for (int i = 0; i < n; i++) {
		int d = inset[i];
		gfx_hline(s, r.x0+d, r.x1-d, r.y0+i, ink);
		gfx_hline(s, r.x0+d, r.x1-d, r.y1-1-i, ink);
	}
	r.y0 += n;
	r.y1 -= n;
	gfx_fill(s, r, ink);
}

/* One-pixel relief, using the existing indexed greys at every colour depth. */
void gfx_bevel(Surface *s, Rect r, int pressed)
{
	if (rect_empty(r)) return;
	int light = pressed ? C_GRAY4 : C_WHITE;
	int dark = pressed ? C_WHITE : C_GRAY4;
	gfx_hline(s, r.x0, r.x1, r.y0, light);
	gfx_vline(s, r.x0, r.y0, r.y1, light);
	gfx_hline(s, r.x0, r.x1, r.y1-1, dark);
	gfx_vline(s, r.x1-1, r.y0, r.y1, dark);
}

void gfx_button(Surface *s, Rect r, const char *label, unsigned flags)
{
	Rect clip = s->clip;
	if (rect_empty(rect_isect(clip, flags & BUTTON_DEFAULT ? rect_inset(r, -4) : r))) return;
	int dim = flags & BUTTON_DISABLED;
	int down = !dim && (flags & BUTTON_DOWN);
	uint8_t ink = dim && gfx_screen_bits > 1 ? C_GRAY4 : C_BLACK;
	if (flags & BUTTON_DEFAULT) {
		button_face(s, rect_inset(r, -4), ink, 4);
		button_face(s, rect_inset(r, -1), C_WHITE, 1);
	}
	button_face(s, r, ink, 0);
	if (gfx_platinum && gfx_screen_bits > 1 && !dim) {
		button_face(s, rect_inset(r, 1), down ? C_GRAY5 : C_GRAY2, 0);
		gfx_hline(s, r.x0+4, r.x1-4, r.y0+1, down ? C_GRAY4 : C_WHITE);
		gfx_hline(s, r.x0+4, r.x1-4, r.y1-2, down ? C_GRAY2 : C_GRAY4);
	} else if (!down)
		button_face(s, rect_inset(r, 1), C_WHITE, 0);

	/* The native system face uses the ROM strike when available. */
	int width = gfx_text_width(label, 1);
	int system = width <= r.x1-r.x0-6;
	if (!system) width = gfx_text_width(label, 0);
	int x = (r.x0+r.x1-width)/2;
	s->clip = rect_isect(clip, rect_inset(r, 2));
	gfx_text(s, x, (r.y0+r.y1)/2+4, label, down ? C_WHITE : ink, system);
	if (dim && gfx_screen_bits == 1) gfx_gray_out(s, s->clip);
	s->clip = clip;
}

void gfx_gray_out(Surface *s, Rect r)
{
	r = rect_isect(r, s->clip);
	for (int y = r.y0; y < r.y1; y++)
		for (int i = r.x0 + ((y+r.x0)&1); i < r.x1; i += 2)
			s->pix[y*s->stride+i] = C_WHITE;
}
