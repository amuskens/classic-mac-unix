#ifndef MACBOX_BACKGROUND_H
#define MACBOX_BACKGROUND_H
#include <stdint.h>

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
