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
	assert(rung(1, 1, 1, 0, 0, 1).main_nice == -3);
	assert(rung(1, 1, 1, 0, 1, 1).main_nice == -4 && rung(1, 1, 1, 0, 1, 1).tick_nice == -4);
	assert(rung(1, 0, 0, 1, 0, 1).main_nice == -2 && rung(1, 0, 0, 1, 1, 1).main_nice == -3);
	assert(rung(1, 0, 0, 0, 0, 1).main_nice == 2 && rung(1, 0, 0, 0, 1, 1).main_nice == 1);
	assert(rung(0, 0, 0, 0, 0, 1).main_nice == 10 && rung(0, 0, 0, 0, 1, 1).main_nice == 9);
	assert(rung(0, 0, 0, 1, 0, 1).main_nice == 15 && rung(0, 1, 0, 0, 1, 1).main_nice == 14);
	/* An active Mac in a Space that is not shown is not full-screen. */
	assert(rung(1, 1, 0, 0, 0, 1).main_nice == -2);
	assert(desk_nice(1) == -5 && desk_nice(0) == -3);

	/* The rules, over every state. */
	for (int i = 0; i < 64; i++) {
		int active = i & 1, exclusive = i >> 1 & 1, fullscreen = i >> 2 & 1;
		int foreground = i >> 3 & 1, playing = i >> 4 & 1, ladder = i >> 5 & 1;
		MacRung r = rung(active, exclusive, fullscreen, foreground, playing, ladder);
		MacRung silent = rung(active, exclusive, fullscreen, foreground, 0, ladder);
		/* Switched off: exactly the rules before the ladder. */
		if (!ladder) {
			int favor = exclusive || foreground;
			assert(r.main_nice == (favor ? (active ? -2 : 15) : (active ? 2 : 10)) && !r.sound);
		}
		/* Sound is one step above the Mac's own rung, never more. */
		assert(r.sound == (ladder && playing));
		assert(r.main_nice == silent.main_nice - (r.sound ? MAC_SOUND_STEP : 0));
		if (r.sound) assert(r.tick_nice == r.main_nice);
		/* desk ranks above every Mac rung. */
		assert(desk_nice(ladder) < r.main_nice);
		/* A Mac behind, even playing, ranks below any active Mac, even
		 * a silent one with the Auto setting. */
		if (!active)
			for (int j = 0; j < 64; j += 2) {
				MacRung a = rung(1, j >> 1 & 1, j >> 2 & 1, j >> 3 & 1, j >> 4 & 1, ladder);
				assert(r.main_nice > a.main_nice);
			}
	}
	/* One ladder: full-screen above front above behind, for the same setting. */
	assert(rung(1, 1, 1, 0, 1, 1).main_nice < rung(1, 0, 0, 1, 1, 1).main_nice);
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
