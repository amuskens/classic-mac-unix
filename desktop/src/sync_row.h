#ifndef DESK_SYNC_ROW_H
#define DESK_SYNC_ROW_H

#include <stdint.h>

/* One visible indexed span, disjoint buffers, first = last = -1 on entry.
 * Damage is inclusive and rounded to changed 16-byte groups, then 4-byte
 * words and individual trailing bytes. See docs/desktop-portability.md. */
/* Compare and copy four bytes at a time on the 68030, including
 * unaligned visible spans. Skip unchanged groups of four words.
 * Capture each shared word once so a concurrent writer cannot change
 * the value between comparison and copy. */
typedef uint32_t u32_unaligned __attribute__((aligned(1), may_alias));
static int sync_row(const uint8_t *src, uint8_t *dst, int n, int *first, int *last)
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

#endif
