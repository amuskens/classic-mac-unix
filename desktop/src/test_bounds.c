/*
 * test_bounds.c - host test of bounds.h at the width of the Macs it is
 * for. The decoders' other tests run with a 64-bit size_t and cannot see a
 * sum or product that wraps at 32 bits; here the same source text is
 * built with a 32-bit size type and given the numbers a hostile file
 * would choose.
 */
#include <stdio.h>
#define BOUNDS_SIZE_T uint32_t
#include "bounds.h"

#ifdef DESK_TEST32
/* make test32: the whole program has the Macs' widths, not only bsize. */
_Static_assert(sizeof(size_t) == 4 && sizeof(long) == 4 && sizeof(void *) == 4, "test32 is not a 32-bit build");
#endif

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	const uint64_t big = allowance(0x7fffffff, 3);

	CHECK(sizeof(bsize) == 4, "the size type under test has %d bytes, not 4", (int)sizeof(bsize));

	/* A field inside the file, at its end, and past it. */
	CHECK(span_ok(0, 4, 4) && span_ok(96, 4, 100) && span_ok(100, 0, 100), "a span inside");
	CHECK(!span_ok(97, 4, 100) && !span_ok(101, 0, 100) && !span_ok(0, 5, 4), "a span past the end");
	/* An offset from the file within 4 of 4 GiB: at + 4 is 2 (the TIFF
	 * and PICT readers), and a position one past the end leaves n - pos
	 * huge. */
	CHECK(!span_ok(0xfffffffeu, 4, 100), "an offset whose end wraps to 2");
	CHECK(!span_ok(0xfffffffcu, 4, 100) && !span_ok(0xffffffffu, 2, 0xfffffff0u), "an offset whose end wraps to 0");
	CHECK(!span_ok(48, 2, 47) && !span_ok(48, 0xffffffffu, 47), "a position one past the end");
	CHECK(!span_ok(10, 0xfffffffbu, 100), "a length that wraps the sum");

	/* A chain table of 4-byte entries: entry 0x3fffffff would be at
	 * byte 0xfffffffc, and "i * 4 + 4" is 0. */
	CHECK(slot_ok(0, 4, 4) && slot_ok(24, 4, 100) && !slot_ok(25, 4, 100) && !slot_ok(0, 4, 3), "table entries");
	CHECK(!slot_ok(0x3fffffffu, 4, 100) && !slot_ok(0x40000000u, 4, 100), "an entry whose offset wraps");
	CHECK(!slot_ok(0x03ffffffu, 64, 1000) && !slot_ok(0, 0, 100), "a 64-byte entry whose offset wraps");

	/* A canvas of 46341 x 46341 16-bit pixels is 4,294,976,562 bytes,
	 * which is 9,266 in 32 bits. */
	CHECK((uint32_t)(46341u * 46341u * 2u) == 9266, "the example no longer wraps as described");
	CHECK(bytes3(46341, 46341, 2, big) == 0, "46341 x 46341 x 2 is %u bytes", (unsigned)bytes3(46341, 46341, 2, big));
	CHECK(bytes3(65535, 65535, 2, big) == 0 && bytes3(65536, 65536, 1, big) == 0, "65535 x 65535 x 2");
	CHECK(bytes3(0xffffffffu, 0xffffffffu, 0xffffffffu, UINT64_MAX) == 0, "the largest product");
	CHECK(bytes3(30000, 30000, 3, big) == 0, "30000 x 30000 x 3 is over half the address space");
	CHECK(bytes3(30000, 30000, 2, big) == 1800000000u, "30000 x 30000 x 2");
	CHECK(bytes3(640, 480, 2, 1 << 20) == 614400 && bytes3(640, 480, 2, 614399) == 0, "the limit is kept");
	CHECK(bytes3(0, 5, 2, big) == 0 && bytes3(5, 0, 2, big) == 0 && bytes3(5, 5, 0, big) == 0, "nothing to hold");
	/* Every coefficient of an 8192 x 8192-block JPEG component. */
	CHECK(bytes3(8192, 8192, 128, UINT64_MAX) == 0, "8192 x 8192 x 128");

	/* The allowance itself: three times 2 GiB does not wrap. */
	CHECK(big == 3 * (uint64_t)0x7fffffff + (1 << 20), "three times the largest allowance");
	CHECK(allowance(-5, 2) == 1 << 20 && allowance(1 << 20, 2) == 3 << 20, "allowance");

	printf("test_bounds: %d failures\n", failures);
	return failures != 0;
}
