/*
 * Host test for PR_M68K_MACOS_VIRQ (patches/kernel/0150): the kernel's rule
 * must either leave a signal to macbox's handler, untouched, or end in
 * exactly the state the handler would have made.
 *
 * handler() follows sigirq_handler() and tick_signal_post() in
 * macbox/basilisk/main_macbox.cpp (tick_signal on, no pause: a pause holds
 * the signal inside a system call, which the kernel always leaves to the
 * handler). kernel() follows m68k_macos_virq() in arch/m68k/kernel/macos.c
 * as the patch adds it, over the same state. Every combination of the
 * inputs that matter is run through both.
 *
 * make -C tools/speed test
 */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define SR_S	0x2000
#define SR_T	0xc000
#define SR_IPL	0x0700
#define RAM	0x400000u		/* the Mac's RAMSize: A7 limit */
#define CAP	60

struct state {
	/* Mac thread */
	uint32_t a7, pc;
	uint16_t ccr;
	/* struct m68k_macos_vcpu */
	uint16_t vsr, pending;
	/* macbox globals */
	uint32_t intflags, wake;
	uint32_t periods, heartbeat, signals, overruns, dropped;
	/* the 8 bytes below A7 */
	uint16_t f_sr, f_fv;
	uint32_t f_pc;
	int frame;
};

struct sig {
	int timer, overrun;
	int syscall;		/* a system call is returning (orig_d0 >= 0) */
	int format;		/* kernel frame format */
	int traced;		/* real SR T bit */
	uint32_t vector;	/* vbr[$64 / 4] */
	uint32_t inhibit;
};

/* sigirq_handler + tick_signal_post */
static void handler(struct state *s, const struct sig *g)
{
	if (g->timer) {
		uint32_t n = 1 + (g->overrun > 0 ? (uint32_t)g->overrun : 0), d = 0;

		if (n > CAP) {
			d = n - CAP;
			n = CAP;
		}
		s->signals++;
		s->overruns += n - 1;
		s->dropped += d;
		s->heartbeat += n;
		s->periods += n;	/* tick_inhibit is never set at IPL 0 */
		s->intflags |= 1;
		s->pending = 1 << 1;
		if (s->wake)
			s->wake = 0;
	}
	if ((s->vsr & SR_IPL) || !s->intflags)
		return;
	if (s->a7 >= RAM)
		return;
	s->a7 -= 8;
	s->f_sr = s->ccr | s->vsr;
	s->f_pc = s->pc;
	s->f_fv = 0x64;
	s->frame = 1;
	s->vsr |= 0x2100;
	s->pc = g->vector;
}

/* m68k_macos_virq: 1 = taken, 0 = left to the handler (state unchanged) */
static int kernel(struct state *s, const struct sig *g)
{
	struct state t = *s;
	uint32_t flags, periods = 0, dropped = 0;

	if (g->syscall || g->format != 0 || g->traced)
		return 0;
	if (g->inhibit)
		return 0;
	if ((t.vsr & (SR_IPL | SR_T)) || !(t.vsr & SR_S))
		return 0;
	if (t.a7 < 8 || t.a7 >= RAM)
		return 0;
	flags = t.intflags;
	if (g->timer) {
		periods = 1 + (g->overrun > 0 ? (uint32_t)g->overrun : 0);
		if (periods > CAP) {
			dropped = periods - CAP;
			periods = CAP;
		}
		flags |= 1;
	}
	if (!flags)
		return 0;
	if (!g->vector || (g->vector & 1))
		return 0;
	t.a7 -= 8;
	t.f_sr = t.ccr | t.vsr;
	t.f_pc = t.pc;
	t.f_fv = 0x64;
	t.frame = 1;
	if (g->timer) {
		t.intflags |= 1;
		t.signals++;
		t.overruns += periods - 1;
		t.dropped += dropped;
		t.heartbeat += periods;
		t.periods += periods;
		t.pending = 1 << 1;
		if (t.wake)
			t.wake = 0;
	}
	t.vsr |= SR_S | 0x0100;
	t.pc = g->vector;
	*s = t;
	return 1;
}

int main(void)
{
	static const uint16_t vsrs[] = { 0x2000, 0x2100, 0x2700, 0x0000, 0xa000, 0x2300 };
	static const uint32_t a7s[] = { 0x1000, RAM - 2, RAM, RAM + 0x100, 0x80001000, 4 };
	static const uint32_t flagss[] = { 0, 1, 4, 5 };
	static const int overruns[] = { -1, 0, 3, 59, 60, 100000 };
	static const uint32_t vectors[] = { 0x00402000, 0, 0x00402001 };
	unsigned long cases = 0, taken = 0;

	for (unsigned v = 0; v < sizeof vsrs / sizeof *vsrs; v++)
	for (unsigned a = 0; a < sizeof a7s / sizeof *a7s; a++)
	for (unsigned f = 0; f < sizeof flagss / sizeof *flagss; f++)
	for (int timer = 0; timer < 2; timer++)
	for (unsigned o = 0; o < sizeof overruns / sizeof *overruns; o++)
	for (int sc = 0; sc < 2; sc++)
	for (int fmt = 0; fmt < 3; fmt += 2)
	for (int tr = 0; tr < 2; tr++)
	for (unsigned vc = 0; vc < sizeof vectors / sizeof *vectors; vc++)
	for (int inh = 0; inh < 2; inh++)
	for (int wake = 0; wake < 2; wake++) {
		struct state s0 = {
			.a7 = a7s[a], .pc = 0x00123456, .ccr = 0x15,
			.vsr = vsrs[v], .pending = 1 << 3, .intflags = flagss[f], .wake = wake,
			.periods = 7, .heartbeat = 1000, .signals = 900, .overruns = 90, .dropped = 3,
		};
		struct sig g = { timer, overruns[o], sc, fmt, tr, vectors[vc], inh };
		struct state k = s0, h = s0;

		cases++;
		if (!kernel(&k, &g)) {
			assert(!memcmp(&k, &s0, sizeof k));
			continue;
		}
		taken++;
		handler(&h, &g);
		/* taken only where the handler pushes a frame, and to the same state */
		assert(h.frame);
		assert(!memcmp(&k, &h, sizeof k));
		/* and never with the IPL raised or A7 off the Mac stack */
		assert(!(s0.vsr & SR_IPL) && s0.a7 < RAM);
		assert(k.vsr == (s0.vsr | 0x2100));
	}
	assert(taken > 0 && taken < cases);
	printf("virq-test: %lu cases, %lu taken by the kernel, all equal to the handler: ok\n",
	       cases, taken);
	return 0;
}
