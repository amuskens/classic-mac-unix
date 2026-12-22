/* Standalone so the same cases can run under Linux user-mode QEMU. */
#include <stdio.h>
#include <string.h>
#include "sync_row.h"

/* Full-screen blits and clipped rectangles. Verify untouched margins,
 * differing row pitch, the 32-byte loop boundary and both alignments. */
static int check_copy(int width, int s, int d, int src_stride, int dst_stride)
{
	enum { rows = 4 };
	uint8_t src[1024 * rows + 16], dst[sizeof src], expected[sizeof src];
	for (size_t i = 0; i < sizeof src; i++) src[i] = (uint8_t)(i * 37 + i / 256);
	memset(dst, 0x55, sizeof dst);
	memcpy(expected, dst, sizeof dst);
	for (int y = 0; y < rows; y++)
		for (int x = 0; x < width; x++)
			expected[d + y*dst_stride + x] = src[s + y*src_stride + x];
	copy_indexed_rows(src+s, dst+d, width, rows, src_stride, dst_stride);
	if (!memcmp(expected, dst, sizeof dst)) return 0;
	fprintf(stderr, "copy width %d at %d/%d stride %d/%d failed\n",
	        width, s, d, src_stride, dst_stride);
	return 1;
}

/* The frame buffer fill: every start alignment, the 32-byte loop, the
 * word and byte tails, both guard regions, and zero (memset's dcbz case). */
static int check_fill(int n, int d, uint8_t c)
{
	uint8_t dst[1024 + 16], expected[sizeof dst];
	memset(dst, 0x55, sizeof dst);
	memcpy(expected, dst, sizeof dst);
	for (int i = 0; i < n; i++) expected[d + i] = c;
	fill_uncached(dst + d, c, n);
	if (!memcmp(expected, dst, sizeof dst)) return 0;
	fprintf(stderr, "fill_uncached n=%d at %d value %d failed\n", n, d, c);
	return 1;
}

static int check(int n, int s, int d, int change, const uint8_t *lut)
{
	uint8_t src[1024 + 16], dst[sizeof src], expected[sizeof src];
	memset(dst, 0x55, sizeof dst);
	for (int i = 0; i < n; i++) {
		src[s + i] = lut && i < 16 ? 0 : (uint8_t)(i * 37);
		dst[d + i] = lut ? lut[src[s + i]] : src[s + i];
	}
	if (change >= 0) src[s + change] ^= 0xff;
	if (change == -2)
		for (int i = 0; i < n; i += 7) src[s + i] ^= 0x80;

	/* Independent byte comparison, with damage expanded to the enclosing
	 * block even when only one byte changed. Check both guard regions. */
	memcpy(expected, dst, sizeof dst);
	int lo = -1, hi = -1;
	for (int i = 0; i < n; i++) {
		uint8_t v = lut ? lut[src[s + i]] : src[s + i];
		if (expected[d + i] == v) continue;
		expected[d + i] = v;
		int unit = !lut && i < n / 16 * 16 ? 16 : i < n / 4 * 4 ? 4 : 1;
		if (lo < 0) lo = i / unit * unit;
		hi = i / unit * unit + unit - 1;
	}
	int first = -1, last = -1;
	int changed = lut ? sync_mapped_row(src + s, dst + d, n, lut, &first, &last)
	                  : sync_row(src + s, dst + d, n, &first, &last);
	if (lut && !memcmp(dst, expected, sizeof dst)) {
		memset(dst, 0x55, sizeof dst);
		sync_mapped_row(src + s, dst + d, n, lut, NULL, NULL);
	}
	if (changed == (lo >= 0) && first == lo && last == hi &&
	    !memcmp(dst, expected, sizeof dst)) return 0;
	fprintf(stderr, "sync_row n=%d src=%d dst=%d change=%d got %d [%d,%d], expected [%d,%d]\n",
	        n, s, d, change, changed, first, last, lo, hi);
	return 1;
}

/* Cross the DBRA wrap with a nonuniform repeated word, then exercise
 * all source and destination indices and a three-byte tail. */
static int check_long_mapped(void)
{
	enum { split = 65536 * 4, n = split + 259 };
	static uint8_t src[n], dst[n], lut[256];
	for (int i = 0; i < 256; i++) lut[i] = (uint8_t)(i * 73 + 129);
	for (int i = 0; i < n; i++) src[i] = i < split ? (i & 3) * 85 : (uint8_t)i;
	sync_mapped_row(src, dst, n, lut, NULL, NULL);
	for (int i = 0; i < n; i++)
		if (dst[i] != lut[src[i]]) return 1;
	dst[split + 1] ^= 0x80;
	dst[n - 1] ^= 0x80;
	int first = -1, last = -1;
	if (!sync_mapped_row(src, dst, n, lut, &first, &last) ||
	    first != split || last != n - 1) return 1;
	for (int i = 0; i < n; i++)
		if (dst[i] != lut[src[i]]) return 1;
	return 0;
}

int main(void)
{
	if (check_long_mapped()) {
		fputs("long mapped row or damage bounds failed\n", stderr);
		return 1;
	}
	uint8_t lut[256];
	for (int i = 0; i < 256; i++) lut[i] = (i ^ 0x5d) & 127;
	for (int s = 1; s <= 4; s++)
		for (int d = 1; d <= 4; d++) {
			for (int n = 0; n <= 1000; n += n < 80 ? 1 : 37)
				if (check_fill(n, d + s * 4, 0) || check_fill(n, d + s * 4, 0xa7)) return 1;
			if (check_copy(640, s, d, 641, 643)) return 1;
			const int spans[] = {0, 1, 31, 32, 33, 64, 160, 639, 640, 800, 1024};
			for (unsigned i = 0; i < sizeof spans / sizeof spans[0]; i++) {
				int n = spans[i];
				if (check_copy(n, s, d, n, n) || check_copy(n, s, d, n, 1024) ||
				    check_copy(n, s, d, 1024, n) || check_copy(n, s, d, 1024, 1024))
					return 1;
			}
			for (int n = 0; n <= 65; n++)
				for (int change = -2; change < n; change++)
					if (check(n, s, d, change, NULL) || check(n, s, d, change, lut)) return 1;
			const int widths[] = {639, 640, 800, 1024};
			for (unsigned i = 0; i < sizeof widths / sizeof widths[0]; i++) {
				int n = widths[i];
				if (check(n, s, d, -2, NULL) || check(n, s, d, n - 1, NULL) ||
				    check(n, s, d, -2, lut) || check(n, s, d, n - 1, lut)) return 1;
			}
		}
	puts("sync_row pixels, damage bounds and frame buffer fill passed");
	return 0;
}
