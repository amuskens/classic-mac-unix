#ifndef DESK_LAUNCH_BOOST_H
#define DESK_LAUNCH_BOOST_H
/* Launch boost (docs/app-macs.md, docs/quadra-speed.md): from the moment
 * an app Mac's window is created until the desktop shows it, the Mac's
 * emulation thread runs at LAUNCH_BOOST_NICE wherever the window is in
 * the order, so a launch is not held back by the front Mac or by being
 * behind other windows. Once the window is shown, or LAUNCH_BOOST_MS
 * have passed for a Mac that never shows one, the normal foreground and
 * background rules apply again. /etc/desk/no-launch-boost or
 * DESK_NO_LAUNCH_BOOST turns it off (looked at about once a second, so
 * it also ends a running boost). Pure state, tested on the host
 * (test_launch_boost.c). */
#include <stdint.h>

/* -3 favours a launching Mac over a Mac in front (-2) and never ranks
 * above the desktop server that must handle its window and the cursor
 * (desk runs at -5, or -3 with the sound ladder switched off; see
 * mac_priority.h). A full-screen Mac (-3) and a Mac's sound (-4 at the
 * top) can rank level with it or above it: the user is looking at them. */
enum { LAUNCH_BOOST_NICE = -3, LAUNCH_BOOST_MS = 180000 };
enum { BOOST_IDLE, BOOST_ON, BOOST_DONE };
enum { BOOST_EV_NONE, BOOST_EV_START, BOOST_EV_SHOWN, BOOST_EV_TIMEOUT, BOOST_EV_OFF };

typedef struct {
	int state;
	uint32_t since;		/* ms, when the boost started */
} LaunchBoost;

/* One look per main-loop pass. `starting` is true while the window is
 * still WM_STARTING; `enabled` is the off switch. Returns whether the Mac
 * should be boosted now; *event says what changed on this pass. A boost
 * never starts twice for the same window. */
static inline int launch_boost_step(LaunchBoost *b, int enabled, int starting, uint32_t now, int *event)
{
	*event = BOOST_EV_NONE;
	switch (b->state) {
	case BOOST_IDLE:
		if (!starting) {
			b->state = BOOST_DONE;
			return 0;
		}
		if (!enabled) return 0;
		b->state = BOOST_ON;
		b->since = now;
		*event = BOOST_EV_START;
		return 1;
	case BOOST_ON:
		if (!starting) *event = BOOST_EV_SHOWN;
		else if (now - b->since >= LAUNCH_BOOST_MS) *event = BOOST_EV_TIMEOUT;
		else if (!enabled) *event = BOOST_EV_OFF;
		else return 1;
		b->state = BOOST_DONE;
		return 0;
	default:
		return 0;
	}
}

/* Milliseconds until a running boost times out, for the poll timeout;
 * -1 when none is running. */
static inline int launch_boost_wait(const LaunchBoost *b, uint32_t now)
{
	if (b->state != BOOST_ON) return -1;
	uint32_t used = now - b->since;
	return used >= LAUNCH_BOOST_MS ? 0 : (int)(LAUNCH_BOOST_MS - used);
}

/* When a boost ends: the nice a helper thread of the Mac should get. A
 * thread the Mac creates while its main thread is boosted inherits the
 * boost nice, and desk renices only the main thread, so without this the
 * helper kept nice LAUNCH_BOOST_NICE for the life of the Mac (measured on
 * the Quadra with the boost then at -6: an idle front Mac's 25-a-second
 * helper stayed at -6). MacBox
 * never sets a thread's nice itself, so a helper at exactly the boost
 * value inherited it and goes back to the launch nice; a helper at any
 * other value is left alone. */
static inline int launch_boost_thread_nice(int current, int launch_nice)
{
	return current == LAUNCH_BOOST_NICE ? launch_nice : current;
}
#endif
