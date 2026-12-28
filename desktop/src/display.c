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

/* Some Power Macs keep the 16 console colors and a gray ramp
 * from index 16 to 255. Only use this when explicitly requested. Keep the
 * Mac palette in shared surfaces and translate at the last hardware copy. */
static uint8_t console_gray(int v)
{
	/* Slot 15 is white on both the Quicksilver and OpenBIOS VGA.
	 * The latter can leave slot 255 black. Keep shadows neutral. */
	if (v == 255) return 15;
	return v < 8 ? 0 : v < 16 ? 16 : v;
}

static uint8_t console_mix(const uint8_t rgb[3], unsigned phase)
{
	int hi = 0, lo = 0;
	for (int k = 1; k < 3; k++) {
		if (rgb[k] > rgb[hi]) hi = k;
		if (rgb[k] < rgb[lo]) lo = k;
	}
	if (hi == lo) return console_gray(rgb[0]);

	/* Approximate linear light by squaring. A primary accounts for the
	 * strongest channel, a secondary for the next, then a neutral for
	 * the common component. Console RGB bits are 4, 2, 1 plus bright 8. */
	int mid = 3 - hi - lo;
	int a = rgb[hi] * rgb[hi], b = rgb[mid] * rgb[mid], c = rgb[lo] * rgb[lo];
	int bright = rgb[hi] > 204;
	int base = bright ? 51*51 : 0;
	int span = (bright ? 255*255 : 204*204) - base;
	unsigned total = ((a - c) * 64 + span / 2) / span;
	if (total > 64) total = 64;
	unsigned first = ((a - b) * total + (a - c) / 2) / (a - c);
	if (phase < first) return (4 >> hi) | (bright << 3);
	if (phase < total) return (7 ^ (4 >> lo)) | (bright << 3);

	/* Integer square root rounded to nearest, only during setup. */
	int power = (c * 64 - base * (int)total) / (64 - (int)total);
	int v = 0;
	while (v < 255 && v * (v + 1) < power) v++;
	return console_gray(v);
}

void display_console_init(ConsolePalette *p)
{
	static const uint8_t order[64] = {
		 0,48,12,60, 3,51,15,63, 32,16,44,28,35,19,47,31,
		 8,56, 4,52,11,59, 7,55, 40,24,36,20,43,27,39,23,
		 2,50,14,62, 1,49,13,61, 34,18,46,30,33,17,45,29,
		10,58, 6,54, 9,57, 5,53, 42,26,38,22,41,25,37,21
	};
	for (int i = 0; i < 256; i++)
		for (int j = 0; j < 64; j++)
			p->map[j][i] = console_mix(desk_palette[i], order[j]);
}

void display_init(Display *d, int bits, int gray, int reverse)
{
	static const uint8_t bayer[] = {0,8,2,10, 12,4,14,6, 3,11,1,9, 15,7,13,5};
	int last = (1 << bits) - 1;
	d->console = NULL;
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
void display_present_rgb555(const Surface *src, const uint16_t *rgb, const uint32_t palette[256],
                            uint8_t *dst, int stride, Rect r)
{
	r = rect_isect(r, rect_make(0, 0, src->w, src->h));
	if (rect_empty(r)) return;
	for (int y = r.y0; y < r.y1; y++) {
		const uint8_t *s = src->pix + y * src->stride;
		uint16_t *d = (uint16_t *)(dst + y * stride);
		if (!rgb) {
			for (int x = r.x0; x < r.x1; x++) d[x] = palette[s[x]];
			continue;
		}
		const uint16_t *row = rgb + y * src->w;
		for (int x = r.x0; x < r.x1; x++)
			d[x] = s[x] == WM_DIRECT && row[x] ? row[x] & 0x7fff : palette[s[x]];
	}
}

/* One row of the 1-bit copy: `groups` whole bytes from eight pixels each.
 * Eight table lookups make one byte, about 216 cycles on a 16 MHz 68030
 * and 0.3 s for a 512x342 screen. Along one row the same eight pixels
 * give the same byte wherever they are (the dither depends only on the
 * row and on the place in the byte), and a row of desktop pattern, of
 * window white or of a title bar repeats them. So after each byte, the
 * groups that follow with the same eight pixels get the same byte: two
 * long compares and a store in a loop that fits the registers. It is a
 * function of its own for that reason; inline in display_present() the
 * compiler kept the loop's values on the stack and the saving was a
 * third instead of four fifths. The compares cost a row without repeats
 * about a tenth more.
 * display_runs 0 gives the plain copy (DESK_NO_PRESENT_RUNS,
 * /etc/desk/no-present-runs). */
int display_runs = 1;

/* Four pixels at any address: one move on a 68020 or later, byte loads
 * where the processor needs alignment. (memcpy() here became a library
 * call with -Os on one m68k compiler.) */
typedef uint32_t __attribute__((may_alias, aligned(1))) unaligned32;
static inline uint32_t four(const uint8_t *p)
{
	return *(const unaligned32 *)p;
}

static __attribute__((noinline)) void mono_row(const uint8_t *m, const uint8_t *p, uint8_t *out, int groups)
{
	const uint8_t *end = p + 8 * groups;
	int runs = display_runs;
	while (p < end) {
		uint8_t v = (m[p[0]] & 128) | (m[p[1]] & 64) | (m[p[2]] & 32) | (m[p[3]] & 16) |
		            (m[p[4]] & 8) | (m[p[5]] & 4) | (m[p[6]] & 2) | (m[p[7]] & 1);
		*out++ = v;
		if (runs) {
			uint32_t a = four(p), b = four(p + 4);
			p += 8;
			while (p < end && four(p) == a && four(p + 4) == b) {
				*out++ = v;
				p += 8;
			}
		} else
			p += 8;
	}
}

/* macfb stores the left pixel in the most significant bits. Rebuild the
 * entire boundary byte from the shadow, including on narrow cursor damage. */
void display_present(const Display *d, const Surface *src, uint8_t *dst, int stride, Rect r)
{
	r = rect_isect(r, rect_make(0, 0, src->w, src->h));
	if (rect_empty(r)) return;
	int bits = d->bits;
	if (bits == 8 && d->console) {
		for (int y = r.y0; y < r.y1; y++) {
			const uint8_t *in = src->pix + y * src->stride;
			uint8_t *out = dst + y * stride;
			const uint8_t (*phase)[256] = d->console->map + (y & 7) * 8;
			for (int x = r.x0; x < r.x1; x++)
				out[x] = phase[x & 7][in[x]];
		}
		return;
	}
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
			 * calculation for every pixel of the compact Mac display.
			 * Whole bytes here; an odd width's last byte below. */
			int groups = (r.x1 - x + 7) / 8, whole = (src->w - x) / 8;
			if (groups > whole) groups = whole;
			if (groups > 0) {
				mono_row(d->mono[y & 3], s + x, out, groups);
				out += groups;
				x += groups * 8;
			}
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
