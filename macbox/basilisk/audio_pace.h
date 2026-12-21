#ifndef MACBOX_AUDIO_PACE_H
#define MACBOX_AUDIO_PACE_H
// How many sound blocks the Mac owes at a 60 Hz interrupt, by the sample
// clock (audio_macbox.cpp, docs/control-panels.md). The Sound Manager is
// pulled from the Mac's 60 Hz interrupt. One block per handled interrupt
// lost a block whenever ticks merged behind masked interrupts, and the
// tick (60.15 Hz) outran the 368-frame blocks at 22050 Hz (59.92 a
// second), which overflowed desk's 3-block queue about every 4.3 s.
// Keep a debt of frames on CLOCK_MONOTONIC instead (on m68k the same
// jiffies-plus-VIA time base as desk and the Quadra driver): each
// interrupt produces the whole blocks owed, at most `max`; a longer stall
// forgives the rest. Pure state, tested on the host (tools/speed).
#include <stdint.h>

struct AudioPace {
	uint64_t last_ns = 0;	// 0: no stream
	uint32_t rem = 0;	// ns * rate below one frame, in units of 1/1e9 frame
	uint32_t due = 0;	// frames owed
	uint32_t dropped = 0;	// frames forgiven after stalls (counter)
	uint32_t extra = 0;	// blocks beyond one at an interrupt (counter)
	uint32_t skipped = 0;	// interrupts that owed no block (counter)

	// Blocks to produce now, 0..max. The first call of a stream gives
	// one block and half a block of credit, so ordinary jitter in when
	// the interrupt is taken neither skips nor doubles a block.
	unsigned step(uint64_t now, unsigned rate, unsigned frames, unsigned max)
	{
		if (!last_ns) {
			last_ns = now;
			rem = 0;
			due = frames / 2;
			return 1;
		}
		uint64_t d = now > last_ns ? now - last_ns : 0;
		last_ns = now;
		if (d > 1000000000u) d = 1000000000u;	// forgiven below anyway
		uint64_t num = d * rate + rem;
		uint32_t whole = (uint32_t)(num / 1000000000u);
		rem = (uint32_t)(num - (uint64_t)whole * 1000000000u);
		due += whole;
		unsigned n = due / frames;
		if (n > max) {
			uint32_t keep = due % frames;
			dropped += due - max * frames - keep;
			due = max * frames + keep;
			n = max;
		}
		due -= n * frames;
		if (!n) skipped++;
		else extra += n - 1;
		return n;
	}
	// The stream stopped: nothing is owed while silent.
	void stop() { last_ns = 0; due = 0; rem = 0; }
};
#endif
