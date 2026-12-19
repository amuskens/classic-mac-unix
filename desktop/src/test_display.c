#include "display.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void check(int bits, int gray, int reverse)
{
	Display d;
	Surface s;
	uint8_t pixels[4][21], packed[4][24];
	surface_init(&s, pixels[0], 17, 4, 21);
	display_init(&d, bits, gray, reverse);
	int mask = (1 << bits) - 1;
	for (int phase = 0; phase < 16; phase++) {
		assert(d.map[phase][C_WHITE] == (reverse ? mask : 0));
		assert(d.map[phase][C_BLACK] == (reverse ? 0 : mask));
		for (int i = 0; i < 256; i++)
			assert(d.map[phase][i] <= mask);
	}
	if (bits == 4 && !gray) {
		assert(d.map[0][palette_nearest(255,0,0)] == 3);
		assert(d.map[0][palette_nearest(0,0,204)] == 6);
	}
	if (d.gray)
		for (int i = 0; i <= mask; i++) {
			int k = reverse ? mask-i : i;
			for (int c = 0; c < 3; c++)
				assert(d.rgb[k][c] == 255 - 255*i/mask);
		}
	memset(packed, 0x5a, sizeof packed);
	for (int y = 0; y < 4; y++)
		for (int x = 0; x < 17; x++)
			pixels[y][x] = x < 8 ? C_WHITE : x < 16 ? C_BLACK : C_GRAY4;
	display_present(&d, &s, packed[0], 24, rect_make(-1,-1,20,6));
	pixels[2][7] = C_BLACK;
	display_present(&d, &s, packed[0], 24, rect_make(7,2,1,1));
	for (int y = 0; y < 4; y++) {
		for (int x = 0; x < 17; x++) {
			int v = packed[y][x*bits/8] >> (8-bits-(x*bits)%8);
			assert((v & mask) == d.map[y*4 + x%4][pixels[y][x]]);
		}
		for (int i = (17*bits+7)/8; i < 24; i++) assert(packed[y][i] == 0x5a);
	}
	/* Compare the unrolled compact path with the scalar reference for
	 * every palette index and dither phase, including odd damage. */
	for (int i = 0; i < 256; i++) {
		memset(pixels, i, sizeof pixels);
		display_present(&d, &s, packed[0], 24, rect_make(3,0,13,4));
		for (int y = 0; y < 4; y++)
			for (int x = 3; x < 16; x++) {
				int v = packed[y][x*bits/8] >> (8-bits-(x*bits)%8);
				assert((v & mask) == d.map[y*4 + x%4][i]);
			}
	}
	if (bits == 2) {
		pixels[0][0] = C_WHITE;
		pixels[0][1] = C_GRAY3;
		pixels[0][2] = C_GRAY5;
		pixels[0][3] = C_BLACK;
		display_present(&d, &s, packed[0], 24, rect_make(1,0,1,1));
		assert(packed[0][0] == 0x1b);
	}
}
static void check_damage(void)
{
	uint8_t full[24 * 64], part[24 * 64];
	Surface a, b;
	surface_init(&a, full, 64, 24, 64);
	surface_init(&b, part, 64, 24, 64);
	for (int bold = 0; bold <= 1; bold++) {
		const char *label = "Preview™";
		gfx_fill(&a, a.clip, C_WHITE);
		int end = gfx_text(&a, -2, 15, label, C_BLUE, bold);
		for (int x = 0; x < 64; x++) {
			memset(part, 0x55, sizeof part);
			gfx_set_clip(&b, rect_make(x, 6, 9, 8));
			gfx_fill(&b, b.clip, C_WHITE);
			assert(gfx_text(&b, -2, 15, label, C_BLUE, bold) == end);
			for (int i = 0; i < sizeof part; i++)
				assert(part[i] == (rect_contains(b.clip, i%64, i/64) ? full[i] : 0x55));
		}
	}
	gfx_set_clip(&b, rect_make(0, 1, 64, 22));
	gfx_blit(&b, 0, 0, full, 64, 64, 24, NULL);
	gfx_vline(&b, 3, 0, 24, C_RED);
	for (int i = 0; i < sizeof part; i++)
		assert(part[i] == (i < 64 || i >= 23*64 ? 0x55 : i%64 == 3 ? C_RED : full[i]));
}

int main(void)
{
	palette_init();
	check_damage();
	check(1,1,0);
	check(1,1,1);
	check(2,1,0);
	check(4,1,0);
	check(4,0,0);
	check(8,1,0);
	check(8,0,0);
	puts("display: packed pixels, palettes and damage OK");
}
