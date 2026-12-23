/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef DESK_PIN_H
#define DESK_PIN_H
#include <stddef.h>
#include <stdint.h>
/* Keeping the window manager's code in memory (server.c, pin_hot;
 * docs/performance-030.md, "The minimised start"). Free of system calls
 * for the host test test_pin.c.
 *
 * desk is one static program of about 1.4 MB of code and tables, read
 * from the disk page by page as it is used. Linux has no swap here, so
 * when memory is short the kernel drops pages of program files that were
 * not used for a while and reads them again from the disk at the next
 * use. While a Mac fills the screen, the Dock, the menu bar and the
 * window frames are not drawn: on a 16 MB SE/30 their code is gone by
 * the time the Mac is minimised, and comes back over SCSI in the middle
 * of the repaint (each miss reads up to 32 pages around it and makes
 * room for them first).
 *
 * The link puts the objects that draw the screen (display.c, wm.c with
 * the Dock, gfx.c, deskc.c) between two marker objects, pin_begin.c and
 * pin_end.c, and desk locks what lies between the markers with mlock().
 * A page of a program file is the same memory in every process that
 * runs the file, so the Finder and the other clients (the same file,
 * docs/desktop.md) get the locked pages too.
 *
 * The budget is 1/64 of the memory Linux has, and at most 256 K: 190 K
 * on a 16 MB SE/30 (the code between the markers is about 110 K), 100 K
 * on an 8 MB Mac, nothing below 4 MB. What does not fit is left to the
 * kernel as before: the range is cut at the budget, code first. */

enum { PIN_MAX = 256 * 1024, PIN_MIN_MEM_KB = 4096, PIN_SHARE = 64 };

static inline size_t pin_budget(long mem_total_kb)
{
	if (mem_total_kb < PIN_MIN_MEM_KB) return 0;
	unsigned long long b = (unsigned long long)mem_total_kb * 1024 / PIN_SHARE;
	return b > PIN_MAX ? PIN_MAX : (size_t)b;
}

struct pin_range {
	uintptr_t start;
	size_t len;
};

/* The pages that [lo, hi) touches, cut to whole pages within the budget.
 * Markers in the wrong order (a link that did not keep them around the
 * objects) or a range no build of desk could have give nothing. */
static inline struct pin_range pin_pages(uintptr_t lo, uintptr_t hi, size_t page, size_t budget)
{
	struct pin_range r = {0, 0};
	if (!page || (page & (page - 1)) || hi <= lo || hi - lo > 16u * PIN_MAX) return r;
	uintptr_t start = lo & ~(uintptr_t)(page - 1);
	uintptr_t end = (hi + page - 1) & ~(uintptr_t)(page - 1);
	size_t len = end - start;
	if (len > budget) len = budget & ~(page - 1);
	if (!len) return r;
	r.start = start;
	r.len = len;
	return r;
}
#endif
