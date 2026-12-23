#ifndef DESK_MAC_PRIORITY_H
#define DESK_MAC_PRIORITY_H
/* The priority ladder for MacBoxes (docs/control-panels.md "Sound
 * priority"). desk sets each Mac's nice from where its window is: a Mac
 * full-screen in its own Space ranks above a Mac in front, which ranks far
 * above Macs behind. While a Mac plays sound, two things change:
 *
 * - The Mac's tick thread (macbox-tick), which times the 60 Hz interrupt
 *   in which the guest Sound Manager mixes, goes one step above the Mac's
 *   main thread, but only for the active Mac. It gets a 0.3 ms
 *   fair-scheduler slice, shorter than the kernel's 0.7 ms default and
 *   longer than desk's 0.2 ms. Under EEVDF with PREEMPT_SHORT, a waking
 *   thread with a shorter slice than the running one preempts it at once
 *   rather than waiting out the running thread's protected slice (up to a
 *   jiffy: 10 ms at HZ=100, 16.7 ms at 60). The tick thread needs very
 *   little CPU, so this changes how fast it wakes, not its share. Behind, the tick thread stays
 *   at its launch nice (0 or +5), where the Mac's
 *   other helper threads run. desk never lowers it.
 *   With macbox's tick signal (on unless /etc/macbox/no-tick-signal),
 *   a POSIX timer interrupts the main thread itself and macbox-tick
 *   wakes once a second, so raising it changes nothing: the main
 *   thread's rung below decides how soon a tick is taken. It is still
 *   raised, for a macbox with the switch set.
 * - The main thread, where the mixer runs, goes one step up, except for
 *   the active Mac on the Foreground and full-screen rungs: it is already
 *   high there and stays put, so the rungs stay in order and desk stays on
 *   top. The main thread keeps the default slice: it is CPU-bound and
 *   must not gain a preemption edge over desk's helpers or its own Mac's
 *   input thread.
 *
 *   state                                  silent   playing
 *                                           main     main   tick
 *   desk itself                              -5     (pointer burst -8)
 *   active, full-screen in its own Space     -3      -3      -4
 *   active, Foreground setting or Space      -2      -2      -3
 *   active, Auto                             +2      +1      -1
 *   sshd, Wi-Fi, the Macs' other threads      0
 *   behind, Auto                            +10      +9    (0, untouched)
 *   behind, Foreground setting or Space     +15     +14    (0, untouched)
 *
 * Only one Mac is active at a time, so the full-screen and front rungs
 * never compete, and a Mac behind, even playing (+9), stays seven nice
 * values below the active Mac (+2 at worst). The tick thread of a Mac
 * behind stays at its launch nice, where it always ran: like that Mac's input thread, it
 * wakes ahead of the active Auto Mac's CPU-bound main thread for the few
 * microseconds it runs, but it is always below the active Mac's own tick
 * thread. desk (-5) stays above every rung. Nothing here is real-time:
 * under EEVDF nice is a share, so sshd at 0 keeps roughly a third of the
 * CPU against a CPU-bound full-screen Mac.
 *
 * The ladder (sound rungs, tick slice and full-screen rung) runs only
 * while desk itself holds DESK_NICE. /etc/desk/no-sound-priority or
 * DESK_NO_SOUND_PRIORITY turns it off (looked at once a second); desk's
 * own nice is then -3 from desk's next start, as before. Pure functions,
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
	MAC_FULLSCREEN_TICK_NICE = -4,	/* one step below desk */
	MAC_FRONT_FAVORED_TICK_NICE = -3,
	MAC_FRONT_TICK_NICE = -1,	/* the active Auto Mac's tick, above 0 */
	MAC_SOUND_STEP = 1,
	MAC_SOUND_HOLD_MS = 1000,
	MAC_TICK_SLICE_NS = 300000	/* below the 0.7 ms default, above desk's 0.2 */
};

typedef struct {
	int active;	/* wm_active_mac(): the one Mac with focus */
	int exclusive;	/* in its own Space */
	int fullscreen;	/* that Space is the one shown (wm_fullscreen) */
	int favor;	/* exclusive, or the Foreground setting */
	int playing;	/* desk played its sound in the last MAC_SOUND_HOLD_MS */
	int ladder;	/* the ladder is on: switch on and desk at DESK_NICE */
} MacState;

typedef struct {
	int main_nice;	/* the Mac's main (emulation) thread */
	int sound;	/* on a sound rung (the Mac is playing) */
	int tick;	/* the tick thread is raised, with the short slice */
	int tick_nice;	/* when tick: the tick thread's nice */
} MacRung;

static inline int desk_nice(int ladder)
{
	return ladder ? DESK_NICE : DESK_NICE_PLAIN;
}

static inline MacRung mac_rung(const MacState *s)
{
	MacRung r = {0, 0, 0, 0};
	int full = s->ladder && s->active && s->exclusive && s->fullscreen;
	if (s->favor)
		r.main_nice = !s->active ? MAC_BACK_FAVORED_NICE :
			full ? MAC_FULLSCREEN_NICE : MAC_FRONT_FAVORED_NICE;
	else
		r.main_nice = s->active ? MAC_FRONT_NICE : MAC_BACK_NICE;
	if (s->ladder && s->playing) {
		r.sound = 1;
		/* The active favoured rungs are already high and stay put. */
		if (!(s->favor && s->active)) r.main_nice -= MAC_SOUND_STEP;
		if (s->active) {
			r.tick = 1;
			r.tick_nice = full ? MAC_FULLSCREEN_TICK_NICE :
				s->favor ? MAC_FRONT_FAVORED_TICK_NICE : MAC_FRONT_TICK_NICE;
		}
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
