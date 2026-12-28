// SPDX-License-Identifier: GPL-2.0-only
/*
 * Host test for the range logic of macos_flush_user_040()
 * (patches/kernel/0100-m68k-macos-precise-cache-flush.patch,
 * arch/m68k/kernel/sys_m68k.c): which lines or pages a Mac BlockMove
 * flush or a line/page CINV/CPUSH pushes under M68K_MACOS_F_KFLUSH.
 *
 * kflush() below is a copy of the kernel function with 32-bit unsigned
 * arithmetic (unsigned long on m68k), PTESTR replaced by a table of
 * resident pages and the CPUSH instructions by a log. Keep it in step
 * with the patch. Checks, for many ranges:
 *  - nothing for an empty range;
 *  - up to 8 lines: CPUSHL for each 16-byte line the range touches on a
 *    resident page, once, and nothing else;
 *  - else up to 4 pages: CPUSHP for each resident page it touches, once;
 *  - else one CPUSHA; also when start + len wraps past 4 GB;
 *  - a physical address keeps the line offset within its page;
 *  - physical page 0 is a resident page like any other (the MacBox TT
 *    window at 0, patches 0185/0186): "not resident" is V2P_040_NONE.
 * make -C tools/speed test
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t ulong32;
#define PAGE_SHIFT 12
#define PAGE_SIZE ((ulong32)1 << PAGE_SHIFT)
#define PAGE_MASK (~(PAGE_SIZE - 1))
#define MACOS_KFLUSH_LINES 8
#define MACOS_KFLUSH_PAGES 4

/* --- mocks --------------------------------------------------------- */
static int resident_mode;	/* 0 all, 1 none, 2 odd pages only, 3 TT hit */
#define V2P_040_NONE 1u		/* not resident; physical 0 is a valid page */
static ulong32 phys_of(ulong32 vpage)	/* a page-aligned physical page, never 0 */
{
	return ((vpage >> PAGE_SHIFT) * 7919u % 4096u + 1) << PAGE_SHIFT;
}
static ulong32 virt_to_phys_040(ulong32 vaddr)
{
	ulong32 vpage = vaddr & PAGE_MASK;
	switch (resident_mode) {
	case 1: return V2P_040_NONE;
	case 2: return (vpage >> PAGE_SHIFT) & 1 ? phys_of(vpage) : V2P_040_NONE;
	case 3: return vpage;			/* transparent translation, page 0 too */
	default: return phys_of(vpage);
	}
}
enum { OP_LINE, OP_PAGE, OP_ALL };
static struct { int op; ulong32 pa; } log_[64];
static int nlog, overflow;
static unsigned n_line, n_page, n_all, n_skip;
static void push(int op, ulong32 pa)
{
	if (nlog < 64) { log_[nlog].op = op; log_[nlog].pa = pa; nlog++; } else overflow = 1;
}

/* --- copy of the kernel function ------------------------------------- */
static void kflush(ulong32 start, ulong32 len)
{
	ulong32 last, addr, paddr = V2P_040_NONE;

	if (!len)
		return;
	last = start + len - 1;
	if (last < start || len > MACOS_KFLUSH_PAGES * PAGE_SIZE)
		goto all;

	if ((last >> 4) - (start >> 4) < MACOS_KFLUSH_LINES) {
		n_line++;
		for (addr = start & ~(ulong32)15; ; addr += 16) {
			if (addr == (start & ~(ulong32)15) || !(addr & ~PAGE_MASK)) {
				paddr = virt_to_phys_040(addr);
				if (paddr == V2P_040_NONE)
					n_skip++;
			}
			if (paddr != V2P_040_NONE)
				push(OP_LINE, paddr | (addr & ~PAGE_MASK));
			if (addr >= (last & ~(ulong32)15))
				return;
		}
	}

	if ((last >> PAGE_SHIFT) - (start >> PAGE_SHIFT) < MACOS_KFLUSH_PAGES) {
		n_page++;
		for (addr = start & PAGE_MASK; ; addr += PAGE_SIZE) {
			paddr = virt_to_phys_040(addr);
			if (paddr != V2P_040_NONE)
				push(OP_PAGE, paddr);
			else
				n_skip++;
			if (addr >= (last & PAGE_MASK))
				return;
		}
	}

all:
	n_all++;
	push(OP_ALL, 0);
}

/* --- checks ---------------------------------------------------------- */
static int failures;
static void fail(ulong32 s, ulong32 l, const char *why)
{
	if (failures++ < 20)
		printf("FAIL start %08x len %08x mode %d: %s\n", s, l, resident_mode, why);
}

static int resident(ulong32 vaddr) { return virt_to_phys_040(vaddr) != V2P_040_NONE; }

static void check(ulong32 s, ulong32 l)
{
	nlog = overflow = 0;
	kflush(s, l);
	if (overflow) { fail(s, l, "more than 64 operations"); return; }
	if (!l) { if (nlog) fail(s, l, "empty range pushed something"); return; }
	uint64_t last = (uint64_t)s + l - 1;
	int wraps = last > 0xffffffffu;
	uint64_t lines = wraps ? 0 : (last >> 4) - (s >> 4) + 1;
	uint64_t pages = wraps ? 0 : (last >> PAGE_SHIFT) - (s >> PAGE_SHIFT) + 1;

	if (wraps || l > MACOS_KFLUSH_PAGES * PAGE_SIZE || (lines > MACOS_KFLUSH_LINES && pages > MACOS_KFLUSH_PAGES)) {
		if (nlog != 1 || log_[0].op != OP_ALL) fail(s, l, "expected one CPUSHA");
		return;
	}
	if (lines <= MACOS_KFLUSH_LINES) {
		int want = 0;
		for (uint64_t ln = s >> 4; ln <= last >> 4; ln++) {
			ulong32 va = (ulong32)(ln << 4);
			if (!resident(va)) continue;
			ulong32 pa = virt_to_phys_040(va) | (va & ~PAGE_MASK);
			int found = 0;
			for (int i = 0; i < nlog; i++)
				if (log_[i].op == OP_LINE && log_[i].pa == pa) found++;
			if (found != 1) fail(s, l, "line not pushed exactly once");
			want++;
		}
		if (nlog != want) fail(s, l, "extra line pushes");
		return;
	}
	int want = 0;
	for (uint64_t pg = s >> PAGE_SHIFT; pg <= last >> PAGE_SHIFT; pg++) {
		ulong32 va = (ulong32)(pg << PAGE_SHIFT);
		if (!resident(va)) continue;
		int found = 0;
		for (int i = 0; i < nlog; i++)
			if (log_[i].op == OP_PAGE && log_[i].pa == virt_to_phys_040(va)) found++;
		if (found != 1) fail(s, l, "page not pushed exactly once");
		want++;
	}
	if (nlog != want) fail(s, l, "extra page pushes");
}

int main(void)
{
	static const ulong32 starts[] = { 0, 1, 15, 16, 0x1ff0, 0x1ffc, 0xff8, 0x12345, 0xfff0,
		0x00fffff0, 0x017ffff8, 0xfffff000, 0xffffffe0, 0xfffffff0, 0xffffffff };
	static const ulong32 lens[] = { 0, 1, 2, 15, 16, 17, 32, 112, 113, 127, 128, 129, 130, 144,
		4095, 4096, 4097, 8192, 12288, 16383, 16384, 16385, 20000, 65536, 0x7fffffff, 0xffffffff };
	unsigned total = 0;

	for (resident_mode = 0; resident_mode < 4; resident_mode++) {
		for (unsigned i = 0; i < sizeof starts / sizeof starts[0]; i++)
			for (unsigned j = 0; j < sizeof lens / sizeof lens[0]; j++, total++)
				check(starts[i], lens[j]);
		srand(1234 + resident_mode);
		for (int k = 0; k < 200000; k++, total++) {
			ulong32 s = ((ulong32)rand() << 16) ^ (ulong32)rand();
			ulong32 l = (ulong32)rand() % (k & 1 ? 200 : 20000);
			check(s, l);
		}
	}
	/* BlockMove's usual case: 64 bytes on one page is 4 or 5 lines */
	resident_mode = 0;
	nlog = 0; kflush(0x1008, 64);
	if (nlog != 5 || log_[0].op != OP_LINE) fail(0x1008, 64, "64 bytes at offset 8: 5 lines");
	/* TT hit: physical = virtual, offsets kept */
	resident_mode = 3;
	nlog = 0; kflush(0x01800010, 20);
	if (nlog != 2 || log_[0].pa != 0x01800010 || log_[1].pa != 0x01800020)
		fail(0x01800010, 20, "TT window lines");
	/* the window at 0: low memory lines and pages are pushed at physical 0 */
	nlog = 0; kflush(0x100, 32);
	if (nlog != 2 || log_[0].pa != 0x100 || log_[1].pa != 0x110)
		fail(0x100, 32, "TT window at 0: lines of page 0");
	nlog = 0; kflush(0x800, 8192);
	if (nlog != 3 || log_[0].op != OP_PAGE || log_[0].pa != 0)
		fail(0x800, 8192, "TT window at 0: page 0 pushed");
	printf("kflush: %u ranges checked (lines %u, pages %u, all %u, skipped pages %u): %s\n",
	       total, n_line, n_page, n_all, n_skip, failures ? "FAILED" : "passed");
	return failures != 0;
}
