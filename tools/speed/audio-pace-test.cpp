// Host test of MacBox's sound pacing (macbox/basilisk/audio_pace.h).
// c++ -std=c++11 -O2 tools/speed/audio-pace-test.cpp -o /tmp/audio-pace-test
#include "../../macbox/basilisk/audio_pace.h"
#include <cassert>
#include <cstdio>
#include <cstdlib>

static const unsigned RATE = 22050, FRAMES = 368, MAX = 3;
static const uint64_t TICK = 16625000;	// macbox's 60.15 Hz tick, ns

// Run `seconds` of interrupts at `period` ns, each late by up to `jitter`
// ns; returns the blocks produced.
static uint64_t run(AudioPace &p, uint64_t &now, double seconds, uint64_t period, uint64_t jitter,
		    unsigned *most = nullptr)
{
	uint64_t blocks = 0, end = now + (uint64_t)(seconds * 1e9), base = now;
	while (base < end) {
		base += period;
		now = base + (jitter ? (uint64_t)rand() % jitter : 0);
		unsigned n = p.step(now, RATE, FRAMES, MAX);
		assert(n <= MAX);
		if (most && n > *most) *most = n;
		blocks += n;
	}
	return blocks;
}

int main()
{
	// Steady ticks: the blocks follow the sample clock (59.92 a second),
	// not the tick rate (60.15), within one block over a minute.
	AudioPace p;
	uint64_t now = 5000000000u;
	uint64_t blocks = run(p, now, 60, TICK, 0);
	double want = 60.0 * RATE / FRAMES;
	assert(blocks >= want - 1 && blocks <= want + 1);
	assert(p.skipped >= 12 && p.skipped <= 16 && !p.extra && !p.dropped);	// about one every 4.3 s

	// Jitter of up to 8 ms in when the interrupt is taken: the same total.
	p = AudioPace();
	unsigned most = 0;
	blocks = run(p, now, 60, TICK, 8000000, &most);
	assert(blocks >= want - 1 && blocks <= want + 1 && most <= 2);

	// Ticks merged behind masked interrupts (every second one handled,
	// as with a 20 ms sleep): no block is lost.
	p = AudioPace();
	blocks = run(p, now, 60, 2 * TICK, 0);
	assert(blocks >= want - 1 && blocks <= want + 1 && p.extra > 1700);

	// A 100 ms stall: three blocks at once, the rest of the debt forgiven.
	p = AudioPace();
	run(p, now, 1, TICK, 0);
	now += 100000000;
	unsigned n = p.step(now, RATE, FRAMES, MAX);
	assert(n == MAX && p.dropped >= 2 * FRAMES && p.dropped < 4 * FRAMES);	// ~6 owed
	assert(p.step(now + TICK, RATE, FRAMES, MAX) <= 1);

	// A clock that steps backwards owes nothing; a stop forgets the debt.
	unsigned before = p.dropped;
	assert(p.step(now - 1000000000u, RATE, FRAMES, MAX) == 0);
	p.stop();
	assert(p.step(now + 10 * 1000000000ull, RATE, FRAMES, MAX) == 1);	// a new stream
	assert(p.dropped == before);
	// An hour's pause without stop() cannot overflow: one capped step.
	assert(p.step(now + 3600 * 1000000000ull, RATE, FRAMES, MAX) == MAX);
	puts("PASS: audio pacing follows the sample clock, survives merged ticks and stalls");
	return 0;
}
