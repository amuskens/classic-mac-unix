/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host test for input_hint.h: when desk shows /run/desk/input. */
#include <assert.h>
#include <stdio.h>
#include "input_hint.h"

int main(void)
{
	struct input_hint h = {0};
	/* Nothing shown: no timeout of its own, nothing to remove. */
	assert(input_hint_timeout(&h, 0, 2000, -1) == -1);
	assert(input_hint_timeout(&h, 0, 2000, 300) == 300);
	assert(!input_hint_expired(&h, 5000, 2000));
	/* The first event makes the file, the next ones do not. */
	assert(input_hint_event(&h, 1000));
	for (uint32_t t = 1010; t < 3000; t += 10) assert(!input_hint_event(&h, t));
	/* Held for 2 s after the last event (2990). */
	assert(input_hint_timeout(&h, 3000, 2000, -1) == 1990);
	assert(input_hint_timeout(&h, 3000, 2000, 100) == 100);
	assert(!input_hint_expired(&h, 4989, 2000));
	assert(input_hint_timeout(&h, 5100, 2000, -1) == 0);
	assert(input_hint_expired(&h, 4990, 2000));
	assert(!input_hint_expired(&h, 6000, 2000));	/* removed once */
	assert(input_hint_timeout(&h, 6000, 2000, -1) == -1);
	/* A new burst makes it again. */
	assert(input_hint_event(&h, 7000));
	assert(!input_hint_expired(&h, 8999, 2000));
	assert(input_hint_expired(&h, 9000, 2000));
	/* The millisecond clock wraps. */
	struct input_hint w = {0};
	assert(input_hint_event(&w, 0xfffffc00u));
	assert(!input_hint_expired(&w, 0x00000100u, 2000));
	assert(input_hint_timeout(&w, 0x00000100u, 2000, -1) == 2000 - 0x500);
	assert(input_hint_expired(&w, 0x000003d0u, 2000));
	puts("input_hint: ok");
	return 0;
}
