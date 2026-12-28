#include "display.h"
#include "wm.h"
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
static void check_console(void)
{
	ConsolePalette p;
	display_console_init(&p);
	Display d;
	display_init(&d, 8, 0, 0);
	assert(!d.console);
	d.console = &p;
	for (int phase = 0; phase < 64; phase++) {
		const uint8_t *map = p.map[phase];
		assert(map[C_WHITE] == 15 && map[C_BLACK] == 0);
		assert(map[35] == 12 && map[185] == 10 && map[210] == 9);
		assert(map[180] == 11 && map[30] == 13 && map[5] == 14);
		for (int i = 0; i < 256; i++) {
			const uint8_t *rgb = desk_palette[i];
			if (rgb[0] == rgb[1] && rgb[0] == rgb[2])
				assert(map[i] == (rgb[0] == 255 ? 15 : rgb[0]));
			assert(map[i] != 255);
		}
	}
	/* Half-intensity red produces a quarter of the primary's light. */
	int red = palette_nearest(102, 0, 0), lit = 0;
	for (int phase = 0; phase < 64; phase++) {
		uint8_t value = p.map[phase][red];
		assert(value == 0 || value == 4);
		lit += value == 4;
	}
	assert(lit == 16);
	/* Every index at every dither phase, clipped damage with padding. */
	Surface s;
	uint8_t pixels[8][19], out[8][23];
	surface_init(&s, pixels[0], 17, 8, 19);
	for (int i = 0; i < 256; i++) {
		memset(pixels, i, sizeof pixels);
		memset(out, 0x5a, sizeof out);
		display_present(&d, &s, out[0], 23, rect_make(3, -1, 4, 12));
		display_present(&d, &s, out[0], 23, rect_make(7, 0, 14, 8));
		for (int y = 0; y < 8; y++)
			for (int x = 0; x < 23; x++)
				assert(out[y][x] == (x >= 3 && x < 17 ? p.map[y*8+(x&7)][i] : 0x5a));
	}
	display_init(&d, 8, 0, 0);
	assert(!d.console);
}

static void check_rgb555(void)
{
	/* Every 16-bit Mac pixel survives the compositor's RGB expansion. */
	for (unsigned i = 0; i < 32768; i++) {
		unsigned r = i >> 10, g = (i >> 5) & 31, b = i & 31;
		uint32_t rgb = ((r * 255 / 31) << 16) | ((g * 255 / 31) << 8) | (b * 255 / 31);
		assert(display_rgb555(0x1000000 | rgb) == i);
		/* and wm.c's expansion of a stored RGB555 pixel */
		assert(display_rgb555(wm_rgb555_to_rgb(i)) == i);
	}
	uint8_t indices[2][7] = {
		{WM_DIRECT, WM_DIRECT, WM_DIRECT, WM_DIRECT, WM_DIRECT},
		{C_WHITE, C_BLACK, WM_DIRECT, C_WHITE, WM_DIRECT}
	};
	/* wm_rgb16: 0x8000 marks a direct pixel, so black is 0x8000 */
	const uint16_t rgb[2][5] = {
		{0xfc00, 0x83e0, 0x801f, 0x8000, 0xffff},
		{0, 0, 0, 0xfc00, 0xc210}
	};
	uint32_t palette[256] = {0};
	palette[C_WHITE] = display_rgb555(0xffffff);
	palette[WM_DIRECT] = 0x1234; /* a native pixel with the same index */
	Surface s;
	surface_init(&s, indices[0], 5, 2, 7);
	uint16_t dst[2][8];
	memset(dst, 0xa5, sizeof dst);
	display_present_rgb555(&s, rgb[0], palette, (uint8_t *)dst, sizeof dst[0], rect_make(-1,-1,8,4));
	const uint16_t expected[2][8] = {
		{0x7c00, 0x03e0, 0x001f, 0, 0x7fff, 0xa5a5, 0xa5a5, 0xa5a5},
		{0x7fff, 0, 0x1234, 0x7fff, 0x4210, 0xa5a5, 0xa5a5, 0xa5a5}
	};
	assert(!memcmp(dst, expected, sizeof dst));
	/* The cursor obscures just one tagged pixel, then reveals it again. */
	indices[0][1] = C_BLACK;
	indices[0][2] = C_WHITE;
	display_present_rgb555(&s, rgb[0], palette, (uint8_t *)dst, sizeof dst[0], rect_make(1,0,1,1));
	assert(!dst[0][1] && dst[0][2] == 0x001f);
	indices[0][1] = WM_DIRECT;
	display_present_rgb555(&s, rgb[0], palette, (uint8_t *)dst, sizeof dst[0], rect_make(1,0,1,1));
	assert(!memcmp(dst, expected, sizeof dst));
	/* No direct-colour window yet: no plane, every pixel by palette */
	display_present_rgb555(&s, NULL, palette, (uint8_t *)dst, sizeof dst[0], rect_make(0,0,5,2));
	assert(dst[0][0] == 0x1234 && dst[1][0] == 0x7fff && !dst[1][1] && dst[1][2] == 0x1234 && dst[0][5] == 0xa5a5);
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

/* The 1-bit copy reuses the byte of a repeated group of eight pixels
 * (display_runs). It must give exactly the bytes of the plain copy: for
 * desktop pattern, flat areas, noise and mixtures, at odd widths and for
 * any damage rectangle, and it must leave the same bytes alone. */
static void check_runs(void)
{
	enum { W = 147, H = 9, STRIDE = 151, OUT = 24 };
	static uint8_t pixels[H][STRIDE], plain[H][OUT], fast[H][OUT];
	unsigned seed = 12345;
	for (int reverse = 0; reverse < 2; reverse++) {
		Display d;
		Surface s;
		display_init(&d, 1, 1, reverse);
		surface_init(&s, pixels[0], W, H, STRIDE);
		for (int round = 0; round < 400; round++) {
			for (int y = 0; y < H; y++)
				for (int x = 0; x < W; x++) {
					seed = seed * 1103515245u + 12345u;
					int kind = (round + y) % 5, v = (seed >> 16) & 255;
					pixels[y][x] = kind == 0 ? ((x + y) & 1 ? C_BLACK : C_WHITE) :	/* desktop pattern */
					               kind == 1 ? C_GRAY4 :				/* flat, dithered */
					               kind == 2 ? v :					/* noise */
					               kind == 3 ? (x / 24 & 1 ? C_WHITE : v & 1 ? C_GRAY3 : C_GRAY5) :
					               (x % 16 < 8 ? C_WHITE : C_BLACK);		/* byte stripes */
				}
			seed = seed * 1103515245u + 12345u;
			int x0 = (int)(seed >> 16) % (W + 8) - 4, y0 = (int)(seed >> 8) % (H + 2) - 1;
			seed = seed * 1103515245u + 12345u;
			Rect r = rect_make(x0, y0, 1 + (seed >> 16) % (W + 8), 1 + (seed >> 8) % (H + 1));
			if (!round) r = rect_make(0, 0, W, H);
			memset(plain, 0x5a, sizeof plain);
			memset(fast, 0x5a, sizeof fast);
			display_runs = 0;
			display_present(&d, &s, plain[0], OUT, r);
			display_runs = 1;
			display_present(&d, &s, fast[0], OUT, r);
			assert(!memcmp(plain, fast, sizeof plain));
		}
	}
	/* The reuse must not carry over from one row to the next: the same
	 * pixels dither differently there. */
	Display d;
	Surface s;
	display_init(&d, 1, 1, 0);
	surface_init(&s, pixels[0], 16, 4, STRIDE);
	for (int y = 0; y < 4; y++) memset(pixels[y], C_GRAY4, 16);
	display_present(&d, &s, fast[0], OUT, rect_make(0, 0, 16, 4));
	for (int y = 0; y < 4; y++) {
		assert(fast[y][0] == d.mono[y][C_GRAY4] && fast[y][1] == fast[y][0]);
	}
	assert(fast[0][0] != fast[1][0] || fast[1][0] != fast[2][0] || fast[2][0] != fast[3][0]);
}

int main(void)
{
	palette_init();
	check_damage();
	check_console();
	check_rgb555();
	check(1,1,0);
	check(1,1,1);
	check(2,1,0);
	check(4,1,0);
	check(4,0,0);
	check(8,1,0);
	check(8,0,0);
	check_runs();
	puts("display: packed pixels, palettes, console dithering, RGB555, damage and 1-bit runs OK");
}
