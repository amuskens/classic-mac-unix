/*
 * bounds.h - offset and size arithmetic for the readers of untrusted files
 * (pic.h, pdf.h, doc.h).
 *
 * On the Macs this runs on size_t, long and pointers are 32 bits, and a
 * file chooses the numbers: "at + 4 > n" passes for an offset just below
 * 4 GiB, and a width times a height times 2 comes out small. The host the
 * tests run on has 64 bits, where neither happens. So each check is
 * written here once, in a form that cannot wrap at any width, and
 * test_bounds.c builds this file a second time with BOUNDS_SIZE_T set to
 * uint32_t and tries the numbers that wrap.
 */
#ifndef DESK_BOUNDS_H
#define DESK_BOUNDS_H

#include <stddef.h>
#include <stdint.h>

#ifndef BOUNDS_SIZE_T
#define BOUNDS_SIZE_T size_t
#endif
typedef BOUNDS_SIZE_T bsize;

/* Do the k bytes at offset `at` lie inside n bytes? */
static inline int span_ok(bsize at, bsize k, bsize n)
{
	return at <= n && k <= n - at;
}

/* Does entry i of a table of `size`-byte entries lie inside n bytes? */
static inline int slot_ok(bsize i, bsize size, bsize n)
{
	return size && i < n / size;
}

/* a * b * c as a count of bytes for malloc: 0 if any of them is 0, or if
 * the product is more than max or than half of what a size_t holds. */
static inline bsize bytes3(uint32_t a, uint32_t b, uint32_t c, uint64_t max)
{
	uint64_t ab = (uint64_t)a * b, top = (bsize)-1 / 2;
	if (max > top) max = top;
	if (!ab || !c || ab > max / c) return 0;
	return (bsize)(ab * c);
}

/* What may be held besides the stored picture or the unpacked streams:
 * `times` the caller's allowance and a megabyte, where it cannot wrap. */
static inline uint64_t allowance(long max_bytes, unsigned times)
{
	return (uint64_t)(max_bytes > 0 ? max_bytes : 0) * times + (1u << 20);
}

#endif
