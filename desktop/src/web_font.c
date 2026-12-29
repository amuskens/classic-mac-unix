/*
 * web_font.c - the faces Expedition draws pages in besides the desktop's
 * own font (web.h, docs/expedition.md).
 *
 * Expedition Serif and Mono at the body size and the big size, and
 * Expedition Sans at the big size: 1-bit strikes of MacRoman made from
 * the Liberation fonts by desktop/tools/mkwebfont.py and kept in the
 * program text. Body text in sans is the desktop's font (gfx.c), which is
 * the Mac's Geneva where the ROM is at hand. Measuring and drawing go by
 * the same whole-pixel advances. Integer arithmetic only.
 */
#include <stdint.h>
#include <string.h>
#include "web.h"

typedef struct {
	uint16_t offset;	/* into the face's bits: rows of whole bytes */
	int8_t left, top;	/* from the pen at the baseline */
	uint8_t width, height, advance;
} WebGlyph;
#include "web_font_data.h"

typedef struct { const WebGlyph *g; const uint8_t *bits; } Face;

#define FACE(name) { name, name##_bits }
/* In the order of web_face: family, then big, then bold. */
static const Face faces[WEB_FACES] = {
	{ NULL, NULL }, { NULL, NULL }, FACE(sans_24), FACE(sans_bold_24),
	FACE(serif_13), FACE(serif_bold_13), FACE(serif_24), FACE(serif_bold_24),
	FACE(mono_12), FACE(mono_bold_12), FACE(mono_24), FACE(mono_bold_24),
};

int web_face_bundled(int face) { return face > 0 && face < WEB_FACES && faces[face].g; }

void web_face_widths(int face, uint8_t cw[256])
{
	memset(cw, 0, 256);
	if (!web_face_bundled(face)) return;
	for (int c = 32; c < 256; c++) cw[c] = faces[face].g[c - 32].advance;
}

/* Set bits, the leftmost the top one, from dst on. */
static inline void put_bits(uint8_t *dst, uint32_t bits, uint8_t ink)
{
	while (bits) {
		int i = __builtin_clz(bits);
		dst[i] = ink;
		bits &= 0x7fffffffu >> i;
	}
}

int web_face_draw(Surface *s, int face, int x, int base, const unsigned char *t, int n, uint8_t ink, const uint8_t *cw)
{
	if (!web_face_bundled(face)) return x;
	const Face *f = &faces[face];
	for (int i = 0; i < n; x += cw[t[i++]]) {
		if (t[i] <= ' ' || x >= s->clip.x1) {
			if (x >= s->clip.x1) {
				while (i < n) x += cw[t[i++]];
				return x;
			}
			continue;
		}
		const WebGlyph *g = &f->g[t[i] - 32];
		int left = x + g->left, top = base + g->top;
		Rect r = rect_isect(s->clip, rect_make(left, top, g->width, g->height));
		if (rect_empty(r)) continue;
		int stride = (g->width + 7) >> 3, skip = r.x0 - left;
		uint32_t mask = ~0u << (32 - (r.x1 - r.x0));
		const uint8_t *row = f->bits + g->offset + (r.y0 - top) * stride;
		uint8_t *dst = s->pix + (size_t)r.y0 * s->stride + r.x0;
		for (int y = r.y0; y < r.y1; y++, row += stride, dst += s->stride) {
			uint32_t bits = 0;
			for (int k = 0; k < stride; k++) bits |= (uint32_t)row[k] << (24 - 8 * k);
			put_bits(dst, (bits << skip) & mask, ink);
		}
	}
	return x;
}
