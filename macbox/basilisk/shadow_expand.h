/*
 *  shadow_expand.h - screen depths below the surface's own (video_shadow.cpp,
 *  docs/desktop.md "Lower screen depths")
 *
 *  At 1, 2, 4 (or 8) bits per pixel QuickDraw draws into a private "shadow"
 *  buffer of packed, Mac-order pixels (the leftmost pixel in the high bits of
 *  the first byte). This file turns changed parts of the shadow into pixels
 *  of the real surface: 8-bit indexed, 16-bit RGB555 or 32-bit xRGB.
 *
 *  Plain C with no macbox dependencies, so the host tests build it as it is
 *  (desktop/src/test_shadow_expand.c, make -C desktop test). The only
 *  CPU-specific part is the row comparison, which is the desktop's
 *  sync_row() (portable C beside an m68k loop; docs/desktop-portability.md).
 *
 *  Contract:
 *   - "prev" is a private copy of the shadow with the same row pitch. A row
 *     is compared with it and changed groups are copied into it in one pass;
 *     the surface is then written from prev, never from the shadow again, so
 *     the Mac may draw during a pass. A change that lands after its group was
 *     compared is found by the next pass.
 *   - Only the pixels of a row's width are written to the surface: the
 *     padding bits of an odd width and the surface's row padding are left
 *     alone.
 *   - Surface pixels are stored as native-endian values of dst_bytes bytes.
 *     Rows of 16- and 32-bit surfaces must be aligned to their pixel size.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_SHADOW_EXPAND_H
#define MACBOX_SHADOW_EXPAND_H

#include <stdint.h>
#include <string.h>
#include "../../desktop/src/sync_row.h"

typedef uint16_t shadow_u16 __attribute__((may_alias));
typedef uint32_t shadow_u32 __attribute__((may_alias));

typedef struct shadow_map {
	int bits;		/* shadow depth: 1, 2, 4 or 8 */
	int dst_bytes;		/* bytes per surface pixel: 1, 2 or 4 */
	uint32_t color[256];	/* surface pixel for each shadow pixel value */
	uint8_t wide[256][8];	/* 8-bit surfaces: the pixels of one shadow byte */
} shadow_map;

/* The surface's pixel for a colour: RGB555 or xRGB, as QuickDraw stores a
 * direct pixel. (An indexed surface takes index numbers, not colours.) */
static inline uint32_t shadow_pixel(int dst_bytes, uint8_t r, uint8_t g, uint8_t b)
{
	if (dst_bytes == 2)
		return (uint32_t)(r >> 3) << 10 | (uint32_t)(g >> 3) << 5 | (uint32_t)(b >> 3);
	return (uint32_t)r << 16 | (uint32_t)g << 8 | b;
}

/* Bytes of a shadow row that hold pixels */
static inline int shadow_row_bytes(int width, int bits)
{
	return (width * bits + 7) >> 3;
}

/* Row pitch of a shadow at this depth: a multiple of 4, as QuickDraw likes */
static inline int shadow_stride(int width, int bits)
{
	return ((width * bits + 31) >> 5) << 2;
}

/* color[0 .. n-1] are the surface pixels for shadow values 0 .. n-1 (the
 * rest become 0). Call again whenever the colours change. */
static inline void shadow_map_set(shadow_map *m, int bits, int dst_bytes, const uint32_t *color, int n)
{
	m->bits = bits;
	m->dst_bytes = dst_bytes;
	for (int i = 0; i < 256; i++)
		m->color[i] = i < n ? color[i] : 0;
	if (dst_bytes != 1 || bits == 8)
		return;
	const int per_byte = 8 / bits, mask = (1 << bits) - 1;
	for (int b = 0; b < 256; b++)
		for (int k = 0; k < per_byte; k++)
			m->wide[b][k] = (uint8_t)m->color[(b >> (8 - bits * (k + 1))) & mask];
}

/* One pixel at a time: the last byte of an odd width */
static inline void shadow_expand_pixels(const shadow_map *m, unsigned byte, uint8_t *dst, int px, int count)
{
	const int bits = m->bits, mask = (1 << bits) - 1;
	for (int k = 0; k < count; k++, px++) {
		uint32_t c = m->color[(byte >> (8 - bits * (k + 1))) & mask];
		if (m->dst_bytes == 1) dst[px] = (uint8_t)c;
		else if (m->dst_bytes == 2) ((shadow_u16 *)dst)[px] = (uint16_t)c;
		else ((shadow_u32 *)dst)[px] = c;
	}
}

/* Whole shadow bytes i..end-1 through the colour table, for surface pixels
 * of type T: constant shifts and no test inside the loops */
#define SHADOW_SPAN(T) do { \
	T *d = (T *)dst; \
	const uint32_t *c = m->color; \
	switch (m->bits) { \
	case 8: \
		for (; i < end; i++) d[i] = (T)c[src[i]]; \
		break; \
	case 4: \
		for (; i < end; i++) { \
			unsigned b = src[i]; \
			d[2 * i] = (T)c[b >> 4]; d[2 * i + 1] = (T)c[b & 15]; \
		} \
		break; \
	case 2: \
		for (; i < end; i++) { \
			unsigned b = src[i]; \
			T *q = d + 4 * i; \
			q[0] = (T)c[b >> 6]; q[1] = (T)c[(b >> 4) & 3]; \
			q[2] = (T)c[(b >> 2) & 3]; q[3] = (T)c[b & 3]; \
		} \
		break; \
	default: \
		for (; i < end; i++) { \
			unsigned b = src[i]; \
			T *q = d + 8 * i; \
			q[0] = (T)c[b >> 7]; q[1] = (T)c[(b >> 6) & 1]; \
			q[2] = (T)c[(b >> 5) & 1]; q[3] = (T)c[(b >> 4) & 1]; \
			q[4] = (T)c[(b >> 3) & 1]; q[5] = (T)c[(b >> 2) & 1]; \
			q[6] = (T)c[(b >> 1) & 1]; q[7] = (T)c[b & 1]; \
		} \
	} \
} while (0)

/* Shadow bytes first..last (inclusive) of one row to the surface row dst,
 * which starts at the row's first pixel. An 8-bit surface takes the pixels
 * of a whole shadow byte from the table in one or two moves. */
static inline void shadow_expand_span(const shadow_map *m, const uint8_t *src, uint8_t *dst,
                                      int first, int last, int width)
{
	const int per_byte = 8 / m->bits;
	const int whole = width / per_byte;	/* shadow bytes with all their pixels on the screen */
	int end = last + 1 < whole ? last + 1 : whole;
	int i = first;
	if (m->dst_bytes == 4)
		SHADOW_SPAN(shadow_u32);
	else if (m->dst_bytes == 2)
		SHADOW_SPAN(shadow_u16);
	else if (m->bits == 1)
		for (; i < end; i++) memcpy(dst + 8 * i, m->wide[src[i]], 8);
	else if (m->bits == 2)
		for (; i < end; i++) memcpy(dst + 4 * i, m->wide[src[i]], 4);
	else if (m->bits == 4)
		for (; i < end; i++) memcpy(dst + 2 * i, m->wide[src[i]], 2);
	else
		SHADOW_SPAN(uint8_t);
	if (last >= whole && width % per_byte)
		shadow_expand_pixels(m, src[whole], dst, whole * per_byte, width % per_byte);
}
#undef SHADOW_SPAN

/* Bring one row up to date. Returns 1 if the surface row was written. */
static inline int shadow_sync_expand_row(const shadow_map *m, const uint8_t *src, uint8_t *prev,
                                         uint8_t *dst, int width, int force)
{
	const int n = shadow_row_bytes(width, m->bits);
	int first = -1, last = -1;
	int changed = sync_row(src, prev, n, &first, &last);
	if (force) {
		first = 0;
		last = n - 1;
	} else if (!changed)
		return 0;
	shadow_expand_span(m, prev, dst, first, last, width);
	return 1;
}

/* The whole screen. force: write every row (a new depth or new colours on a
 * direct-colour surface). Returns the number of surface rows written. */
static inline int shadow_update(const shadow_map *m, const uint8_t *shadow, uint8_t *prev, int src_stride,
                                uint8_t *dst, int dst_stride, int width, int height, int force)
{
	int rows = 0;
	for (int y = 0; y < height; y++) {
		rows += shadow_sync_expand_row(m, shadow, prev, dst, width, force);
		shadow += src_stride;
		prev += src_stride;
		dst += dst_stride;
	}
	return rows;
}

#endif
