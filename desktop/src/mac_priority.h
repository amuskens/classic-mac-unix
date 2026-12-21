#ifndef DESK_MAC_PRIORITY_H
#define DESK_MAC_PRIORITY_H
/* The priority ladder for MacBoxes (docs/quadra-speed.md "Sound priority").
 * desk sets each Mac's nice from where its window is: a Mac full-screen in
 * its own Space ranks above a Mac in front, which ranks far above Macs
 * behind. While a Mac plays sound, its sound-carrying threads go one step
 * (one nice value) above its own rung: the main thread, where the guest
 * Sound Manager mixes inside the 60 Hz interrupt, and the tick thread
 * (macbox-tick) that times that interrupt. They also get a 1 ms
 * fair-scheduler slice, so they preempt on waking without taking a larger
 * share. One second after the last block they drop back.
 *
 *   state (main thread)                   silent   playing (main and tick)
 *   desk itself                             -5      (pointer burst -8)
 *   active, full-screen in its own Space    -3      -4
 *   active, Foreground setting              -2      -3
 *   active, Auto                            +2      +1
 *   behind, Auto                           +10      +9
 *   behind, Foreground setting or Space    +15     +14
 *   sshd, Wi-Fi, other helpers               0
 *
 * Only one Mac is active at a time, so the full-screen and front rungs
 * never compete, and a Mac behind, even playing (+9), stays seven nice
 * values below the active Mac (+2 at worst). desk stays above the top
 * rung so input and compositing keep up. Nothing here is real-time:
 * under EEVDF nice is a share, so sshd at 0 keeps roughly a third of the
 * CPU against a CPU-bound full-screen Mac.
 *
 * /etc/desk/no-sound-priority or DESK_NO_SOUND_PRIORITY turns the sound
 * rungs, the slice and the full-screen rung off (looked at once a second);
 * desk's own -5 then reverts to -3 at desk's next start. Pure functions,
 * tested on the host (test_mac_priority.c). */
#include <stdint.h>

enum {
	DESK_NICE = -5,			/* desk with the ladder */
	DESK_NICE_PLAIN = -3,		/* desk with the ladder switched off */
	MAC_FULLSCREEN_NICE = -3,
	MAC_FRONT_FAVORED_NICE = -2,	/* Foreground setting, or a Space */
	MAC_FRONT_NICE = 2,
	MAC_BACK_NICE = 10,
	MAC_BACK_FAVORED_NICE = 15,
	MAC_SOUND_STEP = 1,
	MAC_SOUND_HOLD_MS = 1000,
	MAC_SOUND_SLICE_NS = 1000000
};

typedef struct {
	int active;	/* wm_active_mac(): the one Mac with focus */
	int exclusive;	/* in its own Space */
	int fullscreen;	/* that Space is the one shown (wm_fullscreen) */
	int favor;	/* exclusive, or the Foreground setting */
	int playing;	/* desk played its sound in the last MAC_SOUND_HOLD_MS */
	int ladder;	/* the ladder is on (no /etc/desk/no-sound-priority) */
} MacState;

typedef struct {
	int main_nice;	/* the Mac's main (emulation) thread */
	int sound;	/* raised for sound: tick thread too, 1 ms slice */
	int tick_nice;	/* when sound: the tick thread's nice */
} MacRung;

static inline int desk_nice(int ladder)
{
	return ladder ? DESK_NICE : DESK_NICE_PLAIN;
}

static inline MacRung mac_rung(const MacState *s)
{
	MacRung r = {0, 0, 0};
	if (s->favor)
		r.main_nice = !s->active ? MAC_BACK_FAVORED_NICE :
			s->ladder && s->exclusive && s->fullscreen ? MAC_FULLSCREEN_NICE :
			MAC_FRONT_FAVORED_NICE;
	else
		r.main_nice = s->active ? MAC_FRONT_NICE : MAC_BACK_NICE;
	if (s->ladder && s->playing) {
		r.main_nice -= MAC_SOUND_STEP;
		r.tick_nice = r.main_nice;
		r.sound = 1;
	}
	return r;
}

/* until: when the sound rung lapses (ms, 0 = never set). */
static inline int mac_sound_playing(uint32_t until, uint32_t now)
{
	return until && (int32_t)(until - now) > 0;
}

static inline uint32_t mac_sound_until(uint32_t now)
{
	uint32_t until = now + MAC_SOUND_HOLD_MS;
	return until ? until : 1;
}
#endif
