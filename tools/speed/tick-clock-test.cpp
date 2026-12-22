// Host: c++ -std=c++11 -O2 tools/speed/tick-clock-test.cpp -o /tmp/tick-test
#include "../../macbox/basilisk/tick_clock.h"
#include "../../macbox/basilisk/background.h"
#include <cassert>
#include <cstdlib>
#include <cstring>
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

	// A Mac started from the Finder: the application, the Finder and the
	// Linux Toolbox agent all reach the idle point. About 50 visits a
	// second, the agent's every 15 ticks and the Finder's every 60.
	{
		const uint8_t app[] = "\5Quill", finder[] = "\6Finder", agent[] = "\15Linux Toolbox",
			other[] = "\6Helper", near[] = "\6finder";
		assert(background_idle_helper(finder) && background_idle_helper(agent));
		assert(!background_idle_helper(app) && !background_idle_helper(other));
		assert(!background_idle_helper(near) && !background_idle_helper((const uint8_t *)"\5Linux Toolbox"));
		// `strict` is the rule of before: only the application's own
		// visits were eligible, so the others restarted the grace. A
		// visit takes 1.2 ticks, or the 7 of a pause.
		for (bool strict : { true, false }) {
			BackgroundIdle bg = {};
			unsigned pauses = 0, visits = 0, foreign = 0, slept = 0;
			const uint32_t first = UINT32_MAX - 300;
			uint32_t tick = first, agent_due = tick, finder_due = tick + 7;
			for (; visits < 1000 && int32_t(tick) < 1200; ++visits) {
				const uint8_t *who = app;
				if (int32_t(tick - agent_due) >= 0) {
					who = agent;
					agent_due = tick + 15;
				} else if (int32_t(tick - finder_due) >= 0) {
					who = finder;
					finder_due = tick + 60;
				} else if (visits % 97 == 50) {
					who = other;
				}
				bool context = who == app || (!strict && background_idle_helper(who));
				bool pause = bg.ready(strict ? who == app : true, 0, 0, tick) && context;
				if (pause && who == other) ++foreign;
				if (pause) {
					++pauses;
					slept += 6;
				}
				tick += pause ? 7 : visits % 5 ? 1 : 2;
			}
			assert(!foreign);
			// About 20 s. Before: one pause a second at best, an
			// eighth of the time. Now: about six sevenths of it.
			uint32_t ticks = tick - first;
			if (strict) assert(slept * 6 < ticks);
			else assert(pauses > visits * 9 / 10 && slept * 5 > ticks * 4);
		}
		// Input, a new event or work for more than 20 ticks still restart it.
		BackgroundIdle bg = {};
		assert(!bg.ready(false, 0, 0, 0));
		for (uint32_t t = 1; t <= 12; ++t) assert(bg.ready(true, 0, 0, t) == (t == 12));
		assert(!bg.ready(true, 0, 1, 13));
		for (uint32_t t = 14; t <= 25; ++t) assert(bg.ready(true, 0, 1, t) == (t == 25));
		assert(!bg.ready(true, 8, 1, 26));
		assert(!bg.ready(true, 8, 1, 47));
		assert(!bg.ready(false, 8, 1, 48));
	}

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

	// A launching Mac (its window not shown yet) never pauses in the
	// background, unless no window comes for three minutes.
	{
		LaunchNap n;
		assert(n.allowed(false, false, 100) && !n.started);	// no layout: a preload
		assert(n.allowed(true, true, 100) && !n.started);
		assert(!n.allowed(true, false, 1000) && n.started);
		assert(!n.allowed(true, false, 1000 + 180 * 60 - 1));
		assert(n.allowed(true, false, 1000 + 180 * 60));
		assert(n.allowed(true, true, 1001));
		LaunchNap wrap;
		assert(!wrap.allowed(true, false, 0xffffff00u));
		assert(!wrap.allowed(true, false, 0x100u));
		assert(wrap.allowed(true, false, 0xffffff00u + 180 * 60));
		LaunchNap zero;
		assert(!zero.allowed(true, false, 0) && zero.started);
		assert(!zero.allowed(true, false, 180 * 60 - 1) && zero.allowed(true, false, 180 * 60));
	}

	// The next Time Manager deadline bounds an idle wait. A task that is
	// already due limits nothing: it runs at the next 60 Hz service. The
	// Quadra's Finder-launched Macs always had one 30 to 520 ms overdue,
	// which held every pause at zero (docs/quadra-speed.md).
	{
		const int32_t P = 16625000;
		IdleDeadline none;
		assert(none.periods(7, P) == 7 && none.periods(9, P) == 9);
		IdleDeadline overdue;
		overdue.task(0, -39000000);
		overdue.task(-1, 480000000);		// 520 ms late, as two timespecs subtract
		overdue.task(0, 0);			// due now
		overdue.task(-5, 0);			// long overdue
		assert(overdue.periods(7, P) == 7);
		assert(background_nap_periods(true, overdue.periods(7, P)) == 6);
		// The earliest future deadline wins, overdue ones beside it or not.
		IdleDeadline mixed;
		mixed.task(0, -31000000);
		mixed.task(0, 90000000);		// 90 ms: five whole periods
		mixed.task(0, 200000000);
		assert(mixed.periods(9, P) == 5);
		assert(background_nap_periods(true, mixed.periods(7, P)) == 4);
		// A deadline inside the next period still allows a single one.
		IdleDeadline soon;
		soon.task(0, 5000000);
		assert(soon.periods(7, P) == 1 && background_nap_periods(true, soon.periods(7, P)) == 0);
		// Across a second boundary, and far away.
		IdleDeadline split;
		split.task(1, -950000000);		// 50 ms
		assert(split.periods(9, P) == 3);
		IdleDeadline far;
		far.task(2, 0);
		far.task(INT64_C(1) << 40, 0);
		assert(far.periods(9, P) == 9);
		IdleDeadline second;
		second.task(1, 999999999);		// just under 2 s
		assert(second.periods(9, P) == 9);
	}

	// The VBL queue runs once for each period of an idle pause, and once
	// for any number of ticks that piled up behind a busy Mac.
	{
		PendingTicks t;
		t.post();
		assert(t.vbl_services() == 1 && t.take() == 1);
		t.post(6); // a shared pause
		assert(t.vbl_services() == 6 && t.take() == 6);
		for (int i = 0; i < 9; ++i) t.post(); // masked interrupts
		assert(t.vbl_services() == 1 && t.take() == 9);
		t.post(6);
		t.post();
		t.post(3);
		assert(t.vbl_services() == 8 && t.take() == 10);
		t.post(40); // never a long burst
		assert(t.vbl_services() == 9 && t.vbl_services() == 1 && t.take() == 40);
		t.elapsed = false; // MACBOX_ELAPSED_TICKS=0
		t.post(6);
		assert(t.vbl_services() == 1 && t.take() == 1);
	}

	// The tick signal: one signal pays its expiry and the overruns. Only
	// a held pause counts them as slept; a busy Mac that took the
	// signal late gets one VBL service, as with ticks posted one by one.
	{
		TickSignalCount on_time(0, false), late(4, false), pause(5, true), short_pause(0, true);
		assert(on_time.periods == 1 && !on_time.slept && !on_time.dropped);
		assert(late.periods == 5 && !late.slept);
		assert(pause.periods == 6 && pause.slept == 5);
		assert(short_pause.periods == 1 && !short_pause.slept);
		TickSignalCount bad(-3, false);	// never fewer than the expiry itself
		assert(bad.periods == 1);

		// A 60 Hz kernel runs the timer at its jiffy (16.667 ms), longer
		// than the period: an hour of expiries pays an hour of periods.
		TickInterval hz60, hz100;
		hz60.init(16625000, 16666667);
		hz100.init(16625000, 10000000);
		assert(hz60.rounded() && hz60.interval == 16666667 && !hz100.rounded());
		assert(hz100.periods(1) == 1 && hz100.periods(7) == 7);
		uint64_t paid = 0;
		for (int i = 0; i < 60 * 3600; ++i) {
			TickSignalCount c(0, false);
			c.pace(hz60);
			assert(c.periods == 1 || c.periods == 2);
			paid += c.periods;
		}
		// 3600 s / 16.625 ms = 216541.35: the remainder carries over
		assert(paid == 216541);
		// Overruns and a held pause are paced the same way
		TickInterval iv;
		iv.init(16625000, 16666667);
		TickSignalCount held(59, true);		// 60 expiries, the cap
		held.pace(iv);
		assert(held.periods == 60 && held.slept == 59);
		for (int i = 0; i < 338; ++i)		// 398 expiries so far
			assert(iv.periods(1) == 1);
		TickSignalCount crossing(1, false);	// the 399th crosses a period
		crossing.pace(iv);
		assert(crossing.periods == 3 && crossing.slept == 0);
		TickSignalCount one(0, true);		// a pause that took one expiry
		iv.init(16625000, 16666667);
		one.pace(iv);
		assert(one.periods == 1 && one.slept == 0);
		// More than a second behind (a stopped process): a second is paid
		TickSignalCount stall(3600 * 60, true);
		assert(stall.periods == 60 && stall.slept == 59 && stall.dropped == 3600 * 60 + 1 - 60);

		PendingTicks t;
		t.fold(on_time.periods, on_time.slept);
		assert(t.vbl_services() == 1 && t.take() == 1);
		t.fold(late.periods, late.slept);
		t.fold(on_time.periods, on_time.slept);
		assert(t.vbl_services() == 1 && t.take() == 6);
		t.fold(pause.periods, pause.slept);	// as the shared pause, post(6)
		assert(t.vbl_services() == 6 && t.take() == 6);
		t.post();			// a restored interrupt beside a signal
		t.fold(0, 0);
		assert(t.vbl_services() == 1 && t.take() == 1);
	}

	// Ticks follow the clock: whatever pattern the signals arrive in,
	// the Mac is paid one period per expiry the kernel counted.
	{
		PendingTicks t;
		uint32_t ticks = 0, expiries = 0;
		srand(7);
		for (int i = 0; i < 100000; ++i) {
			int overrun = rand() % 9 == 0 ? rand() % 7 : 0;
			TickSignalCount c(overrun, rand() % 5 == 0);
			expiries += 1 + overrun;
			t.fold(c.periods, c.slept);
			if (rand() % 3 == 0) {
				t.vbl_services();
				ticks += t.take();
			}
		}
		ticks += t.take();
		assert(ticks == expiries);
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
