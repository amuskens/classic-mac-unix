#ifndef MACBOX_BACKGROUND_H
#define MACBOX_BACKGROUND_H
#include <stdint.h>
#include <string.h>

// Only stretch an application's *own* repeated empty event waits. A long
// gap measured from the end of our previous wait means it has been working.
// Both counters wrap. Only the Mac thread owns this state.
struct ForegroundIdle {
	uint32_t generation = 0, since = 0, resumed = 0;
	unsigned visits = 0;

	bool ready(bool eligible, uint32_t gen, uint32_t tick)
	{
		if (!eligible || !visits || gen != generation || tick - resumed > 2) {
			generation = gen;
			since = tick;
			visits = 0;
		}
		if (eligible && visits < 32) ++visits;
		return visits == 32 && tick - since >= 120;
	}
};

// State belongs to the emulation thread. Allow repeated *idle* visits only.
// A new event, foreground work, long gap, or activity on the desktop resets
// the grace period. A background app may deliberately leave an event at the
// queue head while it asks for other events. Whose visit it is must stay
// out of `eligible`: see background_idle_helper().
struct BackgroundIdle {
	uint32_t last_head, last_generation, last_tick;
	unsigned quiet;

	bool ready(bool eligible, uint32_t head, uint32_t generation, uint32_t tick)
	{
		if (!eligible || generation != last_generation || head != last_head || tick - last_tick > 20)
			quiet = 0;
		else if (quiet < 12)
			quiet++;
		last_tick = tick;
		last_head = head;
		last_generation = generation;
		return quiet == 12;
	}
};

// A Mac started from the Finder runs the Finder and the Linux Toolbox
// agent beside its application. Both reach the idle point several times a
// second (the agent asks for an event every 15 ticks), so a grace period
// that only the application's own visits kept alive would never complete.
// `name` is CurApName, a Pascal string. A visit by any other process
// neither pauses the Mac nor restarts the grace period.
static inline bool background_idle_helper(const uint8_t *name)
{
	return (name[0] == 6 && !memcmp(name + 1, "Finder", 6)) ||
	       (name[0] == 13 && !memcmp(name + 1, "Linux Toolbox", 13));
}

// Which Macs pause in the background (docs/app-macs.md). MACBOX_APP_NAP=0
// turns the pause off for any Mac. A Mac started from a profile needs
// MACBOX_APP_NAP=1, which macbox-app sets for a profile that opted in. An
// application launched from the Finder has no profile to opt in with. From
// the code an idle one returns from a 10 ms sleep about 50 times a second
// (not measured, docs/quadra-speed.md), so it pauses unless told not to.
static inline bool background_nap_wanted(bool profile_app, bool local_app, const char *setting)
{
	if (setting && setting[0] == '0' && !setting[1]) return false;
	if (setting && setting[0] == '1' && !setting[1]) return profile_app || local_app;
	return local_app;
}

// How many 60 Hz periods one background pause may cover, 0 for none on
// this visit. `budget` counts the whole periods before the next Time
// Manager deadline, seven at most. With tick batching a pause ends one
// period early, for an ordinary tick sleep that may already have begun.
// Without it a pause lasts up to 120 ms and needs all seven.
static inline unsigned background_nap_periods(bool batching, unsigned budget)
{
	if (!batching) return budget >= 7;
	if (budget <= 2) return 0;
	return budget > 7 ? 6 : budget - 1;
}

// A Mac whose window the desktop has not shown yet is still launching
// and must not pause in the background, so that a launch is never slower
// than without the pause. An application that shows no window of its own
// may pause three minutes after the first time it is idle in the
// background (the count starts here, not at launch). Macs without a window layout (preloads)
// are not held. `ticks` is the Mac's Ticks. Only the Mac thread uses it.
struct LaunchNap {
	bool started = false;
	uint32_t since = 0;

	bool allowed(bool shapes, bool shown, uint32_t ticks)
	{
		if (!shapes || shown) return true;
		if (!started) {
			started = true;
			since = ticks;
		}
		return ticks - since >= 180 * 60;
	}
};
#endif
