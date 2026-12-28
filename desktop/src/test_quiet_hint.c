/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Host test for quiet_hint.h: when desk shows /run/desk/quiet. */
#include <assert.h>
#include <stdio.h>
#include "quiet_hint.h"

static int step(struct quiet_hint *q, enum quiet_front f, int any_mac, uint32_t now, int hold)
{
	int on = quiet_hint_want(q, quiet_hint_reason(f, any_mac, hold > 0), now, hold);
	q->shown = on;
	return on;
}

int main(void)
{
	struct quiet_hint q = {0};
	/* No Mac, or another window: no hint. */
	assert(!step(&q, QF_NONE, 0, 0, 3000));
	assert(!step(&q, QF_OTHER, 1, 10, 3000));
	assert(!step(&q, QF_MAC_IDLE, 1, 20, 3000)); /* a hold only keeps a hint shown */
	/* An active Mac: on. */
	assert(step(&q, QF_MAC, 1, 100, 3000));
	/* Overview, a panel or a shaded Mac for a moment: held, then off. */
	assert(step(&q, QF_MAC_IDLE, 1, 200, 3000));
	assert(quiet_hint_timeout(&q, 1200, 3000, -1) == 2000);
	assert(quiet_hint_timeout(&q, 1200, 3000, 500) == 500);
	assert(step(&q, QF_MAC_IDLE, 1, 3199, 3000));
	assert(!step(&q, QF_MAC_IDLE, 1, 3200, 3000));
	assert(quiet_hint_timeout(&q, 3300, 3000, -1) == -1);
	/* A short flip keeps it on and the hold starts again next time. */
	assert(step(&q, QF_MAC, 1, 4000, 3000));
	assert(step(&q, QF_MAC_IDLE, 1, 4100, 3000));
	assert(step(&q, QF_MAC, 1, 4900, 3000));
	assert(step(&q, QF_MAC_IDLE, 1, 7000, 3000));
	assert(step(&q, QF_MAC_IDLE, 1, 9999, 3000));
	assert(!step(&q, QF_MAC_IDLE, 1, 10000, 3000));
	/* The Mac minimised, only the desktop in front: on, with no end. */
	assert(step(&q, QF_NONE, 1, 11000, 3000));
	assert(step(&q, QF_NONE, 1, 60000, 3000));
	assert(quiet_hint_timeout(&q, 60000, 3000, -1) == -1);
	/* Another application in front: off at once. */
	assert(!step(&q, QF_OTHER, 1, 60001, 3000));
	/* The Mac quits: off at once. */
	assert(step(&q, QF_MAC, 1, 61000, 3000));
	assert(!step(&q, QF_NONE, 0, 61001, 3000));
	/* Hold 0 (quiet-hint-front-only): the first version exactly. */
	q = (struct quiet_hint){0};
	assert(step(&q, QF_MAC, 1, 0, 0));
	assert(!step(&q, QF_MAC_IDLE, 1, 1, 0));
	assert(!step(&q, QF_NONE, 1, 2, 0));
	assert(step(&q, QF_MAC, 1, 3, 0));
	assert(!step(&q, QF_OTHER, 1, 4, 0));
	/* Rechecks of the file: at most once a second while shown. */
	q = (struct quiet_hint){.shown = 1, .checked = 0};
	assert(!quiet_hint_recheck(&q, 999));
	assert(quiet_hint_recheck(&q, 1000));
	assert(!quiet_hint_recheck(&q, 1500));
	q.shown = 0;
	assert(!quiet_hint_recheck(&q, 5000));
	/* Wraparound of the millisecond clock. */
	q = (struct quiet_hint){0};
	assert(step(&q, QF_MAC, 1, 0xfffffff0u, 3000));
	assert(step(&q, QF_MAC_IDLE, 1, 0xfffffff0u, 3000));
	assert(step(&q, QF_MAC_IDLE, 1, 100, 3000));
	assert(!step(&q, QF_MAC_IDLE, 1, 0xfffffff0u + 3000, 3000));
	printf("quiet hint: ok\n");
	return 0;
}
