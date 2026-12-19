/* Included by finder.c. Read pre-rendered glyphs directly from program
 * text. Measuring and painting use the same integer advances. */
typedef struct {
	uint16_t offset;
	int8_t left, top;
	uint8_t width, height, advance;
} FinderGlyph;
#include "finder_font_data.h"

static int finder_label(Surface *s, int x, int baseline, const char *text, int fg)
{
	if (text_size == 2)
		return s ? gfx_text(s, x, baseline, text, fg, 0) : gfx_text_width(text, 0);
	const FinderGlyph *font = text_size == 3 ? finder_16 : finder_22;
	while (*text) {
		unsigned ch = (unsigned char)*text++;
		/* Match the ROM renderer's MacRoman and UTF-8 trademark handling. */
		if (ch == 0xe2 && (unsigned char)text[0] == 0x84 && (unsigned char)text[1] == 0xa2) {
			ch = 0xaa;
			text += 2;
		}
		const FinderGlyph *g = font + ((ch < 32 ? '?' : ch) - 32);
		if (s) {
			int left = x + g->left, top = baseline + g->top;
			Rect r = rect_isect(s->clip, rect_make(left, top, g->width, g->height));
			int stride = (g->width + 7) / 8;
			for (int y = r.y0; y < r.y1; y++) {
				const uint8_t *row = finder_bits + g->offset + (y - top) * stride;
				uint8_t *dst = s->pix + y * s->stride;
				for (int i = r.x0; i < r.x1; i++) {
					int bit = i - left;
					if (row[bit / 8] & (128 >> (bit % 8))) dst[i] = fg;
				}
			}
		}
		x += g->advance;
	}
	return x;
}

static int finder_width(const char *text) { return finder_label(NULL, 0, 0, text, 0); }

static void finder_fit(char *out, const char *text, int width)
{
	if (text_size == 2) { fit(out, text, width); return; }
	snprintf(out, 256, "%s", text);
	if (finder_width(out) <= width) return;
	int room = width - finder_width("...");
	if (room < 0) { *out = 0; return; }
	int n = strlen(out);
	if (n > 252) n = 252;
	out[n] = 0;
	while (n && finder_width(out) > room) out[--n] = 0;
	strcpy(out + n, "...");
}
