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
	uint32_t periods = 0;
	bool elapsed = true;

	void post(uint32_t count = 1) { periods += count; }
	uint32_t take()
	{
		uint32_t n = periods;
		periods = 0;
		return elapsed ? n : 1;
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
#endif
