#ifndef MACBOX_SNAPSHOT_SCREEN_H
#define MACBOX_SNAPSHOT_SCREEN_H

#include "snapshot_format.h"

// Only desktop windows use this optional SCRN representation. Mac OS draws
// many identical lines, particularly with patterned backgrounds. Each tag
// identifies a literal row (0), or a matching row 1..16 rows back. Include
// padding so e.g. a 15-bit or odd-width screen round-trips exactly.
static const uint32_t SNAP_ROWS = 0x80000000u;

static inline void snapshot_screen_save(SnapBuf &b, const uint8_t *screen, uint32_t stride, uint32_t height)
{
	const uint32_t len = stride * height;
	const size_t header = b.v.size();
	b.u32(len | SNAP_ROWS);
	for (uint32_t y = 0; y < height; y++) {
		const uint8_t *row = screen + y * stride;
		unsigned back = 1;
		while (back <= 16 && back <= y && memcmp(row, row - back*stride, stride)) back *= 2;
		if (back <= 16 && back <= y) b.u8(back);
		else {
			b.u8(0);
			b.put(row, stride);
		}
	}
	if (b.v.size() - header - 4 >= len) {
		b.v.resize(header);
		b.u32(len);
		b.put(screen, len);
	}
}

// Validation and restore use exactly the same decoder. With no destination
// only advance the input cursor. A back-reference must point entirely inside
// the previous output, never to e.g. a preceding device chunk.
static inline bool snapshot_screen_read(SnapReader &r, uint8_t *out, uint32_t stride, uint32_t height, bool rows)
{
	if (!rows) {
		size_t n = (size_t)stride * height;
		return (out ? r.get(out, n) : r.skip(n)) && r.done();
	}
	for (uint32_t y = 0; y < height; y++) {
		uint8_t back = r.u8();
		if (r.bad || back > 16 || back > y) return false;
		if (!back) {
			if (out ? !r.get(out, stride) : !r.skip(stride)) return false;
		} else if (out) {
			memcpy(out, out - back*stride, stride);
		}
		if (out) out += stride;
	}
	return r.done();
}

#endif
