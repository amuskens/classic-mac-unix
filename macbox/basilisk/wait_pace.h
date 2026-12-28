// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * wait_pace.h - when a foreground Mac may sleep at its idle point, and
 * how long any idle wait may last (main_macbox.cpp, MacboxForegroundWait
 * and wait_for_input), and the same rule for a Mac behind the desktop
 * (BackgroundPace, video_desk.cpp DeskIdleWait). Plain C++ for the host test
 * (tools/speed/wait-pace-test.cpp).
 *
 * Speedometer and other benchmarks time their passes with _Microseconds,
 * which MacBox answers from the Linux clock: wall time. A sleep at
 * SynchIdleTime inside a timed stretch is charged to the pass, and on the
 * Quadra a CPU test lost 0.5 to 0.8 s that way with the processor idle
 * (docs/quadra-speed.md, "The foreground wait while a Mac computes").
 * So the Mac thread does not sleep at its idle point
 *
 *  - when it has read _Microseconds since its last visit (a timing loop
 *    is open), unless it does so on every pass of an otherwise idle event
 *    loop: after IDLE_CLOCK_POLLS such visits in a row, each coming back
 *    within half a period, the clock reads no longer prevent the sleep;
 *  - when it has computed for more than one period since it last slept.
 *    After such a stretch it sleeps again once it has come back to the
 *    idle point twice in a row within half a period.
 *
 * An idle Mac comes back to the idle point within a fraction of a period
 * of each wake, so it still sleeps on (nearly) every visit.
 *
 * All times are CLOCK_MONOTONIC nanoseconds. The Mac thread reads the
 * clock once per visit and once after each wait.
 */
#ifndef MACBOX_WAIT_PACE_H
#define MACBOX_WAIT_PACE_H

#include <stdint.h>

struct ForegroundPace {
	enum Verdict { SLEEP, SKIP_BUSY, SKIP_TIMING };
	static const unsigned IDLE_CLOCK_POLLS = 8;
	static const unsigned SETTLE_VISITS = 2;

	int64_t resumed = 0;	// when the Mac last left the idle point, 0 none
	int64_t busy = 0;	// computed since it last slept
	uint32_t clock_calls = 0;	// _Microseconds calls seen at the last visit
	unsigned clock_polls = 0;	// short visits in a row with a clock read
	unsigned settle = 0;	// short visits in a row after a busy stretch
	bool clock_idle = false;	// the last SLEEP came despite a clock read

	Verdict visit(int64_t now, uint32_t calls, int64_t period)
	{
		int64_t gap = resumed ? now - resumed : 0;
		if (gap < 0) gap = 0;
		if (gap > 1000000000) gap = 1000000000;
		const bool timing = calls != clock_calls;
		const bool quick = gap < period / 2;
		clock_calls = calls;
		clock_idle = false;
		if (!quick) {
			clock_polls = 0;
			settle = 0;
		} else if (timing && clock_polls < IDLE_CLOCK_POLLS) {
			clock_polls++;
		}
		if (busy < 4000000000LL) busy += gap;
		if (timing && clock_polls < IDLE_CLOCK_POLLS) {
			settle = 0;
			return SKIP_TIMING;
		}
		if (busy > period && !(quick && ++settle >= SETTLE_VISITS))
			return SKIP_BUSY;
		clock_idle = timing;
		busy = 0;
		settle = 0;
		return SLEEP;
	}
	// The Mac thread leaves the idle point: after a skip, `now` is the
	// visit's own reading; after a wait, a reading taken on waking.
	void left(int64_t now) { resumed = now; }
};

// The same rule for a Mac behind the desktop (minimised or deactivated):
// video_desk.cpp, DeskIdleWait. The name says what it paces; the rule is
// the foreground's.
typedef ForegroundPace IdlePace;

// The Mac's 60.15 Hz period, 16.625 ms (main_macbox.cpp has the same
// value as TICK_PERIOD_NS).
static const int64_t MAC_TICK_PERIOD_NS = 16625000;

// A background Mac that is computing or timing (IdlePace says skip) does
// not sleep at its idle point, and the background pause (main_macbox.cpp,
// background_idle) does not start at the end of that visit: DeskCanNap
// asks can_nap(), which holds the nap.
//
// When a visit sleeps, the caller sleeps itself and reports the clock on
// waking (woke). A nap that may follow the visit ends elsewhere: the
// caller reports the clock at the first 60 Hz interrupt after it
// (nap_over), which the pause delivers as it ends. If no interrupt came
// before the next visit (input ended the nap at once), that visit counts
// no gap, as a first visit does, so that a nap is never taken for work.
struct BackgroundPace {
	IdlePace pace;
	bool hold = false;	// this visit skipped: no nap at its end
	bool napped = false;	// a nap may have followed the last visit
	unsigned asks = 0;	// can_nap() calls this visit
	uint32_t skip_busy = 0, skip_timing = 0, naps_held = 0;

	// Every visit to the idle point, with an event or not.
	void begin()
	{
		hold = false;
		asks = 0;
	}
	// A visit with no event. True: skip (no sleep, no nap).
	bool visit(int64_t now, uint32_t calls, int64_t period)
	{
		if (napped) {
			pace.left(0);
			napped = false;
		}
		IdlePace::Verdict v = pace.visit(now, calls, period);
		if (v == IdlePace::SLEEP) return false;
		if (v == IdlePace::SKIP_BUSY) skip_busy++;
		else skip_timing++;
		hold = true;
		pace.left(now);
		return true;
	}
	void woke(int64_t now) { pace.left(now); }
	void nap_over(int64_t now)
	{
		if (!napped) return;
		pace.left(now);
		napped = false;
	}
	// DeskCanNap: `allowed` is the nap rule's own answer. The pause asks
	// once to decide and again just before it waits; a second yes means
	// a nap is about to start.
	bool can_nap(bool allowed)
	{
		if (!allowed) return false;
		if (hold) {
			if (!asks++) naps_held++;
			return false;
		}
		if (++asks >= 2) napped = true;
		return true;
	}
};

// The tick deadlines on CLOCK_MONOTONIC: origin + k * period, k >= 1.
// `period` is the spacing of the timer's expiries: the tick signal's
// interval, 16.667 ms on a 60 Hz kernel, not the Mac's 16.625 ms period
// (main_macbox.cpp, wait_tick_ns), or the deadlines drift off the ticks.
// The tick signal's timer and the tick thread both start their schedule
// at `origin` (main_macbox.cpp). The tick thread may later move its
// schedule after a stall; a wait capped at a stale phase only ends early,
// and the Mac comes back and waits again.
struct TickPhase {
	int64_t origin = 0, next = 0;

	void start(int64_t t)
	{
		origin = t;
		next = 0;
	}
	// The first tick deadline after `now`. Steps from the last answer;
	// divides only when that is far off (one 64-bit divide on 68k).
	int64_t after(int64_t now, int64_t period)
	{
		if (!origin) return now + period;
		if (now < origin) return origin + period;
		if (!next || next - now > period || now - next > 16 * period) {
			int64_t k = (now - origin) / period;
			next = origin + k * period;
		}
		while (next <= now) next += period;
		return next;
	}
};

// The absolute end of an idle wait of `periods` periods that starts at
// `now`: the periods-th tick deadline, never later than now + failsafe,
// the relative limit the wait had before. *by_tick says whether the tick
// deadline was the earlier of the two.
static inline int64_t wait_until(TickPhase &phase, int64_t now, unsigned periods,
                                 int64_t period, int64_t failsafe, bool *by_tick)
{
	int64_t tick = phase.after(now, period) + (int64_t)(periods ? periods - 1 : 0) * period;
	int64_t limit = now + failsafe;
	*by_tick = tick < limit;
	return *by_tick ? tick : limit;
}
#endif
