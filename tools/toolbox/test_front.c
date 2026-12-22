// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * test_front.c - host unit test for tools/toolbox/front.h: when Linux
 * Toolbox takes the front and gives it back, against a small model of the
 * System 7 Process Manager. Run by tools/toolbox/build.sh.
 *
 * The model: SetFrontProcess only records a pending switch, which happens
 * when the front application next asks for an event (yield); asking for
 * the application that is in front already changes nothing and leaves a
 * pending switch in place; GetFrontProcess names the pending process.
 * That is what Snow's SE/30 showed with System 7.5.3
 * (docs/remote-toolbox.md, Clipboard, "Taking the front").
 */
#include <stdio.h>
#include "front.h"

enum { NONE, APP, AGENT, FINDER };
static const char *name[] = { "none", "app", "agent", "finder" };

static int fails;
static int front, pending;	/* the Process Manager */
static FrontState st;		/* the agent */
static int old_logic;		/* the agent before front.h, for the reference case */
static int old_in_front, old_have_prev, old_prev;

static void set_front(int p)
{
	if (p != front)
		pending = p;
}

static int get_front(void)
{
	return pending ? pending : front;
}

static void agent_event(int resume);

/* The front application asks for an event: a pending switch happens */
static void yield(void)
{
	int was = front;
	if (!pending)
		return;
	front = pending;
	pending = NONE;
	if (was == AGENT)
		agent_event(0);
	if (front == AGENT)
		agent_event(1);
}

static void agent_event(int resume)
{
	if (old_logic) {
		old_in_front = resume;
		return;
	}
	if (front_event(&st, resume))
		set_front(st.prev_lo);
}

/* One request: ComeForward, serve, GoBack. APP_YIELDS: the front
   application asks for an event while the agent waits (else the wait ends
   at its 3 s limit without the switch). */
static void request(int app_yields)
{
	int f = get_front();
	if (old_logic) {
		if (!old_have_prev && f != AGENT) {
			old_prev = f;
			old_have_prev = 1;
		}
		if (!(old_in_front && f == AGENT)) {
			set_front(AGENT);
			if (app_yields)
				yield();
		}
		old_in_front = 1;
		/* serve; GoBack */
		if (old_have_prev) {
			set_front(old_prev);
			old_in_front = 0;
		}
		old_have_prev = 0;
		return;
	}
	if (front_come(&st, f == AGENT, 0, f == AGENT ? 0 : (unsigned long)f)) {
		set_front(AGENT);
		if (app_yields)
			yield();
	}
	front_come_done(&st);
	if (front_go_back(&st))
		set_front(st.prev_lo);
}

static void reset(int old)
{
	front = APP;
	pending = NONE;
	old_logic = old;
	old_in_front = old_have_prev = old_prev = 0;
	st = (FrontState){ 0 };
}

static void expect(const char *what, int want)
{
	/* let every pending switch through, as the next event calls would */
	int i;
	for (i = 0; i < 4 && pending; i++)
		yield();
	if (front != want) {
		printf("FAIL %s: %s in front, want %s\n", what, name[front], name[want]);
		fails++;
	}
}

int main(void)
{
	/* the race seen in Snow, with the agent as it was: the busy
	   application never yields during the wait, GoBack asks for it while
	   it is still in front, and the agent's own switch comes later */
	reset(1);
	request(0);
	if (pending != AGENT)
		printf("FAIL model: no pending switch after the old GoBack\n"), fails++;
	yield();
	if (front != AGENT)
		printf("FAIL model: the old agent was expected to end in front\n"), fails++;

	reset(0);
	request(1);
	expect("application yields during the wait", APP);
	if (st.have_prev || st.back_on_resume || st.in_front)
		printf("FAIL state after an ordinary request\n"), fails++;

	reset(0);
	request(0);
	expect("busy application: the late switch is given back", APP);
	if (st.have_prev || st.back_on_resume)
		printf("FAIL state after the late switch\n"), fails++;

	reset(0);
	request(0);
	request(0);	/* a second request before the first switch came */
	expect("two requests while the application is busy", APP);

	reset(0);
	request(0);
	yield();	/* the late switch: the agent gives the front back */
	request(1);	/* and serves the next request as usual */
	expect("a request after the late switch", APP);

	/* the user brings the agent to the front with nothing pending: it stays */
	reset(0);
	request(1);
	expect("ordinary request", APP);
	set_front(AGENT);
	yield();
	if (front != AGENT || !st.in_front)
		printf("FAIL the agent should stay in front when the user picks it\n"), fails++;

	/* the agent was in front already without a resume event (launched in
	   front): its GoBack works at once, the suspend clears the pending state */
	reset(0);
	front = AGENT;
	st.in_front = 0;
	st.have_prev = 1;
	st.prev_lo = FINDER;
	request(0);
	expect("agent in front without a resume event", FINDER);
	if (st.have_prev || st.back_on_resume)
		printf("FAIL state after giving the front to the Finder\n"), fails++;

	if (fails)
		printf("%d failure(s)\n", fails);
	else
		printf("front: all tests passed\n");
	return fails != 0;
}
