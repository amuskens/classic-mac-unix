/* Standalone so the same cases can run under Linux user-mode QEMU. */
#include <stdio.h>
#include <string.h>
#include "sync_row.h"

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

int main(void)
{
	uint8_t lut[256];
	for (int i = 0; i < 256; i++) lut[i] = (i ^ 0x5d) & 127;
	for (int s = 1; s <= 4; s++)
		for (int d = 1; d <= 4; d++) {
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
	puts("sync_row pixels and damage bounds passed");
	return 0;
}
