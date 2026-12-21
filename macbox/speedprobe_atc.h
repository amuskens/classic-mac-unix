// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * speedprobe_atc.h - what a miss in the 68040's address translation
 * cache (ATC) costs a user program, and how much memory the ATC covers.
 *
 * The 68040 keeps 64 data and 64 instruction translations, each cache
 * four-way set associative (16 sets). With 4 KB pages 64 entries cover
 * 256 KB. A miss makes the MMU search the page tables in memory.
 *
 * Each test touches N places, one per `stride` bytes, again and again,
 * and is compared with a control that touches N places packed 16 bytes
 * apart in a few pages. Both use the same cache sets in the same order
 * (place i sits at line offset (i % 64) * 16 of its page, so up to 256
 * places stay in the 4 KB cache in both), so the difference is the cost
 * of the translations alone. Past 256 places both also miss in the cache.
 *
 * Place i of a test is at  base + (i / 64) * gstep + (i % 64) * step:
 *   spread:  step = stride + 16, gstep = 64 * stride
 *   dense:   step = 16,          gstep = 1024
 * N is a power of two, so N < 64 or N is a multiple of 64.
 *
 * Data side: one load (addl) or one store (movel) per place. Instruction
 * side: a ring of N 12-byte code stubs at the same places; each counts
 * down and jumps to the next. The stubs are 68k machine code and exist
 * only in an m68k build.
 *
 * C reference: atc_data_c(). The m68k loops replace it unless
 * SPEEDPROBE_FORCE_C is defined (speedprobe -C picks it at run time).
 * Both touch the same addresses in the same order and return the same
 * sum; tools/speed/atc-walk-test.c checks that.
 */
#ifndef SPEEDPROBE_ATC_H
#define SPEEDPROBE_ATC_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

struct atc_layout {
	unsigned long groups, inner;	/* groups * inner = places */
	unsigned long step, gstep;	/* bytes, see above */
};

/* Layout of n places (a power of two) for the spread test, or the
 * dense control when stride is 0. */
static inline void atc_layout(struct atc_layout *l, unsigned long n, unsigned long stride)
{
	l->inner = n < 64 ? n : 64;
	l->groups = n / l->inner;
	l->step = stride ? stride + 16 : 16;
	l->gstep = stride ? 64 * stride : 1024;
}

static inline unsigned long atc_place(const struct atc_layout *l, unsigned long i)
{
	return (i / l->inner) * l->gstep + (i % l->inner) * l->step;
}

/* Bytes from base that the layout reaches, including a 16-byte stub. */
static inline unsigned long atc_span(const struct atc_layout *l)
{
	return atc_place(l, l->groups * l->inner - 1) + 16;
}

/* The C reference: rounds passes over the places, loads summed as
 * 32-bit words, or a store of the round count to each. Returns the sum
 * (0 for stores). */
static unsigned long atc_data_c(unsigned long rounds, char *base, const struct atc_layout *l,
				int store)
{
	unsigned long r, g, j, sum = 0;

	for (r = rounds; r; r--) {
		char *gp = base;

		for (g = l->groups; g; g--, gp += l->gstep) {
			char *p = gp;

			if (store)
				for (j = l->inner; j; j--, p += l->step)
					*(volatile uint32_t *)p = (uint32_t)r;
			else
				for (j = l->inner; j; j--, p += l->step)
					sum += *(volatile uint32_t *)p;
		}
	}
	return store ? 0 : (uint32_t)sum;
}

#if defined(__mc68000__) && !defined(SPEEDPROBE_FORCE_C)
#define ATC_HAVE_ASM 1
/*
 * unsigned long k_atc_load(rounds, base, groups, inner, step, gstep)
 * unsigned long k_atc_store(...)            the same, storing; returns 0
 * Inner loop: addl (a0),d1 / movel d3,(a0); addal d2,a0; subql; bnes:
 * about 5 cycles a place when the line and the translation are cached.
 */
asm(
"	.text\n"
"	.balign 4\n"
"	.globl k_atc_load, k_atc_store, k_atc_ifetch\n"
"k_atc_load:\n"
"	moveml	%d2-%d7/%a2,%sp@-\n"
"	movel	%sp@(32),%d3\n"
"	movel	%sp@(36),%a2\n"
"	movel	%sp@(40),%d4\n"
"	movel	%sp@(44),%d5\n"
"	movel	%sp@(48),%d2\n"
"	movel	%sp@(52),%d6\n"
"	moveq	#0,%d1\n"
"3:	movel	%a2,%a1\n"
"	movel	%d4,%d7\n"
"2:	movel	%a1,%a0\n"
"	movel	%d5,%d0\n"
"1:	addl	%a0@,%d1\n"
"	addal	%d2,%a0\n"
"	subql	#1,%d0\n"
"	bnes	1b\n"
"	addal	%d6,%a1\n"
"	subql	#1,%d7\n"
"	bnes	2b\n"
"	subql	#1,%d3\n"
"	bnes	3b\n"
"	movel	%d1,%d0\n"
"	moveml	%sp@+,%d2-%d7/%a2\n"
"	rts\n"
"	.balign 4\n"
"k_atc_store:\n"
"	moveml	%d2-%d7/%a2,%sp@-\n"
"	movel	%sp@(32),%d3\n"
"	movel	%sp@(36),%a2\n"
"	movel	%sp@(40),%d4\n"
"	movel	%sp@(44),%d5\n"
"	movel	%sp@(48),%d2\n"
"	movel	%sp@(52),%d6\n"
"3:	movel	%a2,%a1\n"
"	movel	%d4,%d7\n"
"2:	movel	%a1,%a0\n"
"	movel	%d5,%d0\n"
"1:	movel	%d3,%a0@\n"
"	addal	%d2,%a0\n"
"	subql	#1,%d0\n"
"	bnes	1b\n"
"	addal	%d6,%a1\n"
"	subql	#1,%d7\n"
"	bnes	2b\n"
"	subql	#1,%d3\n"
"	bnes	3b\n"
"	moveq	#0,%d0\n"
"	moveml	%sp@+,%d2-%d7/%a2\n"
"	rts\n"
"	.balign 4\n"
/* k_atc_ifetch(jumps, first stub): the stubs rts to our caller. */
"k_atc_ifetch:\n"
"	movel	%sp@(4),%d0\n"
"	movel	%sp@(8),%a0\n"
"	jmp	%a0@\n"
);
extern unsigned long k_atc_load(unsigned long, char *, unsigned long, unsigned long,
				unsigned long, unsigned long);
extern unsigned long k_atc_store(unsigned long, char *, unsigned long, unsigned long,
				 unsigned long, unsigned long);
extern void k_atc_ifetch(unsigned long jumps, char *first);

/*
 * One stub, 12 bytes on a 16-byte line:
 *   subql #1,d0        5380
 *   beqs  +6           6706        (to the rts)
 *   jmp   next.l       4ef9 xxxx xxxx
 *   rts                4e75
 * Writes the ring of stubs; the caller flushes the caches over the span.
 */
static void atc_write_stubs(char *base, const struct atc_layout *l)
{
	unsigned long n = l->groups * l->inner, i;

	for (i = 0; i < n; i++) {
		unsigned char *s = (unsigned char *)base + atc_place(l, i);
		uint32_t next = (uint32_t)(uintptr_t)(base + atc_place(l, (i + 1) % n));
		static const unsigned char head[6] = { 0x53, 0x80, 0x67, 0x06, 0x4e, 0xf9 };

		memcpy(s, head, 6);
		s[6] = next >> 24; s[7] = next >> 16; s[8] = next >> 8; s[9] = next;
		s[10] = 0x4e; s[11] = 0x75;
	}
}
#else
#define ATC_HAVE_ASM 0
#endif

/* Run the data test: the m68k loop when there is one and use_c is 0. */
static inline unsigned long atc_data(unsigned long rounds, char *base, const struct atc_layout *l,
				     int store, int use_c)
{
#if ATC_HAVE_ASM
	if (!use_c)
		return store ? k_atc_store(rounds, base, l->groups, l->inner, l->step, l->gstep)
			     : k_atc_load(rounds, base, l->groups, l->inner, l->step, l->gstep);
#endif
	(void)use_c;
	return atc_data_c(rounds, base, l, store);
}

#endif
