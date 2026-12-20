#include "display.h"
#include "wm.h"
#include <string.h>

/* Classic Macintosh 4-bit system palette in hardware index order. */
static const uint8_t system16[16][3] = {
	{255,255,255}, {252,243,5}, {255,100,2}, {221,8,6},
	{242,8,132}, {70,0,165}, {0,0,212}, {2,171,234},
	{31,183,20}, {0,100,18}, {86,44,5}, {144,113,58},
	{192,192,192}, {128,128,128}, {64,64,64}, {0,0,0}
};

static int nearest16(int r, int g, int b)
{
	int best = 0, distance = 3 * 256 * 256;
	for (int k = 0; k < 16; k++) {
		int dr = r - system16[k][0], dg = g - system16[k][1], db = b - system16[k][2];
		int delta = dr * dr + dg * dg + db * db;
		if (delta < distance) {
			distance = delta;
			best = k;
		}
	}
	return best;
}

void display_init(Display *d, int bits, int gray, int reverse)
{
	static const uint8_t bayer[] = {0,8,2,10, 12,4,14,6, 3,11,1,9, 15,7,13,5};
	int last = (1 << bits) - 1;
	d->bits = bits;
	d->gray = bits <= 2 || gray;
	if (d->gray) {
		for (int i = 0; i <= last; i++)
			memset(d->rgb[reverse ? last-i : i], 255 - i * 255 / last, 3);
	} else if (bits == 4)
		memcpy(d->rgb, system16, sizeof system16);
	else
		memcpy(d->rgb, desk_palette, sizeof d->rgb);

	for (int i = 0; i < 256; i++) {
		int r = desk_palette[i][0], g = desk_palette[i][1], b = desk_palette[i][2];
		int lum = (77*r + 150*g + 29*b + 128) >> 8;
		int index = bits == 4 && !d->gray ? nearest16(r,g,b) : i;
		for (int p = 0; p < 16; p++) {
			if (d->gray) {
				/* Half-step thresholds keep both endpoints exact. */
				int ink = (255 - lum) * last;
				index = bits == 1 ? ink * 32 > (2*bayer[p]+1) * 255 : (ink + 127) / 255;
				if (reverse) index = last - index;
			}
			d->map[p][i] = index;
			if (bits == 1) {
				if (!(p & 3)) d->mono[p/4][i] = 0;
				if (index) d->mono[p/4][i] |= 0x88 >> (p & 3);
			}
		}
	}
}

/* Keep the tagged RGB plane intact for RFB and cursor restoration. Only
 * the final hardware write uses RGB555. Palette entries are prepacked. */
void display_present_rgb555(const Surface *src, const uint32_t *rgb, const uint32_t palette[256],
                            uint8_t *dst, int stride, Rect r)
{
	r = rect_isect(r, rect_make(0, 0, src->w, src->h));
	if (rect_empty(r)) return;
	for (int y = r.y0; y < r.y1; y++) {
		const uint8_t *s = src->pix + y * src->stride;
		const uint32_t *row = rgb + y * src->w;
		uint16_t *d = (uint16_t *)(dst + y * stride);
		for (int x = r.x0; x < r.x1; x++)
			d[x] = s[x] == WM_DIRECT && row[x] ? display_rgb555(row[x]) : palette[s[x]];
	}
}

/* macfb stores the left pixel in the most significant bits. Rebuild the
 * entire boundary byte from the shadow, including on narrow cursor damage. */
void display_present(const Display *d, const Surface *src, uint8_t *dst, int stride, Rect r)
{
	r = rect_isect(r, rect_make(0, 0, src->w, src->h));
	if (rect_empty(r)) return;
	int bits = d->bits;
	if (bits == 8 && !d->gray) {
		/* Native palette order. Leave padding and neighboring pixels alone. */
		for (int y = r.y0; y < r.y1; y++)
			memcpy(dst + y * stride + r.x0, src->pix + y * src->stride + r.x0, r.x1 - r.x0);
		return;
	}
	int group = 8 / bits;
	for (int y = r.y0; y < r.y1; y++) {
		const uint8_t *s = src->pix + y * src->stride;
		uint8_t *out = dst + y * stride + r.x0 / group;
		const uint8_t (*map)[256] = d->map + (y & 3) * 4;
		int x = r.x0 & -group;
		if (bits == 1) {
			/* The 68030 otherwise needs a variable shift and a phase
			 * calculation for every pixel of the compact Mac display. */
			const uint8_t *m = d->mono[y & 3];
			for (; x < r.x1 && x + 8 <= src->w; x += 8)
				*out++ = (m[s[x]] & 128) | (m[s[x+1]] & 64) | (m[s[x+2]] & 32) | (m[s[x+3]] & 16) |
					 (m[s[x+4]] & 8) | (m[s[x+5]] & 4) | (m[s[x+6]] & 2) | (m[s[x+7]] & 1);
		} else if (bits == 2) {
			const uint8_t *m = d->map[0];
			for (; x < r.x1 && x + 4 <= src->w; x += 4)
				*out++ = m[s[x]] << 6 | m[s[x+1]] << 4 | m[s[x+2]] << 2 | m[s[x+3]];
		} else if (bits == 4) {
			const uint8_t *m = d->map[0];
			for (; x < r.x1 && x + 2 <= src->w; x += 2)
				*out++ = m[s[x]] << 4 | m[s[x+1]];
		} else {
			const uint8_t *m = d->map[0];
			for (; x < r.x1; x++) *out++ = m[s[x]];
		}
		/* Partial final byte at odd display widths. */
		for (; x < r.x1; x += group) {
			unsigned byte = 0;
			for (int j = 0; j < group && x+j < src->w; j++)
				byte |= map[(x+j)&3][s[x+j]] << (8 - bits*(j+1));
			*out++ = byte;
		}
	}
}
