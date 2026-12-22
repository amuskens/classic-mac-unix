// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * desk_busy.h - when macbox tells desk that Mac OS is busy (DESK_BUSY,
 * desktop/src/wm.c "quiet front Mac"). Plain C for the host test
 * (test_desk_busy.c).
 *
 * The Mac thread stores the tick count at each task-level idle point with
 * its low bit set, so that 0 means "no idle point yet" (start-up is not a
 * busy Mac); the stored value can be one ahead of the count. The tick
 * thread calls desk_busy_due() once a tick, or once a second when the tick
 * signal drives the 60 Hz interrupt (main_macbox.cpp, tick_seconds): desk
 * then hears of a busy Mac 30 to 90 ticks after its last idle point.
 */
#ifndef DESK_BUSY_H
#define DESK_BUSY_H

#include <stdint.h>

#define DESK_BUSY_TICKS 30	/* half a second at 60.15 Hz */

static inline uint32_t desk_idle_stamp(uint32_t ticks) { return ticks | 1; }

/* Busy: an idle point has been seen, none for DESK_BUSY_TICKS ticks, and
 * the Mac thread is not in an idle wait (a nap is not work). */
static inline int desk_busy_due(uint32_t ticks, uint32_t stamp, int waiting)
{
	return stamp && (int32_t)(ticks - stamp) >= DESK_BUSY_TICKS && !waiting;
}

#endif
