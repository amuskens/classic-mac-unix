// Host: c++ -std=c++11 -O2 tools/speed/tick-clock-test.cpp -o /tmp/tick-test
#include "../../macbox/basilisk/tick_clock.h"
#include "../../macbox/basilisk/background.h"
#include <cassert>
#include <initializer_list>

static void check(TickDeadline &deadline, int64_t when)
{
	deadline.set(when);
	assert(deadline.time64[0] == when / 1000000000);
	assert(deadline.time64[1] == when % 1000000000);
}

int main()
{
	TickDeadline deadline;
	// Cross second and signed 32-bit time boundaries. A kick may retry
	// the same absolute deadline, even when it straddles the boundary.
	int64_t now = INT64_C(2147483647) * 1000000000 + 999999999;
	for (int i = 0; i < 100000; ++i) {
		check(deadline, now);
		if (!(i % 23)) check(deadline, now);
		now += 16625000;
	}
	check(deadline, now + INT64_C(5482700000000));
	check(deadline, now);
	check(deadline, now + 1000000000);
	check(deadline, now + 1000000001);
	check(deadline, 0);

	// Input can interrupt a multi-period sleep at any point, and
	// the next one-second service caps the number still payable.
	const int64_t period = 16625000;
	for (unsigned left = 1; left <= 8; ++left)
		for (unsigned due = 1; due <= 10; ++due) {
			int64_t next = 999999999;
			unsigned count = tick_periods_due(next + due * period - 1, next, period, left);
			assert(count == (due < left ? due : left));
			assert(next == 999999999 + (count - 1) * period);
		}
	ForegroundIdle idle;
	uint32_t start = UINT32_MAX - 100;
	for (unsigned i = 0; i <= 126; ++i) {
		assert(idle.ready(true, 4, start+i) == (i >= 120));
		idle.resumed = start+i;
	}
	assert(!idle.ready(true, 5, start + 127)); // input resets the grace period
	for (unsigned i = 0; i <= 125; ++i) {
		idle.resumed = start+127+i;
		idle.ready(true, 5, idle.resumed);
	}
	assert(idle.ready(true, 5, idle.resumed));
	assert(!idle.ready(true, 5, idle.resumed+3)); // work between idle calls
	assert(!idle.ready(false, 5, idle.resumed+4));
	assert(!idle.visits);

	// A Finder-launched application pauses in the background unless it is
	// told not to. A profile's Mac pauses only when its profile opted in.
	assert(background_nap_wanted(false, true, nullptr));
	assert(background_nap_wanted(false, true, "1"));
	assert(!background_nap_wanted(false, true, "0"));
	assert(!background_nap_wanted(true, false, nullptr));
	assert(background_nap_wanted(true, false, "1"));
	assert(!background_nap_wanted(true, false, "0"));
	assert(!background_nap_wanted(false, false, "1"));
	assert(background_nap_wanted(false, true, "")); // not a setting
	assert(background_nap_wanted(false, true, "00"));
	assert(!background_nap_wanted(true, false, "yes"));
	// A pause ends before the next Time Manager deadline and leaves one
	// period for a tick sleep that has already begun.
	for (unsigned budget = 0; budget <= 9; ++budget) {
		unsigned n = background_nap_periods(true, budget);
		assert(n == (budget <= 2 ? 0 : budget >= 7 ? 6 : budget - 1));
		assert(n < budget || !n);
		// Without tick batching the pause is a flat 120 ms.
		assert(background_nap_periods(false, budget) == (budget >= 7 ? 1 : 0));
	}

	for (bool elapsed : { true, false }) {
		PendingTicks ticks;
		ticks.elapsed = elapsed;
		ticks.post(); // one restored pending interrupt
		assert(ticks.take() == 1);
		// When IPL masks delivery, Ticks must not change in the posting
		// thread. The guest collects the entire count with one read.
		uint32_t guest = UINT32_MAX - 2;
		for (int i = 0; i < 8; ++i) ticks.post();
		guest += ticks.take();
		assert(guest == (elapsed ? 5 : UINT32_MAX - 1));
		assert(ticks.periods == 0);
		ticks.post();
		assert(ticks.take() == 1);
		ticks.post(6);
		ticks.post(3);
		assert(ticks.take() == (elapsed ? 9 : 1));
	}
}
