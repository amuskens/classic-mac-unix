#ifndef DESK_DISPLAY_H
#define DESK_DISPLAY_H
#include "gfx.h"

/* Optional 8x8 dither for an 8-bit display stuck on the console palette. */
typedef struct {
	uint8_t map[64][256];
} ConsolePalette;

void display_console_init(ConsolePalette *p);

/* Hardware palette is independent of the shared 8-bit drawing palette. */
typedef struct {
	int bits, gray;
	uint8_t rgb[256][3];
	uint8_t mono[4][256]; /* one byte of repeated ink per palette entry and row */
	uint8_t map[16][256]; /* screen-anchored 4x4 phases */
	const ConsolePalette *console;
} Display;

void display_init(Display *d, int bits, int gray, int reverse);
void display_present(const Display *d, const Surface *src, uint8_t *dst, int stride, Rect r);
extern int display_runs;	/* 1-bit: reuse the byte of a repeated group of eight pixels */

/* macfb's 16-bit layout is xRGB1555. Ignore the compositor tag. */
static inline uint16_t display_rgb555(uint32_t rgb)
{
	return ((rgb >> 9) & 0x7c00) | ((rgb >> 6) & 0x03e0) | ((rgb >> 3) & 0x001f);
}
/* rgb: wm_rgb16 (0x8000 | RGB555 under WM_DIRECT), or NULL while no
 * window draws in direct colour. */
void display_present_rgb555(const Surface *src, const uint16_t *rgb, const uint32_t palette[256],
                            uint8_t *dst, int stride, Rect r);
#endif
