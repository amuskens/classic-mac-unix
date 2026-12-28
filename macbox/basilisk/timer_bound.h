// SPDX-License-Identifier: GPL-2.0-or-later
// When the 60 Hz Time Manager handler may skip its clock read.
#ifndef MACBOX_TIMER_BOUND_H
#define MACBOX_TIMER_BOUND_H

#include <stdint.h>

// macbox runs the Time Manager from the Mac's 60 Hz interrupt
// (timer.cpp, TimerInterrupt): a task fires at the first interrupt that
// finds the realtime clock at or past its wakeup. Reading that clock is a
// system call on m68k, 56 times a second while any task is active, though
// most tasks are due many interrupts away.
//
// This keeps an upper bound on the clock from the last time anything on
// the Mac thread read it, and from the 60 Hz periods the interrupt has
// claimed since (MacboxTakeTicks). Each period is paid for an expiry of
// the tick timer that has happened, so n periods after a read at R the
// clock stands below
//
//     R + (n + 1) * period + 2 * interval + drift
//
// where the timer's interval is the period, or one jiffy on a 60 Hz
// kernel (tick_clock.h, TickInterval: n periods need at most
// (n + 1) * period of expiries; one interval for the expiry running when
// R was read and one for an expiry not yet counted). SLACK periods cover
// that with room for a late signal on a 100 Hz kernel and for the
// realtime clock running fast against the monotonic one (0.05% at most).
// While the bound is below the earliest wakeup, no task can be due and
// the handler does not read the clock. So the clock is read on about
// SLACK interrupts before each firing, not on every one.
//
// The bound is not proof. Periods are dropped after a stall of a second
// (TickSignalCount), not counted while the Mac resets and counted as one
// with MACBOX_ELAPSED_TICKS=0; the realtime clock can be set forward; and
// the Mac thread can be kept off the CPU between a tick and its handler.
// So the handler reads the clock on at least every MAX_SKIPS-th call
// whatever the bound says, and after a claim of BIG_CLAIM periods or
// more. A task is then late by fewer than MAX_SKIPS interrupts (half a
// second of a running Mac) in those cases, and fires at the same
// interrupt as before in every other.
//
// 32-bit arithmetic only, apart from comparing the seconds.
struct TimerClockBound {
	enum { SLACK = 4, MAX_SKIPS = 30, BIG_CLAIM = 32 };

	int64_t sec = 0;	// the clock is below sec:nsec
	uint32_t nsec = 0;
	uint32_t period = 16625000;
	uint32_t skips = 0;	// handler calls since the last read
	bool valid = false;

	void forget() { valid = false; }

	void add(uint32_t periods)
	{
		nsec += periods * period;	// below 2^31: periods <= 32, period < 34 ms
		while (nsec >= 1000000000) {
			nsec -= 1000000000;
			sec++;
		}
	}
	// The clock was just read on the Mac thread.
	void read(int64_t s, uint32_t ns)
	{
		sec = s;
		nsec = ns;
		add(SLACK);
		skips = 0;
		valid = true;
	}
	// The 60 Hz interrupt claimed this many periods.
	void claimed(uint32_t periods)
	{
		if (!valid) return;
		if (periods >= BIG_CLAIM) valid = false;
		else add(periods);
	}
	// At the handler: true when no task with a wakeup at or after
	// wsec:wnsec can be due, so the clock need not be read.
	bool skip(int64_t wsec, uint32_t wnsec)
	{
		if (!valid || skips + 1 >= MAX_SKIPS) return false;
		if (wsec < sec || (wsec == sec && wnsec < nsec)) return false;
		skips++;
		return true;
	}
};
#endif
