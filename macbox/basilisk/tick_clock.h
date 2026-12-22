#ifndef MACBOX_TICK_CLOCK_H
#define MACBOX_TICK_CLOCK_H

#include <stdint.h>

// Linux's clock_nanosleep_time64 takes two signed 64-bit words. Keep the
// split form in step with the absolute deadline. Dividing and taking the
// remainder of a 64-bit nanosecond count calls two libgcc helpers on 68k.
struct TickDeadline {
	int64_t time64[2] = {};
	int64_t previous = 0;

	void set(int64_t until)
	{
		const int32_t second = 1000000000;
		int64_t delta = until - previous;
		previous = until;
		if (delta < 0 || delta >= second) {
			// First sleep or resync after a stall or bad clock sample.
			time64[0] = until / second;
			time64[1] = until - time64[0] * second;
			return;
		}
		int32_t ns = (int32_t)time64[1] + (int32_t)delta;
		if (ns >= second) {
			ns -= second;
			time64[0]++;
		}
		time64[1] = ns;
	}
};

// The level-1 line coalesces interrupts, but low-memory Ticks measures
// elapsed time. Count periods under the same lock as the 60 Hz flag.
// Only the Mac thread takes them, once per actual VBL service.
struct PendingTicks {
	uint32_t periods = 0, slept = 0;
	bool elapsed = true;

	// One post of several periods is an idle pause that the tick thread
	// shared (main_macbox.cpp). Posts that pile up one by one behind a
	// masked interrupt belong to a busy Mac.
	void post(uint32_t count = 1)
	{
		periods += count;
		if (count > 1) slept += count - 1;
	}
	// Periods counted by the tick signal's handler (TickSignalCount),
	// which never takes the lock: `slept` of them were a pause.
	void fold(uint32_t count, uint32_t slept_count)
	{
		periods += count;
		slept += slept_count;
	}
	uint32_t take()
	{
		uint32_t n = periods;
		periods = 0;
		return elapsed ? n : 1;
	}
	// How often to run the VBL queue for the periods just taken: once,
	// plus once for every period slept through, so that a task counting
	// vertical blanks keeps its rate across pauses. A busy Mac that fell
	// behind gets one service, as before. Call before take().
	uint32_t vbl_services()
	{
		uint32_t n = elapsed ? slept : 0;
		slept = 0;
		return 1 + (n < 8 ? n : 8);
	}
};

// The tick signal (main_macbox.cpp): a POSIX timer on CLOCK_MONOTONIC
// sends SIG_IRQ straight to the Mac thread every period. The kernel counts
// the expirations a late or blocked signal stood for (si_overrun), so the
// Mac's Ticks follow the clock without a clock read. A stall of more than
// a second is not paid, as the tick thread's resync never paid it.
// `pause` is true when the Mac thread held the signal back for an idle
// pause of several periods: those periods count as slept, so the VBL
// queue keeps its rate (PendingTicks::vbl_services).
struct TickSignalCount {
	uint32_t periods, slept, dropped, cap;

	TickSignalCount(int overrun, bool pause, uint32_t cap_ = 60) : cap(cap_)
	{
		periods = 1 + (overrun > 0 ? (uint32_t)overrun : 0);
		dropped = 0;
		if (periods > cap) {
			dropped = periods - cap;
			periods = cap;
		}
		slept = pause ? periods - 1 : 0;
	}
};

// 'next' is the first unpaid period. Even when a wake arrives early,
// charge only complete periods and never cross a one-second service.
static inline unsigned tick_periods_due(int64_t now, int64_t &next,
                                        int64_t period, unsigned limit)
{
	unsigned count = 1;
	while (count < limit && now - next >= period) {
		next += period;
		++count;
	}
	return count;
}
// How many whole 60 Hz periods an idle wait may cover before the next
// Time Manager deadline (timer.cpp, MacboxIdlePeriods). Feed it each
// active task's time to its wakeup, split as whole seconds and leftover
// nanoseconds the way two timespecs subtract. A task that is already due
// limits nothing: macbox uses PRECISE_TIMING_POSIX, so Basilisk's timer
// thread fires Time Manager tasks through SetInterruptFlag(INTFLAG_TIMER),
// which wakes any idle wait (MacboxWakeOnInput), and wait_for_input does
// not sleep while that flag is pending. Why such a task sits overdue at
// the idle point is not known (open in docs/quadra-speed.md). On the Quadra one task in every Finder-launched Mac was always
// 30 to 520 ms overdue at the idle point, and counting it kept every
// background pause and every foreground batch at zero
// (docs/quadra-speed.md). No 64-bit multiply or divide on this path.
struct IdleDeadline {
	int32_t first = -1;	// ns to the earliest future deadline, -1 for none

	void task(int64_t sec, int32_t nsec)
	{
		if (sec > 1) return;		// two seconds or more: limits nothing
		if (sec < -1) return;		// long overdue
		int32_t ns = (int32_t)sec * 1000000000 + nsec;	// within +-2e9
		if (ns <= 0) return;		// due now or overdue
		if (first < 0 || ns < first) first = ns;
	}
	unsigned periods(unsigned maximum, int32_t period) const
	{
		if (first < 0) return maximum;
		while (maximum > 1 && first < (int32_t)maximum * period) --maximum;
		return maximum;
	}
};
#endif
