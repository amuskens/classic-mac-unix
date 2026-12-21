/* MacBox lower screen depths (macbox/basilisk/shadow_expand.h): 1, 2, 4 and
 * 8-bit shadows to 8-bit indexed, RGB555 and xRGB surfaces. Standalone so
 * the same cases can run under Linux user-mode QEMU. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../macbox/basilisk/shadow_expand.h"

enum { MAXW = 131, MAXH = 9, GUARD = 16, POISON = 0xa5 };

static uint32_t seed = 12345;
static unsigned rnd(void)
{
	seed = seed * 1103515245u + 12345u;
	return seed >> 16 & 0xff;
}

/* Independent of the code under test: one pixel at a time from the bits */
static unsigned pixel_at(const uint8_t *row, int x, int bits)
{
	int bit = x * bits;
	return (row[bit >> 3] >> (8 - bits - (bit & 7))) & ((1 << bits) - 1);
}

static uint32_t read_dst(const uint8_t *row, int x, int bytes)
{
	if (bytes == 1) return row[x];
	if (bytes == 2) { uint16_t v; memcpy(&v, row + 2 * x, 2); return v; }
	uint32_t v;
	memcpy(&v, row + 4 * x, 4);
	return v;
}

static int fail(const char *what, int bits, int bytes, int width, int y, int x)
{
	fprintf(stderr, "shadow %d bpp -> %d-byte pixels, width %d: %s at row %d, pixel %d\n",
	        bits, bytes, width, what, y, x);
	return 1;
}

/* Every surface pixel is either still poison (allow_poison) or the colour of
 * the shadow's pixel; everything outside the rows' pixels is untouched. */
static int verify(const shadow_map *m, const uint8_t *shadow, int sstride, const uint8_t *dstbuf,
                  size_t dstlen, int dstride, int width, int height, const uint8_t *written)
{
	const int bits = m->bits, bytes = m->dst_bytes;
	const uint8_t *dst = dstbuf + GUARD;
	for (int y = 0; y < height; y++) {
		const uint8_t *row = dst + y * dstride;
		for (int x = 0; x < width; x++) {
			uint32_t want = m->color[pixel_at(shadow + y * sstride, x, bits)];
			if (bytes == 1) want &= 0xff;
			if (bytes == 2) want &= 0xffff;
			uint32_t poison = bytes == 1 ? POISON : bytes == 2 ? POISON * 0x0101u : POISON * 0x01010101u;
			uint32_t got = read_dst(row, x, bytes);
			if (written && !written[y] && got != poison)
				return fail("unchanged row written", bits, bytes, width, y, x);
			if (got != want && !(written && got == poison))
				return fail("wrong pixel", bits, bytes, width, y, x);
		}
		for (int i = width * bytes; i < dstride; i++)
			if (row[i] != POISON) return fail("row padding written", bits, bytes, width, y, i);
	}
	for (size_t i = 0; i < GUARD; i++)
		if (dstbuf[i] != POISON || dstbuf[dstlen - 1 - i] != POISON)
			return fail("guard bytes written", bits, bytes, width, -1, (int)i);
	return 0;
}

static int check(int bits, int bytes, int width, int height, int pad)
{
	static uint8_t shadow[MAXW * MAXH + 64], prev[sizeof shadow];
	static uint32_t dstmem[(MAXW * 4 + 64) * MAXH / 4 + 2 * GUARD];
	uint8_t *dstbuf = (uint8_t *)dstmem;
	const int sstride = shadow_stride(width, bits);
	const int dstride = (width * bytes + 3 + pad) & ~3;
	const size_t dstlen = (size_t)dstride * height + 2 * GUARD;
	const int n = 1 << bits;

	/* A palette with distinct entries, including both endpoints */
	uint32_t color[256];
	for (int i = 0; i < n; i++)
		color[i] = bytes == 1 ? (uint32_t)(i * 7 + 3) & 0xff
		                      : shadow_pixel(bytes, (uint8_t)(i * 255 / (n - 1)), (uint8_t)(i * 37), (uint8_t)(255 - i));
	shadow_map m;
	shadow_map_set(&m, bits, bytes, color, n);

	for (size_t i = 0; i < sizeof shadow; i++) shadow[i] = (uint8_t)rnd();
	memset(prev, 0, sizeof prev);
	memset(dstbuf, POISON, dstlen);

	/* 1. A forced pass writes every pixel */
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 1) != height)
		return fail("forced pass skipped rows", bits, bytes, width, -1, -1);
	if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, NULL)) return 1;

	/* 2. Nothing changed: nothing is written */
	memset(dstbuf, POISON, dstlen);
	uint8_t written[MAXH] = {0};
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 0) != 0)
		return fail("unchanged screen reported rows", bits, bytes, width, -1, -1);
	if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, written)) return 1;

	/* 3. One pixel changes in one row (first, middle and last pixel in turn);
	 *    a change only in the row's padding bytes (beyond shadow_row_bytes)
	 *    is not a change */
	const int xs[] = {0, width / 2, width - 1};
	for (int k = 0; k < 3; k++) {
		int y = (k * 5 + width) % height, x = xs[k];
		int bit = x * bits;
		shadow[y * sstride + (bit >> 3)] ^= (uint8_t)(1 << (8 - bits - (bit & 7)));
		memset(dstbuf, POISON, dstlen);
		memset(written, 0, sizeof written);
		written[y] = 1;
		if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 0) != 1)
			return fail("one changed row not reported once", bits, bytes, width, y, x);
		if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, written)) return 1;
		uint32_t want = m.color[pixel_at(shadow + y * sstride, x, bits)];
		if (read_dst(dstbuf + GUARD + y * dstride, x, bytes) != (bytes == 1 ? want & 0xff : want))
			return fail("changed pixel not written", bits, bytes, width, y, x);
	}
	for (int i = shadow_row_bytes(width, bits); i < sstride; i++)
		shadow[i] ^= 0xff;		/* row padding bytes */
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 0) != 0)
		return fail("padding change reported", bits, bytes, width, 0, -1);
	/*    The unused low bits of the last pixel byte (a width that does not
	 *    fill it) are compared with the byte, so a change there may count
	 *    as a changed row. It changes no pixel and writes none beyond the
	 *    width. */
	const int used = (width * bits) & 7;
	if (used) {
		int y = height - 1;
		shadow[y * sstride + shadow_row_bytes(width, bits) - 1] ^= (uint8_t)(0xff >> used);
		memset(dstbuf, POISON, dstlen);
		memset(written, 0, sizeof written);
		written[y] = 1;
		if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 0) > 1)
			return fail("padding bits reported as several rows", bits, bytes, width, y, -1);
		if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, written)) return 1;
	}

	/* 4. New colours and a forced pass (a palette change on a direct surface) */
	for (int i = 0; i < n; i++) color[i] = ~color[i];
	shadow_map_set(&m, bits, bytes, color, n);
	memset(dstbuf, POISON, dstlen);
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 1) != height)
		return fail("forced pass skipped rows", bits, bytes, width, -1, -1);
	if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, NULL)) return 1;

	/* 5. Somebody else drew on the surface and the shadow did not change
	 *    (the Linux Terminal's question, ShadowHold in video_shadow.cpp):
	 *    an ordinary pass finds nothing to do and leaves the foreign
	 *    pixels, so the caller must force the next one */
	memset(dstbuf + GUARD, POISON, (size_t)dstride * height);
	memset(written, 0, sizeof written);
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 0) != 0)
		return fail("unchanged screen reported rows", bits, bytes, width, -1, -1);
	if (verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, written)) return 1;
	if (shadow_update(&m, shadow, prev, sstride, dstbuf + GUARD, dstride, width, height, 1) != height)
		return fail("forced pass skipped rows", bits, bytes, width, -1, -1);
	return verify(&m, shadow, sstride, dstbuf, dstlen, dstride, width, height, NULL);
}

int main(void)
{
	/* Known values: the Mac's pixel order and the two direct formats */
	if (shadow_pixel(2, 0xff, 0, 0) != 0x7c00 || shadow_pixel(2, 0, 0xff, 0) != 0x03e0 ||
	    shadow_pixel(2, 0, 0, 0xff) != 0x001f || shadow_pixel(4, 0x12, 0x34, 0x56) != 0x00123456) {
		fputs("shadow_pixel formats wrong\n", stderr);
		return 1;
	}
	if (shadow_stride(640, 1) != 80 || shadow_stride(641, 1) != 84 || shadow_stride(13, 2) != 4 ||
	    shadow_stride(640, 4) != 320 || shadow_stride(7, 8) != 8 || shadow_row_bytes(13, 2) != 4) {
		fputs("shadow_stride wrong\n", stderr);
		return 1;
	}
	{
		/* 1 bpp 0x80 0x01: only the first and the last of 16 pixels set;
		 * 2 bpp 0x1b: values 0, 1, 2, 3; 4 bpp 0x9c: values 9, 12 */
		const uint32_t ident[16] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15};
		const uint8_t one[2] = {0x80, 0x01}, two[1] = {0x1b}, four[1] = {0x9c};
		uint8_t out[16];
		shadow_map m;
		shadow_map_set(&m, 1, 1, ident, 2);
		shadow_expand_span(&m, one, out, 0, 1, 16);
		for (int i = 0; i < 16; i++)
			if (out[i] != (i == 0 || i == 15)) { fputs("1 bpp pixel order wrong\n", stderr); return 1; }
		shadow_map_set(&m, 2, 1, ident, 4);
		shadow_expand_span(&m, two, out, 0, 0, 4);
		if (memcmp(out, "\0\1\2\3", 4)) { fputs("2 bpp pixel order wrong\n", stderr); return 1; }
		shadow_map_set(&m, 4, 1, ident, 16);
		shadow_expand_span(&m, four, out, 0, 0, 2);
		if (out[0] != 9 || out[1] != 12) { fputs("4 bpp pixel order wrong\n", stderr); return 1; }
	}

	const int depths[] = {1, 2, 4, 8}, sizes[] = {1, 2, 4};
	const int widths[] = {1, 2, 3, 7, 8, 9, 13, 15, 16, 17, 31, 32, 33, 63, 64, 65, 100, 127, 128, 129, MAXW};
	int cases = 0;
	for (unsigned d = 0; d < 4; d++)
		for (unsigned s = 0; s < 3; s++)
			for (unsigned w = 0; w < sizeof widths / sizeof widths[0]; w++)
				for (int pad = 0; pad <= 8; pad += 4) {
					if (check(depths[d], sizes[s], widths[w], 1 + (widths[w] + pad) % MAXH, pad)) return 1;
					cases++;
				}
	printf("shadow depth expansion passed (%d cases)\n", cases);
	return 0;
}
