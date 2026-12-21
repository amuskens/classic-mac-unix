/* Host test of the MacBox priority ladder (mac_priority.h). */
#include <assert.h>
#include <stdio.h>
#include "mac_priority.h"
#include "launch_boost.h"

static MacRung rung(int active, int exclusive, int fullscreen, int foreground, int playing, int ladder)
{
	MacState s = {active, exclusive, fullscreen, exclusive || foreground, playing, ladder};
	return mac_rung(&s);
}

int main(void)
{
	/* The table in mac_priority.h. */
	MacRung r;
	assert(rung(1, 1, 1, 0, 0, 1).main_nice == -3 && !rung(1, 1, 1, 0, 0, 1).tick);
	r = rung(1, 1, 1, 0, 1, 1);
	assert(r.main_nice == -3 && r.tick && r.tick_nice == -4);
	r = rung(1, 0, 0, 1, 1, 1);
	assert(rung(1, 0, 0, 1, 0, 1).main_nice == -2 && r.main_nice == -2 && r.tick_nice == -3);
	r = rung(1, 0, 0, 0, 1, 1);
	assert(rung(1, 0, 0, 0, 0, 1).main_nice == 2 && r.main_nice == 1 && r.tick && r.tick_nice == -1);
	r = rung(0, 0, 0, 0, 1, 1);
	assert(rung(0, 0, 0, 0, 0, 1).main_nice == 10 && r.main_nice == 9 && r.sound && !r.tick);
	r = rung(0, 1, 0, 0, 1, 1);
	assert(rung(0, 0, 0, 1, 0, 1).main_nice == 15 && r.main_nice == 14 && !r.tick);
	/* An active Mac in a Space that is not shown is not full-screen. */
	assert(rung(1, 1, 0, 0, 0, 1).main_nice == -2);
	assert(desk_nice(1) == -5 && desk_nice(0) == -3);
	/* The tick slice makes the tick thread preempt default (0.7 ms)
	 * tasks on waking, but not desk (0.2 ms). */
	assert(MAC_TICK_SLICE_NS < 700000 && MAC_TICK_SLICE_NS > 200000);

	/* The rules, over every state. */
	for (int i = 0; i < 64; i++) {
		int active = i & 1, exclusive = i >> 1 & 1, fullscreen = i >> 2 & 1;
		int foreground = i >> 3 & 1, playing = i >> 4 & 1, ladder = i >> 5 & 1;
		int favor = exclusive || foreground;
		r = rung(active, exclusive, fullscreen, foreground, playing, ladder);
		MacRung silent = rung(active, exclusive, fullscreen, foreground, 0, ladder);
		/* Switched off: exactly the rules before the ladder. */
		if (!ladder)
			assert(r.main_nice == (favor ? (active ? -2 : 15) : (active ? 2 : 10)) &&
			       !r.sound && !r.tick);
		assert(!silent.sound && !silent.tick);
		/* Sound moves the main thread at most one step, never down. */
		assert(r.sound == (ladder && playing));
		assert(r.main_nice <= silent.main_nice && r.main_nice >= silent.main_nice - MAC_SOUND_STEP);
		/* The active Mac's tick thread is above its main thread and
		 * above every Mac helper thread at 0; behind, it is untouched. */
		assert(r.tick == (r.sound && active));
		if (r.tick) assert(r.tick_nice < r.main_nice && r.tick_nice < 0);
		/* desk ranks above every Mac thread. */
		assert(desk_nice(ladder) < r.main_nice);
		if (r.tick) assert(desk_nice(ladder) < r.tick_nice);
		/* A Mac behind, even playing, ranks below any active Mac, even
		 * a silent one with the Auto setting, and its tick thread (at
		 * 0) below the active Mac's raised tick thread. */
		if (!active)
			for (int j = 0; j < 64; j += 2) {
				MacRung a = rung(1, j >> 1 & 1, j >> 2 & 1, j >> 3 & 1, j >> 4 & 1, ladder);
				assert(r.main_nice > a.main_nice);
				if (a.tick) assert(a.tick_nice < 0);
			}
	}
	/* One ladder: full-screen above front above behind, silent and
	 * playing, main and tick threads. */
	assert(rung(1, 1, 1, 0, 0, 1).main_nice < rung(1, 0, 0, 1, 0, 1).main_nice);
	assert(rung(1, 1, 1, 0, 1, 1).tick_nice < rung(1, 0, 0, 1, 1, 1).tick_nice);
	assert(rung(1, 0, 0, 1, 1, 1).tick_nice < rung(1, 0, 0, 0, 1, 1).tick_nice);
	assert(rung(1, 0, 0, 0, 1, 1).main_nice < rung(0, 0, 0, 0, 1, 1).main_nice);
	/* The launch boost stays below desk with or without the ladder. */
	assert(LAUNCH_BOOST_NICE > desk_nice(1) && LAUNCH_BOOST_NICE >= desk_nice(0));

	/* Hold: playing until a second after the last block, across a wrap. */
	uint32_t now = 0xfffffe00u, until = mac_sound_until(now);
	assert(until && mac_sound_playing(until, now) && mac_sound_playing(until, now + 999));
	assert(!mac_sound_playing(until, now + 1000) && !mac_sound_playing(0, now));
	assert(mac_sound_until(0xffffffffu - MAC_SOUND_HOLD_MS + 1) == 1);
	puts("PASS: Mac priority ladder, sound rung, hold and switch");
	return 0;
}
