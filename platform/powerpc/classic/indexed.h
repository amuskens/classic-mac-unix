/* Match wm.c's direct-color conversion on an 8-bit desktop. */
#pragma once
#include <stdint.h>

static uint8_t indexed_color(uint32_t v)
{
	int r = v >> 16, g = (v >> 8) & 255, b = v & 255;
	int k = (5 - (r + 25) / 51) * 36 + (5 - (g + 25) / 51) * 6 + 5 - (b + 25) / 51;
	if (k == 215)
		k = 255;
	if (r == g && g == b) {
		int level = (255 - r + 8) / 17;
		if (level % 3)
			k = 244 + level - level / 3;
	}
	return k;
}

static inline void index_row(uint8_t *dst, const uint32_t *src, unsigned count)
{
    uint32_t previous = ~0u;
    uint8_t k = 0;
    for (unsigned i = 0; i < count; ++i) {
        uint32_t v = src[i] & 0xffffff;
        if (v != previous) {
            k = indexed_color(v);
            previous = v;
        }
        dst[i] = k;
    }
}
