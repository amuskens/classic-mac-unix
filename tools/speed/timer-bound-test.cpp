// SPDX-License-Identifier: GPL-2.0-or-later
// Host test of the Time Manager's clock bound (macbox/basilisk/timer_bound.h)
// against a model of the tick signal: c++ -std=c++11 -O2 timer-bound-test.cpp
#include "../../macbox/basilisk/tick_clock.h"
#include "../../macbox/basilisk/timer_bound.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>

static uint32_t rnd_state = 12345;
static uint32_t rnd(uint32_t n)
{
	rnd_state = rnd_state * 1664525u + 1013904223u;
	return (uint32_t)(((uint64_t)(rnd_state >> 8) * n) >> 24);
}

static const int64_t PERIOD = 16625000;

struct Result {
	unsigned long calls, reads, fired, late, worst;
};

// One Mac for `ticks` handler calls. The tick timer expires every
// `interval` ns of the monotonic clock from `origin`; macbox pays each
// expiry in Mac periods (TickInterval). The handler runs up to
// `latency` ns after the expiry that raised it, having claimed every
// expiry up to its own time but, one time in four, the last (an expiry
// between the claim and the handler). The realtime clock is the
// monotonic one plus an offset, and runs fast by `drift_ppm`. One Time
// Manager task is primed again `delay` ns (+- a quarter) after it fires,
// from a clock read at a random moment after the handler, as a task
// that primes itself does. The reference reads the clock on every call.
// `fault`: 0 none; 1 the clock is set forward 10 s once; 2 a stall of
// 3 s whose periods are dropped (TickSignalCount's cap); 3 the Mac
// thread is kept off the CPU for 150 ms between a claim and its handler.
static Result run(int64_t interval, int64_t latency, int pause_max, int64_t delay,
                  int drift_ppm, int fault, unsigned long ticks)
{
	Result res = {};
	TickInterval pace;
	pace.init((uint32_t)PERIOD, (uint32_t)interval);
	assert(pace.interval == (uint32_t)interval);
	TimerClockBound bound;
	const int64_t origin = 1000 + rnd(1000000);
	int64_t offset = INT64_C(1700000000) * 1000000000;
	uint64_t k = 0;			// expiries so far
	uint64_t claimed = 0;		// expiries claimed
	int64_t wakeup = -1;		// realtime; -1: must prime
	unsigned long due_since = 0;	// calls since the reference fired it
	bool due = false;
	auto realtime = [&](int64_t mono) {
		return mono + offset + mono / 1000000 * drift_ppm;
	};
	auto prime = [&](int64_t mono) {
		int64_t now = realtime(mono);
		bound.read(now / 1000000000, (uint32_t)(now % 1000000000));
		wakeup = now + delay - delay / 4 + (int64_t)rnd((uint32_t)(delay / 2000)) * 1000;
		due = false;
		due_since = 0;
	};
	prime(origin);
	for (unsigned long i = 0; i < ticks; i++) {
		// the next handler: after 1 expiry, or several (an idle pause)
		k += 1 + (pause_max > 1 && rnd(8) == 0 ? rnd(pause_max) : 0);
		int64_t t = origin + (int64_t)k * interval + (latency ? rnd((uint32_t)latency) : 0);
		uint64_t now_k = (uint64_t)((t - origin) / interval);
		uint64_t upto = now_k > k && rnd(4) == 0 ? now_k - 1 : now_k;
		if (upto < k) upto = k;
		uint32_t expiries = (uint32_t)(upto - claimed);
		claimed = upto;
		k = now_k;		// the next signal follows this handler
		if (fault == 1 && i == ticks / 2) offset += INT64_C(10000000000);
		if (fault == 2 && i % 5000 == 2500) {
			// 3 s pass; the cap pays 60 expiries of them
			k += 180;
			claimed += 120;
			t += 180 * interval;
			expiries = 60;
		}
		if (fault == 3 && i % 3000 == 1500) t += 150000000;
		bound.claimed(pace.periods(expiries));

		int64_t now = realtime(t);
		res.calls++;
		bool ref_due = now >= wakeup;	// what a read on every call sees
		if (ref_due && !due) {
			due = true;
			due_since = 0;
		}
		if (bound.skip(wakeup / 1000000000, (uint32_t)(wakeup % 1000000000))) {
			if (due) {
				due_since++;
				assert(due_since < TimerClockBound::MAX_SKIPS);
			}
			continue;
		}
		res.reads++;
		bound.read(now / 1000000000, (uint32_t)(now % 1000000000));
		if (!ref_due) continue;
		res.fired++;
		if (due_since) {
			res.late++;
			if (due_since > res.worst) res.worst = due_since;
		}
		// the task primes itself some time into the handler
		prime(t + rnd(2000000));
	}
	return res;
}

int main()
{
	// The arithmetic: carries, the equal case, the forced read.
	{
		TimerClockBound b;
		assert(!b.skip(1 << 30, 0));			// nothing read yet
		b.read(100, 999999999);				// bound 101.066499999
		assert(b.sec == 101 && b.nsec == 66499999);
		assert(!b.skip(101, 66499998));
		assert(b.skip(101, 66499999));			// clock < bound <= wakeup
		b.claimed(31);
		assert(b.sec == 101 && b.nsec == 66499999 + 31 * 16625000);
		b.claimed(31);
		assert(b.sec == 102 && b.nsec == 66499999 + 62 * 16625000 - 1000000000);
		b.read(5, 0);
		int skipped = 0;
		while (b.skip(1000, 0)) skipped++;
		assert(skipped == TimerClockBound::MAX_SKIPS - 1);	// then a read, however far the wakeup
		b.read(5, 0);
		b.claimed(TimerClockBound::BIG_CLAIM);		// a stall: periods may be missing
		assert(!b.skip(1000, 0));
		b.read(5, 0);
		b.forget();
		assert(!b.skip(1000, 0));
		// signed 32-bit seconds and beyond
		b.read(INT64_C(2147483647), 999999999);
		assert(b.sec == INT64_C(2147483648) && b.skip(INT64_C(2147483648), 500000000));
	}

	static const int64_t intervals[] = { 16625000, 16666667, 20000000 };	// 100 Hz, 60 Hz, 50 Hz kernels
	static const int64_t delays[] = { 20000000, 50000000, 100000000, 250000000, 1000000000, 10000000000 };
	unsigned long reads_1s = 0, calls_1s = 0;
	for (int64_t interval : intervals)
		for (int64_t delay : delays)
			for (int pause = 1; pause <= 9; pause += 8)
				for (int drift = 0; drift <= 500; drift += 500) {
					// Inside the model (a handler within one
					// interval of its expiry, on a 100 Hz kernel a
					// signal up to a jiffy late): never late.
					int64_t latency = interval - 1;
					Result r = run(interval, latency, pause, delay, drift, 0, 200000);
					if (r.late) {
						printf("late: interval %lld delay %lld pause %d drift %d: %lu of %lu, worst %lu calls\n",
						       (long long)interval, (long long)delay, pause, drift, r.late, r.fired, r.worst);
						return 1;
					}
					assert(r.fired > 0);
					if (delay == 1000000000 && pause == 1) {
						reads_1s += r.reads;
						calls_1s += r.calls;
					}
					// Outside it: late by fewer than MAX_SKIPS
					// calls (asserted in run)
					for (int fault = 1; fault <= 3; fault++)
						run(interval, latency, pause, delay, drift, fault, 200000);
				}
	// A task once a second costs about SLACK + 2 reads a second, not 60
	assert(reads_1s * 6 < calls_1s);
	printf("timer-bound-test: PASS (a 1 s task: %lu clock reads in %lu interrupts)\n", reads_1s, calls_1s);
	return 0;
}
