// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * front.h - when Linux Toolbox (tools/toolbox/main.c) takes the front for
 * a request and when it gives it back. Plain C without Toolbox calls, so
 * that tools/toolbox/test_front.c can run it on the host against a model
 * of the Process Manager.
 *
 * The agent asks for the front with SetFrontProcess and waits for its
 * resume event. The Process Manager makes the switch only when the front
 * application next asks for an event, so a busy application can hold it
 * off for many seconds: Speedometer's CPU test does not yield for 15 s.
 * ComeForward stops waiting after 3 s of Ticks, serves the request and
 * GoBack asks for the old application again. That application is still in
 * front, so that call changes nothing, and the agent's own switch stays
 * pending: it comes through at the application's next event call and
 * leaves the agent in front, with nothing left to give the front back.
 * Cmd-R then reached the agent instead of Speedometer.
 *
 * So GoBack keeps the old application when the switch has not come
 * through, and the agent gives it the front as soon as its late resume
 * event arrives.
 */
#ifndef TOOLBOX_FRONT_H
#define TOOLBOX_FRONT_H

typedef struct {
	unsigned long prev_hi, prev_lo;	/* the application to give the front back to */
	unsigned char have_prev;	/* prev_hi/prev_lo are set */
	unsigned char in_front;		/* resumed, or assumed in front after the wait */
	unsigned char resumed;		/* a resume event since we last asked for the front */
	unsigned char back_on_resume;	/* GoBack ran before our switch came through */
} FrontState;

/* A request needs the front. FRONT_IS_ME: GetFrontProcess names the agent
   (it does as soon as the agent has asked, before the switch); FRONT_HI/LO:
   the process it names (0, 0: GetFrontProcess failed). Returns 1 when the
   agent must call SetFrontProcess for itself and wait for its resume
   event, 0 when it is in front already. */
static int front_come(FrontState *s, int front_is_me, unsigned long front_hi, unsigned long front_lo)
{
	if (!s->have_prev && !front_is_me && (front_hi || front_lo)) {
		s->prev_hi = front_hi;
		s->prev_lo = front_lo;
		s->have_prev = 1;
	}
	/* a GoBack still waiting for our switch: this request's GoBack takes over */
	s->back_on_resume = 0;
	if (s->in_front && front_is_me)
		return 0;
	s->resumed = 0;
	return 1;
}

/* The wait for the switch is over (resumed, or out of time): serve the
   request as if in front, as before. */
static void front_come_done(FrontState *s)
{
	s->in_front = 1;
}

/* A suspend (RESUME 0) or resume (RESUME 1) event. Returns 1 when the agent
   must now call SetFrontProcess for prev: its switch came through after
   GoBack had already given up on it. */
static int front_event(FrontState *s, int resume)
{
	s->in_front = resume != 0;
	if (!resume) {
		/* we were in front after all: the GoBack call has done its work */
		if (s->back_on_resume) {
			s->back_on_resume = 0;
			s->have_prev = 0;
		}
		s->resumed = 0;
		return 0;
	}
	s->resumed = 1;
	if (s->back_on_resume && s->have_prev) {
		s->back_on_resume = 0;
		s->have_prev = 0;
		s->in_front = 0;
		return 1;
	}
	return 0;
}

/* The requests are served. Returns 1 when the agent must call
   SetFrontProcess for prev now. When our own switch has not come through,
   prev is kept for front_event. */
static int front_go_back(FrontState *s)
{
	if (!s->have_prev)
		return 0;
	s->in_front = 0;
	if (s->resumed)
		s->have_prev = 0;
	else
		s->back_on_resume = 1;
	return 1;
}

#endif
