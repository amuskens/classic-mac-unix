#ifndef MACBOX_BACKGROUND_H
#define MACBOX_BACKGROUND_H
#include <stdint.h>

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
// queue head while it asks for other events.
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
#endif
