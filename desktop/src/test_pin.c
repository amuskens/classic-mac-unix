/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host test of the budget and page arithmetic of pin.h. */
#include <assert.h>
#include <stdio.h>
#include "pin.h"

int main(void)
{
	/* Budget: 1/64 of memory, at most 256 K, nothing on a tiny machine. */
	assert(pin_budget(0) == 0 && pin_budget(-1) == 0 && pin_budget(4095) == 0);
	assert(pin_budget(4096) == 65536);
	assert(pin_budget(6500) == 104000);		/* an 8 MB Mac */
	assert(pin_budget(12400) == 198400);		/* a 16 MB SE/30 */
	assert(pin_budget(16384) == 262144 && pin_budget(131072) == 262144);
	assert(pin_budget(2000000000L) == PIN_MAX);

	/* Whole pages around the range. */
	struct pin_range r = pin_pages(0x80043996, 0x8005d500, 4096, 198400);
	assert(r.start == 0x80043000 && r.len == 0x1b000);
	r = pin_pages(0x80044000, 0x80045000, 4096, 198400);	/* already on page boundaries */
	assert(r.start == 0x80044000 && r.len == 4096);
	r = pin_pages(0x80044001, 0x80044002, 4096, 4096);
	assert(r.start == 0x80044000 && r.len == 4096);
	r = pin_pages(0x80044ffe, 0x80045001, 8192, 65536);	/* a larger page */
	assert(r.start == 0x80044000 && r.len == 8192);

	/* Cut at the budget, in whole pages, from the start. */
	r = pin_pages(0x80043996, 0x8005d500, 4096, 104000);
	assert(r.start == 0x80043000 && r.len == 102400 && r.len <= 104000);
	r = pin_pages(0x80043996, 0x8005d500, 4096, 4095);
	assert(!r.len);
	r = pin_pages(0x80043996, 0x8005d500, 4096, 0);
	assert(!r.len);

	/* Markers that do not bracket anything sensible give nothing. */
	assert(!pin_pages(0x8005d500, 0x80043996, 4096, 198400).len);
	assert(!pin_pages(0x80043996, 0x80043996, 4096, 198400).len);
	assert(!pin_pages(0x1000, 0x80000000, 4096, 198400).len);
	assert(!pin_pages(0x80043996, 0x8005d500, 0, 198400).len);
	assert(!pin_pages(0x80043996, 0x8005d500, 3000, 198400).len);

	/* The code is locked first and the tables get what is left. */
	size_t budget = pin_budget(6500);
	struct pin_range text = pin_pages(0x80043996, 0x8005d500, 4096, budget);
	struct pin_range data = pin_pages(0x80120000, 0x80124000, 4096, budget - text.len);
	assert(text.len + data.len <= budget && !data.len);
	budget = pin_budget(12400);
	text = pin_pages(0x80043996, 0x8005d500, 4096, budget);
	data = pin_pages(0x80120000, 0x80124000, 4096, budget - text.len);
	assert(text.len == 0x1b000 && data.len == 0x4000 && text.len + data.len <= budget);
	puts("pin: budget and page ranges OK");
	return 0;
}
