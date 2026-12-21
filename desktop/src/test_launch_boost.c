/* Host test of the launch boost rules (launch_boost.h). */
#include "launch_boost.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
	int ev;
	/* Boosted from the first look until the window is shown. */
	LaunchBoost b = {0};
	assert(launch_boost_step(&b, 1, 1, 1000, &ev) && ev == BOOST_EV_START && b.since == 1000);
	assert(launch_boost_step(&b, 1, 1, 30000, &ev) && ev == BOOST_EV_NONE);
	assert(launch_boost_wait(&b, 30000) == LAUNCH_BOOST_MS - 29000);
	assert(!launch_boost_step(&b, 1, 0, 34800, &ev) && ev == BOOST_EV_SHOWN && b.state == BOOST_DONE);
	assert(launch_boost_wait(&b, 34800) == -1);
	/* Never again for the same window, even if it were starting again. */
	assert(!launch_boost_step(&b, 1, 1, 40000, &ev) && ev == BOOST_EV_NONE);

	/* A Mac that never shows a window: the time limit ends it. */
	LaunchBoost t = {0};
	assert(launch_boost_step(&t, 1, 1, 0xfffff000u, &ev) && ev == BOOST_EV_START);	/* clock wraps */
	assert(launch_boost_step(&t, 1, 1, 0xfffff000u + LAUNCH_BOOST_MS - 1, &ev) && ev == BOOST_EV_NONE);
	assert(launch_boost_wait(&t, 0xfffff000u + LAUNCH_BOOST_MS - 1) == 1);
	assert(launch_boost_wait(&t, 0xfffff000u + LAUNCH_BOOST_MS + 5) == 0);
	assert(!launch_boost_step(&t, 1, 1, 0xfffff000u + LAUNCH_BOOST_MS, &ev) && ev == BOOST_EV_TIMEOUT);
	assert(t.state == BOOST_DONE);

	/* Off switch: no boost starts; turned off while running, it ends. */
	LaunchBoost off = {0};
	assert(!launch_boost_step(&off, 0, 1, 5, &ev) && ev == BOOST_EV_NONE && off.state == BOOST_IDLE);
	assert(!launch_boost_step(&off, 0, 1, 6, &ev) && ev == BOOST_EV_NONE);
	assert(launch_boost_step(&off, 1, 1, 7, &ev) && ev == BOOST_EV_START);
	assert(!launch_boost_step(&off, 0, 1, 8, &ev) && ev == BOOST_EV_OFF && off.state == BOOST_DONE);

	/* A window that is already shown when first seen (a document sent to
	 * a running Mac, a restored Mac) is never boosted. */
	LaunchBoost shown = {0};
	assert(!launch_boost_step(&shown, 1, 0, 1, &ev) && ev == BOOST_EV_NONE && shown.state == BOOST_DONE);
	assert(!launch_boost_step(&shown, 1, 1, 2, &ev));

	/* Helper threads created during a boost inherit its nice; at the end
	 * they go back to the launch nice. Others keep theirs. */
	assert(launch_boost_thread_nice(LAUNCH_BOOST_NICE, 0) == 0);
	assert(launch_boost_thread_nice(LAUNCH_BOOST_NICE, 5) == 5);
	assert(launch_boost_thread_nice(0, 5) == 0);
	assert(launch_boost_thread_nice(5, 0) == 5);
	assert(launch_boost_thread_nice(-2, 0) == -2);

	/* Boosted further than a Mac in front (-2), but never above desk
	 * itself (-5, or -3 with the sound ladder off: mac_priority.h). */
	assert(LAUNCH_BOOST_NICE < -2);
	assert(LAUNCH_BOOST_NICE >= -3);
	puts("launch boost: ok");
	return 0;
}
