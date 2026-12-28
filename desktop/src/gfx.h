/*
 * gfx.h - 8-bit indexed drawing for the desktop and its clients.
 *
 * Everything draws into a Surface: 8 bits per pixel, indices into the shared
 * desktop palette (see palette.c). All drawing is clipped to the surface's
 * clip rectangle. No floating point anywhere (the LC II has no FPU).
 */
#ifndef DESK_GFX_H
#define DESK_GFX_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct { int x0, y0, x1, y1; } Rect;	/* half-open: x0 <= x < x1 */

typedef struct {
	uint8_t *pix;
	int w, h, stride;
	Rect clip;
} Surface;

static inline Rect rect_make(int x, int y, int w, int h) { Rect r = { x, y, x + w, y + h }; return r; }
static inline int rect_empty(Rect r) { return r.x0 >= r.x1 || r.y0 >= r.y1; }
static inline Rect rect_isect(Rect a, Rect b)
{
	Rect r;
	r.x0 = a.x0 > b.x0 ? a.x0 : b.x0;
	r.y0 = a.y0 > b.y0 ? a.y0 : b.y0;
	r.x1 = a.x1 < b.x1 ? a.x1 : b.x1;
	r.y1 = a.y1 < b.y1 ? a.y1 : b.y1;
	return r;
}
static inline Rect rect_union(Rect a, Rect b)
{
	if (rect_empty(a)) return b;
	if (rect_empty(b)) return a;
	Rect r;
	r.x0 = a.x0 < b.x0 ? a.x0 : b.x0;
	r.y0 = a.y0 < b.y0 ? a.y0 : b.y0;
	r.x1 = a.x1 > b.x1 ? a.x1 : b.x1;
	r.y1 = a.y1 > b.y1 ? a.y1 : b.y1;
	return r;
}
static inline int rect_contains(Rect r, int x, int y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }
static inline Rect rect_offset(Rect r, int dx, int dy) { r.x0 += dx; r.x1 += dx; r.y0 += dy; r.y1 += dy; return r; }
static inline Rect rect_inset(Rect r, int d) { r.x0 += d; r.y0 += d; r.x1 -= d; r.y1 -= d; return r; }

/* Region: a list of non-overlapping rectangles. */
#define REGION_MAX 256
typedef struct { int n; int overflow; Rect r[REGION_MAX]; } Region;
void region_set(Region *g, Rect r);
void region_subtract(Region *g, Rect r);	/* g -= r */

/* Palette: 256 entries, index 0 = white, 255 = black (classic Mac order). */
extern uint8_t desk_palette[256][3];
extern int gfx_screen_bits, gfx_platinum;
/* The screen shows grays only (deskc.c sets it from DESK_WELCOME). */
extern int gfx_screen_gray;
void gfx_bevel(Surface *s, Rect r, int pressed);
void palette_init(void);
int gfx_rom_fonts(void);
/* Draw a 16x16 ROM arrow or locally captured Toolbox control.
 * Return zero if its bitmap is unavailable, for native fallback. */
int gfx_toggle(Surface *s, int x, int y, int radio, int checked, int pressed, int ink);
int gfx_scroll_arrow(Surface *s, int x, int y, int down, int pressed, int dim);
/* A System 7 vertical scroll bar, 16 pixels wide including both border
 * lines (rom_controls.h). The track is r, framed; draw the arrows over its
 * ends and the thumb inside. active: there is something to scroll.
 * dim: the control is disabled. Thumbs are 16 high except in Platinum. */
void gfx_sb_track(Surface *s, Rect r, int active, int dim);
void gfx_sb_arrow(Surface *s, int x, int y, int down, int pressed, int dim);
void gfx_sb_thumb(Surface *s, int x, int y, int h, int pressed);
/* 1-bit gray text, as System 7 dims it: clear every other pixel of r. */
void gfx_gray_out(Surface *s, Rect r);
void gfx_fixed_cells(void);
int palette_nearest(int r, int g, int b);
/* Named colours, filled in by palette_init(). */
extern uint8_t C_WHITE, C_BLACK, C_GRAY1, C_GRAY2, C_GRAY3, C_GRAY4, C_GRAY5,
	C_DESK_BG, C_DESK_FG, C_TITLE_BG, C_TITLE_LINE, C_HILITE, C_BLUE, C_RED,
	C_FACE1, C_FACE2, C_FACE3, C_BAR,
	C_SELECT; /* Appearance highlight colour: selected text and list rows */
/* Text on a C_SELECT background. */
static inline uint8_t gfx_select_ink(void) { return C_SELECT == C_BLACK ? C_WHITE : C_BLACK; }

/* Fill n pixel bytes with c. On PowerPC the frame buffer is mapped
 * cache-inhibited, and glibc's memset clears zero runs with dcbz, which
 * traps there once per 32 bytes. The server registers the frame buffer's
 * mapping with gfx_set_uncached; fills inside it use word stores
 * (fill_uncached in sync_row.h). Elsewhere this is memset.
 * DESK_TEST_UNCACHED compiles the PowerPC choice on the host for
 * test_gfx_memset; no desk build defines it. */
#if defined(__powerpc__) || defined(DESK_TEST_UNCACHED)
extern uint8_t *gfx_uncached, *gfx_uncached_end;
void gfx_fill_uncached(uint8_t *p, uint8_t c, size_t n);
static inline void gfx_set_uncached(uint8_t *p, size_t n) { gfx_uncached = p; gfx_uncached_end = p + n; }
static inline void gfx_memset(uint8_t *p, uint8_t c, size_t n)
{
	if (p >= gfx_uncached && p < gfx_uncached_end) gfx_fill_uncached(p, c, n);
	else memset(p, c, n);
}
#else
static inline void gfx_set_uncached(uint8_t *p, size_t n) { (void)p; (void)n; }
static inline void gfx_memset(uint8_t *p, uint8_t c, size_t n) { memset(p, c, n); }
#endif

void surface_init(Surface *s, uint8_t *pix, int w, int h, int stride);
void gfx_set_clip(Surface *s, Rect r);	/* clipped to the surface bounds */
void gfx_fill(Surface *s, Rect r, uint8_t c);
void gfx_pattern(Surface *s, Rect r, const uint8_t pat[8], uint8_t fg, uint8_t bg);
void gfx_hline(Surface *s, int x0, int x1, int y, uint8_t c);	/* x0..x1-1 */
void gfx_vline(Surface *s, int x, int y0, int y1, uint8_t c);
void gfx_grow_box(Surface *s);
void gfx_frame(Surface *s, Rect r, uint8_t c);	/* 1-pixel outline inside r */
void gfx_line(Surface *s, int x0, int y0, int x1, int y1, uint8_t c);
void gfx_circle(Surface *s, int cx, int cy, int r, uint8_t c);
void gfx_disc(Surface *s, int cx, int cy, int r, uint8_t c);
/* XOR a dotted (50% gray) outline: drawing it twice restores the pixels. */
void gfx_invert(Surface *s, Rect r);	/* swap white/black-ish: index ^ 0xff */

/* Text in Desk Sans. y is the baseline. Returns the x after the text. */
#define FONT_ASCENT 9
#define FONT_DESCENT 2
#define FONT_HEIGHT 13	/* line spacing */
/* Push buttons at least 18 x 16. The default ring extends 4 pixels. */
enum { BUTTON_DEFAULT = 1, BUTTON_DOWN = 2, BUTTON_DISABLED = 4 };
void gfx_button(Surface *s, Rect r, const char *label, unsigned flags);
int gfx_text(Surface *s, int x, int y, const char *str, uint8_t c, int bold);
int gfx_text_n(Surface *s, int x, int y, const char *str, int n, uint8_t c, int bold);
int gfx_text_width(const char *str, int bold);
int gfx_text_width_n(const char *str, int n, int bold);
/* Longest suffix fitting width pixels. Preserves the UTF-8 trademark. */
const char *gfx_text_tail(const char *text, int width, int bold);
/* Text scaled by an integer factor (clock digits). */
int gfx_text_scaled(Surface *s, int x, int y, const char *str, uint8_t c, int bold, int scale);

/* A small picture: rows of characters; a character found at keys[i] is drawn
 * in colors[i], any other character (e.g. '.') is transparent. */
void gfx_picture(Surface *s, int x, int y, const char *const *rows, int nrows,
		 const char *keys, const uint8_t *colors);

/* Copy a w x h block of 8-bit pixels to (dx,dy), translating each pixel
 * through lut (NULL = no translation). */
void gfx_blit(Surface *s, int dx, int dy, const uint8_t *src, int sstride, int w, int h, const uint8_t *lut);

/* Integer sine for clocks: sin(i * 6 degrees) * 1024, i = 0..59. */
int isin60(int i);
int icos60(int i);

#endif
