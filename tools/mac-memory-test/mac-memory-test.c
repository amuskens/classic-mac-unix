// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Host test of arch/m68k/mac/mac_memory.h from patches/kernel/0202 (the
 * chunk arithmetic of mac_check_memory()). run.sh extracts the header
 * from the patch and builds this with the host compiler; unsigned long
 * is forced to 32 bits through -m32 when it is available, and the
 * wrap-around cases are written so they hold on 64 bits too.
 */
#include <stdio.h>

struct m68k_mem_info {
	unsigned long addr;
	unsigned long size;
};

#include MAC_MEMORY_H

static int fails, checks;

#define CHECK(cond, ...) do { \
	checks++; \
	if (!(cond)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); \
		printf(__VA_ARGS__); printf("\n"); } \
} while (0)

#define K 1024UL
#define M (1024UL * 1024UL)

static void below_first(void)
{
	/* QEMU q800 / SE/30: one chunk at 0 */
	struct m68k_mem_info one[] = { { 0, 128 * M } };
	/* IIci with built-in video: kernel in bank B, bank A listed after it */
	struct m68k_mem_info iici[] = { { 0x04000000, 16 * M }, { 0, 4 * M } };
	/* two banks in address order: nothing lost */
	struct m68k_mem_info two[] = { { 0, 4 * M }, { 0x04000000, 16 * M } };
	/* three chunks, two of them below chunk 0 */
	struct m68k_mem_info three[] = { { 0x08000000, 8 * M }, { 0, 1 * M },
					 { 0x04000000, 4 * M } };

	CHECK(mac_mem_below_first(one, 1) == 0, "one chunk");
	CHECK(mac_mem_below_first(iici, 2) == 4 * M, "IIci bank A");
	CHECK(mac_mem_below_first(two, 2) == 0, "ordered banks");
	CHECK(mac_mem_below_first(three, 3) == 5 * M, "three chunks");
	CHECK(mac_mem_below_first(iici, 0) == 0, "no chunks");
}

static void fb(const char *what, struct m68k_mem_info c, unsigned long a,
	       unsigned long len, int want, unsigned long ws, unsigned long wz)
{
	unsigned long s = 0x5a5a, z = 0x5a5a;
	int r = mac_mem_fb_overlap(&c, a, len, 4096, &s, &z);

	CHECK(r == want, "%s: overlap %d, want %d", what, r, want);
	if (r && want)
		CHECK(s == ws && z == wz, "%s: 0x%lx+0x%lx, want 0x%lx+0x%lx",
		      what, s, z, ws, wz);
	if (!r)
		CHECK(s == 0x5a5a && z == 0x5a5a, "%s: outputs written", what);
}

static void frame_buffer(void)
{
	struct m68k_mem_info ram10 = { 0, 10 * M };
	struct m68k_mem_info bankb = { 0x04000000, 4 * M };

	/* SE/30 and QEMU: the frame buffer is not in RAM */
	fb("SE/30", ram10, 0xfe008040, 64 * 342, 0, 0, 0);
	fb("q800", ram10, 0xf9001000, 1152 * 870, 0, 0, 0);
	/* Classic II style: 512x342x1 (64-byte rows) near the top of RAM */
	fb("top of RAM", ram10, 10 * M - 0x8000 + 0x40, 64 * 342, 1,
	   10 * M - 0x8000, 0x6000);
	/* page aligned start and end */
	fb("aligned", ram10, 0x100000, 0x2000, 1, 0x100000, 0x2000);
	/* ends exactly at the end of the chunk */
	fb("tail", ram10, 10 * M - 0x5600, 0x5600, 1, 10 * M - 0x6000, 0x6000);
	/* runs past the end of the chunk: clipped */
	fb("past end", ram10, 10 * M - 0x1000, 0x8000, 1, 10 * M - 0x1000, 0x1000);
	/* starts below the chunk: clipped at its start */
	fb("below start", bankb, 0x04000000 - 0x800, 0x2000, 1, 0x04000000, 0x2000);
	/* just past the chunk / just before it */
	fb("after", ram10, 10 * M, 0x1000, 0, 0, 0);
	fb("before", bankb, 0x03fff000, 0x1000, 0, 0, 0);
	/* the IIci frame buffer at physical 0 against bank A as a chunk */
	fb("RBV at 0", (struct m68k_mem_info){ 0, 4 * M }, 0, 640 * 480, 1, 0,
	   0x4b000);
	/* nothing to reserve */
	fb("no video", ram10, 0, 0, 0, 0, 0);
	fb("empty chunk", (struct m68k_mem_info){ 0x1000, 0 }, 0x1000, 0x1000, 0, 0, 0);
	/* a chunk that is not RAM is never touched */
	fb("not RAM", (struct m68k_mem_info){ 0x50000000, 16 * M }, 0x50000000,
	   0x1000, 0, 0, 0);
	/* a length that wraps past the top of the address space */
	fb("wrap", ram10, 9 * M, ~0UL - 0x100, 1, 9 * M, 1 * M);
}

static void ram_cap(void)
{
	/* memsize not reported */
	CHECK(mac_mem_ram_cap(16 * M, 0, 8 * M) == 16 * M, "no memsize");
	/* Mac OS reports the installed 16 MB: mac_ram=16M stays */
	CHECK(mac_mem_ram_cap(16 * M, 16, 8 * M) == 16 * M, "16 of 16");
	/* mistyped mac_ram=32M on 16 MB: capped */
	CHECK(mac_mem_ram_cap(32 * M, 16, 8 * M) == 16 * M, "32 on 16");
	/* a 24-bit Mac OS that reports only the 8 MB it maps: not capped */
	CHECK(mac_mem_ram_cap(16 * M, 8, 8 * M) == 16 * M, "24-bit report");
	/* smaller than reported: unchanged */
	CHECK(mac_mem_ram_cap(12 * M, 16, 8 * M) == 12 * M, "12 on 16");
	/* a memsize too large to be MB (bytes?): ignored */
	CHECK(mac_mem_ram_cap(16 * M, 16 * M, 8 * M) == 16 * M, "bytes");
}

int main(void)
{
	below_first();
	frame_buffer();
	ram_cap();
	printf("%s: %d checks, %d failed (unsigned long is %zu bytes)\n",
	       fails ? "FAIL" : "PASS", checks, fails, sizeof(unsigned long));
	return fails != 0;
}
