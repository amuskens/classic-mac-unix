#ifndef DESK_SYNC_ROW_H
#define DESK_SYNC_ROW_H

#include <stdint.h>
#include <string.h>

/* Copy a visible, disjoint rectangle without reading the framebuffer.
 * The screen often has a 1024-byte stride for 640 visible pixels. Keep
 * padding untouched and pay for setup once per rectangle. Use ordinary
 * longword stores even on the 040, so video cards need no burst support. */
static inline void copy_indexed_rows(const uint8_t *src, uint8_t *dst, int width,
                                     int rows, int src_stride, int dst_stride)
{
	if (width <= 0 || rows <= 0) return;
#if defined(__m68k__) && !defined(DESK_FORCE_C)
	/* Eight postincrement moves and one DBRA per 32 bytes. Keep its
	 * 16-bit count within range even for a non-screen surface. */
	if (!(width & 31) && width <= 65536 * 32 &&
	    !(((uintptr_t)src | (uintptr_t)dst | src_stride | dst_stride) & 3)) {
		int blocks = (width >> 5) - 1;
		for (;;) {
			int count = blocks;
			asm volatile(
				"1: .rept 8\n"
				"move.l (%[src])+,(%[dst])+\n"
				".endr\n"
				"dbra %[count],1b"
				: [src] "+&a"(src), [dst] "+&a"(dst), [count] "+&d"(count)
				: : "cc", "memory");
			if (!--rows) return;
			src += src_stride - width;
			dst += dst_stride - width;
		}
	}
#endif
	if (width == src_stride && width == dst_stride) {
		memcpy(dst, src, (size_t)width * rows);
		return;
	}
	for (;;) {
		memcpy(dst, src, width);
		if (!--rows) return;
		src += src_stride;
		dst += dst_stride;
	}
}

/* Fill n bytes of cache-inhibited memory (a PowerPC frame buffer) with
 * c, using byte stores up to a word boundary, then aligned word stores,
 * then bytes. glibc's PowerPC memset clears 32-byte runs of zero with
 * dcbz, which takes an alignment trap on cache-inhibited pages; this
 * never issues dcbz. The barrier stops the compiler from turning the
 * loop back into a call to memset. Plain C, for every CPU, so the host
 * and user-mode QEMU tests run it; only PowerPC selects it (gfx.h). */
static inline void fill_uncached(uint8_t *dst, uint8_t c, size_t n)
{
	typedef uint32_t u32_alias __attribute__((may_alias));
	while (n && ((uintptr_t)dst & 3)) {
		*dst++ = c;
		n--;
		__asm__ volatile("" : : "r"(dst) : "memory");
	}
	uint32_t v = c * 0x01010101u;
	u32_alias *q = (u32_alias *)dst;
	for (; n >= 32; n -= 32, q += 8) {
		q[0] = v; q[1] = v; q[2] = v; q[3] = v;
		q[4] = v; q[5] = v; q[6] = v; q[7] = v;
		__asm__ volatile("" : : "r"(q) : "memory");
	}
	for (; n >= 4; n -= 4) {
		*q++ = v;
		__asm__ volatile("" : : "r"(q) : "memory");
	}
	for (dst = (uint8_t *)q; n; n--) {
		*dst++ = c;
		__asm__ volatile("" : : "r"(dst) : "memory");
	}
}

/* One visible indexed span, disjoint buffers, first = last = -1 on entry.
 * Damage is inclusive and rounded to changed 16-byte groups, then 4-byte
 * words and individual trailing bytes. See docs/desktop-portability.md. */
/* Compare and copy four bytes at a time on the 68030, including
 * unaligned visible spans. Skip unchanged groups of four words.
 * Capture each shared word once so a concurrent writer cannot change
 * the value between comparison and copy. */
typedef uint32_t u32_unaligned __attribute__((aligned(1), may_alias));
static inline int sync_row(const uint8_t *src, uint8_t *dst, int n, int *first, int *last)
{
	const volatile u32_unaligned *p = (const volatile u32_unaligned *)src;
	u32_unaligned *q = (u32_unaligned *)dst;
	int i = 0;
#define SYNC_WORD() do { \
	uint32_t v = *p++; \
	if (v != *q) { \
		*q = v; \
		if (*first < 0) *first = i; \
		*last = i + 3; \
	} \
	q++; i += 4; \
} while (0)
#if defined(__m68k__) && !defined(DESK_FORCE_C)
	/* Keep the four shared words in registers through the comparison.
	 * DBRA loops at most one screen width. Only the complete groups
	 * use MOVEM, with the same bounded tail as the portable path. */
	if (n >= 16) {
		uintptr_t lo = 0, hi = 0;
		int groups = (n >> 4) - 1;
		asm volatile(
			"1: movem.l (%[p])+,%%d0-%%d3\n"
			"cmp.l (%[q]),%%d0\n bne.s 2f\n"
			"cmp.l 4(%[q]),%%d1\n bne.s 2f\n"
			"cmp.l 8(%[q]),%%d2\n bne.s 2f\n"
			"cmp.l 12(%[q]),%%d3\n beq.s 3f\n"
			"2: movem.l %%d0-%%d3,(%[q])\n"
			"tst.l %[lo]\n bne.s 4f\n move.l %[q],%[lo]\n"
			"4: move.l %[q],%[hi]\n"
			"3: lea 16(%[q]),%[q]\n dbra %[groups],1b"
			: [p] "+&a"(p), [q] "+&a"(q), [groups] "+&d"(groups),
			  [lo] "+&d"(lo), [hi] "+&d"(hi)
			: : "d0", "d1", "d2", "d3", "cc", "memory");
		if (lo) {
			*first = lo - (uintptr_t)dst;
			*last = hi - (uintptr_t)dst + 15;
		}
		i = n & ~15;
	}
#else
	while (i + 16 <= n) {
		/* A scroll often changes every word. After the first mismatch,
		 * finish the small burst without any more framebuffer reads. */
		uint32_t a = p[0], b = p[1], c = p[2], d = p[3];
		if (a != q[0] || b != q[1] || c != q[2] || d != q[3]) {
			q[0] = a; q[1] = b; q[2] = c; q[3] = d;
			if (*first < 0) *first = i;
			*last = i + 15;
		}
		p += 4;
		q += 4;
		i += 16;
	}
#endif
	while (i + 4 <= n) SYNC_WORD();
#undef SYNC_WORD
	for (; i < n; i++) {
		uint8_t v = ((const volatile uint8_t *)src)[i];
		if (v == dst[i]) continue;
		dst[i] = v;
		if (*first < 0) *first = i;
		*last = i;
	}
	return *first >= 0;
}

/* Non-identity indexed palette. Four pixels share one framebuffer access.
 * Reuse the translation of repeating words on flat backgrounds. For a
 * known repaint (both bounds NULL), never read back the destination. */
static inline int sync_mapped_row(const uint8_t *src, uint8_t *dst, int n,
                                 const uint8_t *lut, int *first, int *last)
{
	int i = 0;
#if defined(__m68k__) && !defined(DESK_FORCE_C)
	/* Read each shared word once. D1 caches the last source word, D3
	 * its translation. Replace the low byte of D0 through the zero-
	 * extended D2 index and rotate four times to restore byte order.
	 * The first word always goes through the lookup, including zero. */
	if (n >= 4) {
		const uint8_t *p = src;
		uint8_t *q = dst;
		int count = (n >> 2) - 1;
#define MAP_WORD \
		"moveq #0,%%d2\n" \
		"move.l (%[p])+,%%d0\n bra.s 2f\n" \
		"1: move.l (%[p])+,%%d0\n" \
		"cmp.l %%d1,%%d0\n beq.s 3f\n" \
		"2: move.l %%d0,%%d1\n" \
		".rept 4\n" \
		"move.b %%d0,%%d2\n" \
		"move.b (%[lut],%%d2.w),%%d0\n" \
		"ror.l #8,%%d0\n" \
		".endr\n" \
		"move.l %%d0,%%d3\n" \
		"3: "
		/* DBRA decrements only the low word. Carry into the high
		 * word after it wraps, for spans over 65536 longwords. */
#define NEXT_WORD \
		"dbra %[count],1b\n clr.w %[count]\n subq.l #1,%[count]\n bpl.s 1b"
		if (!first) {
			asm volatile(MAP_WORD
				"move.l %%d3,(%[q])+\n"
				NEXT_WORD
				: [p] "+&a"(p), [q] "+&a"(q), [count] "+&d"(count)
				: [lut] "a"(lut)
				: "d0", "d1", "d2", "d3", "cc", "memory");
		} else {
			uintptr_t lo = 0, hi = 0;
			asm volatile(MAP_WORD
				"cmp.l (%[q]),%%d3\n beq.s 4f\n"
				"move.l %%d3,(%[q])\n"
				"tst.l %[lo]\n bne.s 5f\n move.l %[q],%[lo]\n"
				"5: move.l %[q],%[hi]\n"
				"4: addq.l #4,%[q]\n"
				NEXT_WORD
				: [p] "+&a"(p), [q] "+&a"(q), [count] "+&d"(count),
				  [lo] "+&d"(lo), [hi] "+&d"(hi)
				: [lut] "a"(lut)
				: "d0", "d1", "d2", "d3", "cc", "memory");
			if (lo) {
				*first = lo - (uintptr_t)dst;
				*last = hi - (uintptr_t)dst + 3;
			}
		}
#undef NEXT_WORD
#undef MAP_WORD
		i = n & ~3;
	}
#else
	union { uint32_t word; uint8_t bytes[4]; } raw, mapped;
	uint32_t previous = 0;
	for (; i + 4 <= n; i += 4) {
		raw.word = *(const volatile u32_unaligned *)(src + i);
		if (!i || raw.word != previous) {
			previous = raw.word;
			mapped.bytes[0] = lut[raw.bytes[0]];
			mapped.bytes[1] = lut[raw.bytes[1]];
			mapped.bytes[2] = lut[raw.bytes[2]];
			mapped.bytes[3] = lut[raw.bytes[3]];
		}
		u32_unaligned *d = (u32_unaligned *)(dst + i);
		if (first) {
			if (*d == mapped.word) continue;
			if (*first < 0) *first = i;
			*last = i + 3;
		}
		*d = mapped.word;
	}
#endif
	for (; i < n; i++) {
		uint8_t v = lut[((const volatile uint8_t *)src)[i]];
		if (first) {
			if (v == dst[i]) continue;
			if (*first < 0) *first = i;
			*last = i;
		}
		dst[i] = v;
	}
	return !first || *first >= 0;
}

#endif
