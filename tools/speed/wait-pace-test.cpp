// SPDX-License-Identifier: GPL-2.0-or-later
// Host test of macbox/basilisk/wait_pace.h: when a foreground or
// background Mac may sleep at its idle point, when a background Mac may
// start its pause, and where an idle wait must end.
// make -C tools/speed test
#include "../../macbox/basilisk/wait_pace.h"
#include <cassert>
#include <cstdio>

static const int64_t P = MAC_TICK_PERIOD_NS;	// TICK_PERIOD_NS
static const int64_t MS = 1000000;

// A Mac thread at its idle point. `work` is what it does between leaving
// one visit and arriving at the next; a sleep lasts `nap`.
struct Mac {
	ForegroundPace pace;
	int64_t now = 1000 * MS;
	uint32_t calls = 0;
	unsigned slept = 0, busy = 0, timing = 0;

	ForegroundPace::Verdict visit(int64_t work, bool clock = false, int64_t nap = P)
	{
		now += work;
		if (clock) calls++;
		ForegroundPace::Verdict v = pace.visit(now, calls, P);
		if (v == ForegroundPace::SLEEP) {
			slept++;
			now += nap;
		} else if (v == ForegroundPace::SKIP_BUSY) {
			busy++;
		} else {
			timing++;
		}
		pace.left(now);
		return v;
	}
};

// A Mac behind the desktop, as DeskIdleWait and background_idle drive
// BackgroundPace: begin() on every visit, visit() with no event, the
// sleep (idle_wait) then woke(); at the end of the visit the pause asks
// can_nap() once, and when its own rule (12 quiet visits) is met, again
// just before it waits up to six periods.
struct BgMac {
	BackgroundPace bg;
	int64_t now = 1000 * MS;
	uint32_t calls = 0;
	unsigned slept = 0, skipped = 0, naps = 0, quiet = 0;
	// DeskDirectPoll calls nap_over at the first VBL after a nap: at
	// once (the pause's pending VBL), or with input ending the nap, up to
	// a period later, if the Mac is still running by then.
	int64_t vbl_delay = 0;

	bool visit(int64_t work, bool clock = false, int64_t sleep = P)
	{
		if (bg.napped && work >= vbl_delay) bg.nap_over(now + vbl_delay);
		now += work;
		if (clock) calls++;
		bg.begin();
		bool skip = bg.visit(now, calls, P);
		if (skip) {
			skipped++;
		} else {
			slept++;
			now += sleep;
			bg.woke(now);
		}
		// background_idle: eligible needs DeskCanNap
		if (bg.can_nap(true)) {
			if (quiet < 12) quiet++;
		} else {
			quiet = 0;
		}
		if (quiet == 12 && bg.can_nap(true)) {
			naps++;
			now += 6 * P;
		}
		return skip;
	}
};

int main()
{
	// An idle Mac returns within a millisecond or a few: it sleeps on
	// every visit, from the first one on.
	{
		Mac m;
		for (int i = 0; i < 600; i++)
			assert(m.visit(1 * MS + (i % 5) * MS) == ForegroundPace::SLEEP);
	}
	// A slow idle loop (an SE/30) that takes most of a period between
	// wakes still sleeps every time: it never computes a whole period.
	{
		Mac m;
		for (int i = 0; i < 600; i++)
			assert(m.visit(15 * MS) == ForegroundPace::SLEEP);
	}
	// A Mac computing for more than a period between visits never
	// sleeps; when it is idle again, it sleeps from its second quick
	// visit on.
	{
		Mac m;
		m.visit(1 * MS);
		for (int i = 0; i < 100; i++)
			assert(m.visit(40 * MS) == ForegroundPace::SKIP_BUSY);
		assert(m.visit(1 * MS) == ForegroundPace::SKIP_BUSY);
		assert(m.visit(1 * MS) == ForegroundPace::SLEEP);
		assert(m.visit(1 * MS) == ForegroundPace::SLEEP);
	}
	// Work in chunks under a period: the first chunk after a sleep may
	// sleep, the accumulated work then exceeds a period and it does not.
	{
		Mac m;
		m.visit(1 * MS);
		assert(m.visit(10 * MS) == ForegroundPace::SLEEP);
		assert(m.visit(10 * MS) == ForegroundPace::SLEEP);	// slept before: 10 ms only
		// without a sleep in between the chunks add up
		ForegroundPace p;
		int64_t t = 1000 * MS;
		p.visit(t, 0, P);
		p.left(t);
		t += 10 * MS;
		assert(p.visit(t, 0, P) == ForegroundPace::SLEEP);
		// a skip for another reason (a clock read) keeps the 10 ms
		p.left(t);
		t += 10 * MS;
		assert(p.visit(t, 1, P) == ForegroundPace::SKIP_TIMING);
		p.left(t);
		t += 10 * MS;
		assert(p.visit(t, 1, P) == ForegroundPace::SKIP_BUSY);
	}
	// Speedometer: a pass that reads _Microseconds and comes to the idle
	// point never sleeps, short or long.
	{
		Mac m;
		m.visit(1 * MS);
		for (int i = 0; i < 200; i++)
			assert(m.visit((i % 3 ? 9 : 30) * MS, true) != ForegroundPace::SLEEP);
		assert(m.slept == 1);
		// The test ends: idle again after two quick visits.
		assert(m.visit(1 * MS) == ForegroundPace::SKIP_BUSY);
		assert(m.visit(1 * MS) == ForegroundPace::SLEEP);
	}
	// A clock read in a long pass followed by a quick visit without one:
	// the stretch was longer than a period, so no sleep yet.
	{
		Mac m;
		m.visit(1 * MS);
		assert(m.visit(5 * MS, true) == ForegroundPace::SKIP_TIMING);
		assert(m.visit(20 * MS) == ForegroundPace::SKIP_BUSY);
		assert(m.visit(1 * MS) == ForegroundPace::SKIP_BUSY);
		assert(m.visit(1 * MS) == ForegroundPace::SLEEP);
	}
	// An idle application that reads the clock on every null event: after
	// IDLE_CLOCK_POLLS quick visits it sleeps on every visit again.
	{
		Mac m;
		m.visit(1 * MS);
		unsigned skips = 0;
		for (int i = 0; i < 600; i++)
			if (m.visit(2 * MS, true) != ForegroundPace::SLEEP) skips++;
			else assert(m.pace.clock_idle);
		assert(skips <= ForegroundPace::IDLE_CLOCK_POLLS + ForegroundPace::SETTLE_VISITS);
		assert(m.slept >= 590);
		// a long pass with a clock read ends that: it is timing again
		assert(m.visit(30 * MS, true) == ForegroundPace::SKIP_TIMING);
	}
	// Clock steps backwards or a first visit: no gap.
	{
		ForegroundPace p;
		assert(p.visit(5 * MS, 0, P) == ForegroundPace::SLEEP);
		p.left(100 * MS);
		assert(p.visit(50 * MS, 0, P) == ForegroundPace::SLEEP);
	}

	// Background: an idle Mac sleeps on every visit and still naps after
	// every 12 quiet visits; no nap is held.
	{
		BgMac m;
		for (int i = 0; i < 600; i++)
			assert(!m.visit(1 * MS + (i % 5) * MS));
		assert(m.slept == 600 && m.naps >= 40);
		assert(m.bg.naps_held == 0 && m.bg.skip_busy == 0 && m.bg.skip_timing == 0);
	}
	// Background: a slow idle loop (an SE/30, 15 ms a pass) still sleeps
	// every time and naps.
	{
		BgMac m;
		for (int i = 0; i < 600; i++)
			assert(!m.visit(15 * MS));
		assert(m.naps >= 40 && m.bg.naps_held == 0);
	}
	// Background: a computing Mac never sleeps and never naps; each
	// skipped visit holds its nap. Idle again, it sleeps from its second
	// quick visit on and naps again 12 quiet visits later.
	{
		BgMac m;
		m.visit(1 * MS);
		for (int i = 0; i < 100; i++)
			assert(m.visit(40 * MS));
		assert(m.slept == 1 && m.naps == 0);
		assert(m.bg.skip_busy == 100 && m.bg.naps_held == 100);
		assert(m.visit(1 * MS));
		assert(!m.visit(1 * MS));
		assert(!m.visit(1 * MS));
		unsigned naps = m.naps;
		for (int i = 0; i < 12; i++)
			m.visit(1 * MS);
		assert(m.naps > naps);
	}
	// Background: the hold lasts only for the visit that skipped.
	{
		BackgroundPace b;
		b.begin();
		b.visit(1000 * MS, 0, P);
		b.woke(1001 * MS);
		b.begin();
		assert(b.visit(1100 * MS, 0, P));	// 99 ms of work
		assert(!b.can_nap(true) && !b.can_nap(true) && b.naps_held == 1);
		assert(!b.can_nap(false) && b.naps_held == 1);	// not allowed anyway: not counted
		b.begin();
		assert(b.can_nap(true));
	}
	// Background: Speedometer behind the desktop, reading _Microseconds
	// on each pass, never sleeps; after the test two quick visits settle.
	{
		BgMac m;
		m.visit(1 * MS);
		for (int i = 0; i < 200; i++)
			assert(m.visit((i % 3 ? 9 : 30) * MS, true));
		assert(m.slept == 1 && m.naps == 0 && m.bg.skip_timing == 200 && m.bg.naps_held == 200);
		assert(m.visit(1 * MS));
		assert(!m.visit(1 * MS));
	}
	// Background: an idle application reading the clock on every null
	// event sleeps again after IDLE_CLOCK_POLLS quick visits.
	{
		BgMac m;
		m.visit(1 * MS);
		for (int i = 0; i < 600; i++)
			m.visit(2 * MS, true);
		assert(m.skipped <= IdlePace::IDLE_CLOCK_POLLS + IdlePace::SETTLE_VISITS);
		assert(m.slept >= 590 && m.naps >= 40);
	}
	// Background: a nap is not taken for work. The pause's VBL marks
	// where the Mac resumed: a Mac that computes after a nap skips at
	// once and its nap is held.
	{
		BgMac m;
		while (!m.naps)
			assert(!m.visit(1 * MS));
		for (int i = 0; i < 50; i++)
			assert(!m.visit(1 * MS));	// idle between naps: sleeps
		unsigned naps = m.naps;
		assert(m.visit(40 * MS));
		assert(m.visit(40 * MS) && m.naps == naps && m.bg.naps_held == 2);
	}
	// Input ends a nap with no VBL pending: the next VBL comes up to a
	// period later. A visit before it counts no gap; work longer than
	// that is still seen at the first visit, less the period.
	{
		BgMac m;
		m.vbl_delay = P;
		while (!m.naps)
			assert(!m.visit(1 * MS));
		for (int i = 0; i < 50; i++)
			assert(!m.visit(1 * MS));	// no VBL before the visit: no gap
		unsigned naps = m.naps;
		assert(m.visit(40 * MS));	// 40 ms, seen as 23 ms
		assert(m.visit(40 * MS) && m.naps == naps);
	}

	// Tick deadlines: origin + k * period, strictly after now.
	{
		TickPhase ph;
		assert(ph.after(123, P) == 123 + P);	// no origin: one period
		const int64_t o = 5000 * MS + 123;
		ph.start(o);
		assert(ph.after(o - 1, P) == o + P);
		assert(ph.after(o, P) == o + P);
		for (int64_t now = o; now < o + 3000 * MS; now += 997 * 1000 + 13) {
			int64_t d = ph.after(now, P);
			assert(d > now && d - now <= P && (d - o) % P == 0);
		}
		// far jumps resync
		int64_t far = o + 7200LL * 1000 * MS + 17;
		int64_t d = ph.after(far, P);
		assert(d > far && d - far <= P && (d - o) % P == 0);
		d = ph.after(o + 10 * MS, P);
		assert(d == o + P);
	}
	// Wait ends: never later than the old failsafe, at the tick
	// deadline when that comes first.
	{
		TickPhase ph;
		const int64_t o = 1000 * MS;
		ph.start(o);
		bool by_tick;
		// one period, 10 ms failsafe: 4 ms before a tick ends at the tick
		int64_t now = o + 3 * P - 4 * MS;
		assert(wait_until(ph, now, 1, P, 10 * MS, &by_tick) == o + 3 * P && by_tick);
		// 12 ms before it the failsafe is earlier
		now = o + 3 * P - 12 * MS;
		assert(wait_until(ph, now, 1, P, 10 * MS, &by_tick) == now + 10 * MS && !by_tick);
		// a quiet wait of 8 periods ends at the 8th deadline, not 175 ms
		now = o + 10 * P + 3 * MS;
		assert(wait_until(ph, now, 8, P, 175 * MS, &by_tick) == o + 18 * P && by_tick);
		// a held wait: failsafe periods * P is never the earlier
		assert(wait_until(ph, now, 8, P, 8 * P, &by_tick) == o + 18 * P && by_tick);
	}
	// A 60 Hz kernel's timer fires every jiffy, 16.667 ms, not every
	// 16.625 ms period. Deadlines stepped by the interval stay on its
	// expiries; stepped by the period they drift 42 us a tick and are a
	// whole tick early after about 6.6 s.
	{
		const int64_t J = 16666667;	// tick_interval.interval at HZ=60
		const int64_t o = 2000 * MS + 777;
		TickPhase on, off;
		on.start(o);
		off.start(o);
		bool by_tick;
		int64_t worst_on = 0, worst_off = 0;
		for (int64_t k = 1; k <= 60 * 60; k++) {	// a minute of ticks
			int64_t now = o + k * J - 5 * MS;	// 5 ms before expiry k
			int64_t d = wait_until(on, now, 1, J, 10 * MS, &by_tick);
			assert(by_tick && d == o + k * J);
			int64_t e = o + k * J - wait_until(off, now, 1, P, 10 * MS, &by_tick);
			if (e < 0) e = -e;
			if (d - (o + k * J) > worst_on) worst_on = d - (o + k * J);
			if (e > worst_off) worst_off = e;
		}
		assert(worst_on == 0);
		assert(worst_off >= 4 * MS);	// the old step: up to the failsafe off the ticks
		// a held wait of 8 ticks: its failsafe of 8 intervals is never the earlier
		int64_t now = o + 600 * J + 3 * MS;
		assert(wait_until(on, now, 8, J, 8 * J, &by_tick) == o + 608 * J && by_tick);
	}
	printf("wait-pace: ok\n");
	return 0;
}
