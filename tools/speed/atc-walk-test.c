// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Host and cross test of speedprobe's ATC layout and data loops
 * (macbox/speedprobe_atc.h).
 *   make -C tools/speed test                 the C reference on this host
 *   m68k-linux-gnu-gcc -m68030 -O2 -static tools/speed/atc-walk-test.c -o atc
 *   qemu-m68k ./atc                          the m68k loops against C
 *
 * Checks, for every working set speedprobe -a uses: each place of the
 * spread layout is on its own page (4K stride) or every other page (8K),
 * at line offset (i % 64) * 16; the dense control touches the same cache
 * sets in the same order; everything stays inside the 8 MB + 64 KB the
 * probe maps; the loops return the expected sum and store where they
 * should. On m68k the code stubs are also run.
 */
#include "../../macbox/speedprobe_atc.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#if ATC_HAVE_ASM
#include <unistd.h>
#include <sys/syscall.h>
#endif

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
	const unsigned long strides[2] = { 4096, 8192 }, len = (8ul << 20) + 65536;
	/* Execute permission only where the stubs run (macOS refuses it). */
	char *mem = mmap(NULL, len, PROT_READ | PROT_WRITE | (ATC_HAVE_ASM ? PROT_EXEC : 0),
			 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	unsigned long ws, i;
	int s, rows = 0;

	if (mem == MAP_FAILED) { perror("mmap"); return 2; }
	for (s = 0; s < 2; s++)
		for (ws = 16 << 10; ws <= (8ul << 20); ws <<= 1) {
			unsigned long n = ws / strides[s], expect = 0;
			struct atc_layout sp, dn;

			atc_layout(&sp, n, strides[s]);
			atc_layout(&dn, n, 0);
			CHECK(sp.groups * sp.inner == n && dn.groups * dn.inner == n, "count %lu", n);
			CHECK(atc_span(&sp) <= len, "span %lu > %lu (stride %lu ws %lu)", atc_span(&sp), len, strides[s], ws);
			CHECK(atc_span(&dn) <= 32768, "dense span %lu", atc_span(&dn));
			for (i = 0; i < n; i++) {
				unsigned long a = atc_place(&sp, i), d = atc_place(&dn, i);

				CHECK(a / 4096 == i * (strides[s] / 4096), "place %lu on page %lu", i, a / 4096);
				CHECK(a % 4096 == (i % 64) * 16, "place %lu at offset %lu", i, a % 4096);
				CHECK(a % 16 == 0 && d % 16 == 0, "alignment");
				CHECK((a >> 4) % 64 == (d >> 4) % 64, "cache set %lu: %lu vs %lu", i, a, d);
				CHECK(d == i * 16, "dense place %lu at %lu", i, d);
				if (fails > 20) return 1;
			}
			/* Loads: every place holds its index; 3 rounds. */
			for (i = 0; i < n; i++) {
				*(uint32_t *)(mem + atc_place(&sp, i)) = (uint32_t)i * 7 + 1;
				expect += (uint32_t)i * 7 + 1;
			}
			expect = (uint32_t)(expect * 3);
			CHECK(atc_data_c(3, mem, &sp, 0) == expect, "C load sum, n %lu", n);
			CHECK(atc_data(3, mem, &sp, 0, 0) == expect, "load sum, n %lu", n);
			/* Stores: the last round (1) lands on every place and nowhere
			 * else on the place's line. */
			for (i = 0; i < n; i++) {
				char *p = mem + atc_place(&sp, i);
				*(uint32_t *)p = 0; *(uint32_t *)(p + 4) = 0xdeadbeef;
			}
			CHECK(atc_data(5, mem, &sp, 1, 0) == 0, "store returns 0");
			for (i = 0; i < n; i++) {
				char *p = mem + atc_place(&sp, i);
				CHECK(*(uint32_t *)p == 1 && *(uint32_t *)(p + 4) == 0xdeadbeef, "store at place %lu", i);
			}
#if ATC_HAVE_ASM
			/* The ring of code stubs: run it and come back. */
			atc_write_stubs(mem, &sp);
			syscall(SYS_cacheflush, mem, 2, 3, atc_span(&sp));
			k_atc_ifetch(3 * n + 1, mem);
			atc_write_stubs(mem, &dn);
			syscall(SYS_cacheflush, mem, 2, 3, atc_span(&dn));
			k_atc_ifetch(n, mem);
#endif
			rows++;
		}
	printf("speedprobe ATC layout: %d working sets, %s loops%s: %s\n", rows,
	       ATC_HAVE_ASM ? "m68k" : "C", ATC_HAVE_ASM ? " and code stubs" : "", fails ? "FAILED" : "passed");
	return fails != 0;
}
