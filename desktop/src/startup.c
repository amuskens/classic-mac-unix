/* Copland OS startup artwork. Runs never cross scanlines. */
#include "wm.h"
#include "copland_data.h"
#include <stdio.h>

static void inks(uint8_t ink[16], int custom)
{
	for (int k = 0; k < 16; k++)
		ink[k] = custom ? k : palette_nearest(brand_rgb[k][0], brand_rgb[k][1], brand_rgb[k][2]);
	if (gfx_screen_bits == 1) {
		/* Keep the silhouettes and moon solid, dither the mountain layers. */
		ink[2] = C_BLACK;
		ink[3] = C_WHITE;
		ink[4] = C_GRAY1;
		ink[5] = C_GRAY2;
		ink[6] = C_GRAY3;
		ink[7] = C_GRAY5;
	}
}

/* Take the centre pixel of each 3x3 block of the emblem. About shares
 * the desktop palette with all other windows. */
void about_emblem(Surface *s, int left, int top)
{
	uint8_t ink[16];
	inks(ink, 0);
	const uint8_t *p = brand_runs;
	for (int y = -3; y < 195; y++) {
		int sample = 32;
		for (int x = 0; x < BRAND_W;) {
			x += *p++;
			int k = *p++;
			if (y < 0 || y % 3 != 1) continue;
			while (sample < x && sample < 226) {
				gfx_fill(s, rect_make(left + (sample-32)/3, top + y/3, 1, 1), ink[k]);
				sample += 3;
			}
		}
	}
}

/* Cache the emblem at Dock size, remapping colours for the current display. */
void dock_emblem(uint8_t *pixels)
{
	static uint8_t icon[32 * 32];
	static int ready;
	if (!ready) {
		const uint8_t *p = brand_runs;
		int row = 0;
		for (int y = -3; y < 195; y++) {
			int col = 0;
			for (int x = 0; x < BRAND_W;) {
				x += *p++;
				int k = *p++;
				if (y != (2*row+1)*195/64) continue;
				while (col < 32 && 31 + (2*col+1)*195/64 < x)
					icon[row*32 + col++] = k;
			}
			if (col) row++;
		}
		ready = 1;
	}
	uint8_t ink[16];
	inks(ink, 0);
	for (int i = 0; i < 1024; i++) pixels[i] = ink[icon[i]];
}

static int splash_custom;	/* the splash has its own palette */

/* Under the picture, or above it on a small screen: a greeting, and a bar
 * with a block that runs through it. FRAME 0 draws all of it, the others
 * only the inside of the bar. Returns what changed. */
Rect startup_welcome(Surface *s, const char *name, int frame)
{
	enum { BAR_W = 122, BAR_H = 10, BLOCK = 24, STEP = 8 };
	uint8_t ink[16];
	inks(ink, splash_custom);
	int scale = s->h >= 840 && s->w >= 640 ? 2 : 1;
	int y = (s->h + BRAND_H * scale) / 2 + 22 * scale + 24;	/* the text's baseline */
	if (y + 8 + BAR_H + 6 > s->h) y = 13;
	Rect bar = rect_make((s->w - BAR_W) / 2, y + 7, BAR_W, BAR_H), all = bar;
	if (!frame) {
		char line[48];
		snprintf(line, sizeof line, "Welcome, %.31s", name);
		int w = gfx_text_width(line, 1), x = (s->w - w) / 2;
		gfx_text(s, x, y, line, ink[1], 1);
		gfx_frame(s, bar, ink[1]);
		all = rect_union(bar, rect_make(x, y - 12, w + 1, 16));
	}
	Rect in = rect_inset(bar, 1);
	int x = in.x0 + frame * STEP % (BAR_W - 2 + BLOCK) - BLOCK;
	gfx_fill(s, in, C_WHITE);
	gfx_fill(s, rect_isect(in, rect_make(x, in.y0 + 1, BLOCK, BAR_H - 4)), ink[1]);
	return frame ? in : all;
}

/* The rows the startup picture covers on s: the artwork's top, and the
 * bottom of its credit line (bluebox_login.h puts its panel below). */
void startup_art_rows(const Surface *s, int *top, int *bottom)
{
	int scale = s->h >= 840 && s->w >= 640 ? 2 : 1;
	*top = (s->h - BRAND_H * scale) / 2;
	*bottom = *top + (BRAND_H + 22) * scale + 4;
}

void startup_draw(Surface *s)
{
	uint8_t ink[16];
	splash_custom = plat_startup_palette(brand_rgb);
	inks(ink, splash_custom);
	int compact = gfx_screen_bits == 1;
	int scale = s->h >= 840 && s->w >= 640 ? 2 : 1;
	int left = (s->w - BRAND_W * scale) / 2;
	int top = (s->h - BRAND_H * scale) / 2;
	gfx_fill(s, rect_make(0, 0, s->w, s->h), C_WHITE);
	const uint8_t *p = brand_runs;
	for (int y = 0; y < BRAND_H; y++) {
		for (int x = 0; x < BRAND_W;) {
			int n = *p++, k = *p++;
			/* The wordmark starts below the 195-pixel square emblem. */
			int c = compact && y >= 210 ? (k == 1 || k == 8 || k == 9 || k == 10 ? C_BLACK : C_WHITE)
						    : ink[k];
			if (c != C_WHITE)
				gfx_fill(s, rect_make(left + x*scale, top + y*scale, n*scale, scale), c);
			x += n;
		}
	}
	int baseline = top + (BRAND_H + 22) * scale;
	if (baseline > s->h - 6) baseline = s->h - 6;
	if (baseline >= top + BRAND_H * scale + 12)
		gfx_text_scaled(s, (s->w - gfx_text_width(COPLAND_CREDIT, 0) * scale) / 2,
		                baseline, COPLAND_CREDIT, ink[1], 0, scale);
}
