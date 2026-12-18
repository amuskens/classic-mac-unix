#ifndef DESK_DISPLAY_H
#define DESK_DISPLAY_H
#include "gfx.h"

/* Hardware palette is independent of the shared 8-bit drawing palette. */
typedef struct {
	int bits, gray;
	uint8_t rgb[256][3];
	uint8_t mono[4][256]; /* one byte of repeated ink per palette entry and row */
	uint8_t map[16][256]; /* screen-anchored 4x4 phases */
} Display;

void display_init(Display *d, int bits, int gray, int reverse);
void display_present(const Display *d, const Surface *src, uint8_t *dst, int stride, Rect r);
#endif
