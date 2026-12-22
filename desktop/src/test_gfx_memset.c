/*
 * test_gfx_memset.c - check that gfx_memset (gfx.h) sends fills inside the
 * registered frame buffer range to the dcbz-free fill_uncached, and every
 * other fill to memset. The host build compiles the PowerPC choice with
 * DESK_TEST_UNCACHED; make test-sync-cross builds it for PowerPC as is.
 *   make -C desktop test
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include "gfx.h"
#include "sync_row.h"

#if defined(__powerpc__) || defined(DESK_TEST_UNCACHED)
/* Standalone: these replace the definitions in gfx.c. */
uint8_t *gfx_uncached, *gfx_uncached_end;
static int uncached_calls;
void gfx_fill_uncached(uint8_t *p, uint8_t c, size_t n)
{
	uncached_calls++;
	fill_uncached(p, c, n);
}

static uint8_t mem[64 + 4096 + 64];
enum { fb_off = 64, fb_len = 4096 };

/* Fill n bytes at off with c; the fill must go to fill_uncached exactly
 * when routed is set, and only those bytes may change. */
static int check(int off, size_t n, uint8_t c, int routed)
{
	uint8_t expected[sizeof mem];
	memset(mem, 0x55, sizeof mem);
	memcpy(expected, mem, sizeof mem);
	memset(expected + off, c, n);
	int before = uncached_calls;
	gfx_memset(mem + off, c, n);
	int got = uncached_calls - before;
	if (got == routed && !memcmp(expected, mem, sizeof mem)) return 0;
	fprintf(stderr, "gfx_memset at %d n=%zu value %d: %d fill_uncached calls, want %d%s\n",
	        off, n, c, got, routed,
	        memcmp(expected, mem, sizeof mem) ? ", wrong bytes" : "");
	return 1;
}

int main(void)
{
	/* Nothing registered yet (before fb_init): everything is memset. */
	if (check(fb_off, 256, 0, 0)) return 1;
	gfx_set_uncached(mem + fb_off, fb_len);
	for (int c = 0; c < 2; c++) {
		uint8_t v = c ? 0xa7 : 0;
		if (check(fb_off, 256, v, 1) ||			/* first byte */
		    check(fb_off + 1000, 640, v, 1) ||		/* middle */
		    check(fb_off + fb_len - 1, 1, v, 1) ||	/* last byte */
		    check(fb_off - 1, 64, v, 0) ||		/* just before */
		    check(fb_off + fb_len, 64, v, 0) ||		/* just after */
		    check(0, 32, v, 0))
			return 1;
	}
	puts("gfx_memset frame buffer routing passed");
	return 0;
}
#else
int main(void)
{
	puts("gfx_memset: memset on this CPU, nothing to route");
	return 0;
}
#endif
