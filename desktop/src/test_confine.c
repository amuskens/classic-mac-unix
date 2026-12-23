/*
 * test_confine.c - the system-call filter of confine.c, run here by a
 * small interpreter in place of the kernel: every listed call must be let
 * through, every other refused, and the argument checks must look at the
 * right word whichever way round the kernel's data is.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <stdio.h>
#include <string.h>
#include "confine.h"

static int bad;

#define CHECK(what, ok) do { if (!(ok)) { printf("FAIL: %s (line %d)\n", what, __LINE__); bad++; } } while (0)

/* The kernel's seccomp_data for one call, in the byte order asked for. */
static void put32(uint8_t *p, uint32_t v, int big)
{
	for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (big ? 24 - 8 * i : 8 * i));
}

static uint32_t get32(const uint8_t *p, int big)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) v |= (uint32_t)p[i] << (big ? 24 - 8 * i : 8 * i);
	return v;
}

/* Classic BPF, the instructions confine_filter uses. ~0 for a program the
 * kernel would not have taken. */
static uint32_t run(const ConfineInsn *f, int len, const uint8_t data[64], int big)
{
	uint32_t a = 0;
	for (int pc = 0; pc < len; pc++) {
		const ConfineInsn *i = &f[pc];
		switch (i->code) {
		case 0x20:
			if (i->k > 60 || i->k % 4) return ~0u;
			a = get32(data + i->k, big);
			break;
		case 0x54: a &= i->k; break;
		case 0x15: pc += a == i->k ? i->jt : i->jf; break;
		case 0x06: return i->k;
		default: return ~0u;
		}
	}
	return ~0u;	/* ran off the end */
}

static const uint32_t families[] = { 2, 10 };
static const uint32_t none[] = { 0 };
static const ConfineCall calls[] = {
	{ 102, families, 2, 0, 0xffffffffu, 97 },	/* an argument, or errno 97 */
	{ 3 },
	{ 4 },
	{ 5, none, 1, 2, 07111, 0 },			/* some bits of an argument must be clear */
	{ 54, NULL, 0, 0, 0, 25 },			/* always errno 25 */
	{ 400, none, 1, 4, 0xffffffffu, 0 },		/* the last argument a filter can see when shifted */
	{ 3, NULL, 0, 0, 0, 1 },			/* a second entry for a number does not count */
};
enum { CALLS = sizeof calls / sizeof calls[0], ARCH = 4, REFUSE = CONFINE_RET_TRAP };

static uint32_t ask(const ConfineInsn *f, int len, int big, int shift, uint32_t arch, uint32_t nr, int arg, uint32_t value)
{
	uint8_t data[64];
	memset(data, 0, sizeof data);
	put32(data, nr, big);
	put32(data + 4, arch, big);
	/* as m68k's kernel does: the number where the first argument belongs */
	if (shift) put32(data + 16 + (big ? 4 : 0), nr, big);
	/* the high word is rubbish that must not be looked at */
	put32(data + 16 + 8 * (arg + shift) + (big ? 0 : 4), 0xdeadbeefu, big);
	put32(data + 16 + 8 * (arg + shift) + (big ? 4 : 0), value, big);
	return run(f, len, data, big);
}

int main(void)
{
	ConfineInsn f[256];
	for (int big = 0; big < 2; big++)
		for (int shift = 0; shift < 2; shift++) {
			int arg0 = 16 + 8 * shift + (big ? 4 : 0);
			int len = confine_filter(f, 256, calls, CALLS, ARCH, arg0, REFUSE);
			CHECK("the filter is made", len > 0);
			CHECK("another processor's calls end the process", ask(f, len, big, shift, 99, 3, 0, 0) == CONFINE_RET_KILL);
			CHECK("a listed call", ask(f, len, big, shift, ARCH, 3, 0, 0) == CONFINE_RET_ALLOW);
			CHECK("a listed call, whatever its arguments", ask(f, len, big, shift, ARCH, 4, 1, 77) == CONFINE_RET_ALLOW);
			CHECK("the first value", ask(f, len, big, shift, ARCH, 102, 0, 2) == CONFINE_RET_ALLOW);
			CHECK("the last value", ask(f, len, big, shift, ARCH, 102, 0, 10) == CONFINE_RET_ALLOW);
			CHECK("another value", ask(f, len, big, shift, ARCH, 102, 0, 1) == (CONFINE_RET_ERRNO | 97));
			/* shifted, args[0] holds the number 102: it must not be taken for the argument */
			CHECK("the number is not the argument", ask(f, len, big, shift, ARCH, 102, 0, 0) == (CONFINE_RET_ERRNO | 97));
			CHECK("masked bits clear", ask(f, len, big, shift, ARCH, 5, 2, 0644) == CONFINE_RET_ALLOW);
			CHECK("a masked bit set", ask(f, len, big, shift, ARCH, 5, 2, 0755) == REFUSE);
			CHECK("always an error", ask(f, len, big, shift, ARCH, 54, 0, 0) == (CONFINE_RET_ERRNO | 25));
			CHECK("the fifth argument", ask(f, len, big, shift, ARCH, 400, 4, 0) == CONFINE_RET_ALLOW);
			CHECK("the fifth argument, set", ask(f, len, big, shift, ARCH, 400, 4, 1) == REFUSE);
			for (uint32_t nr = 0; nr < 600; nr++) {
				int listed = 0;
				for (int i = 0; i < CALLS; i++) listed |= calls[i].nr == (int)nr;
				if (!listed) CHECK("a call that is not listed", ask(f, len, big, shift, ARCH, nr, 0, 0) == REFUSE);
			}
			CHECK("a filter that does not fit", confine_filter(f, len - 1, calls, CALLS, ARCH, arg0, REFUSE) < 0);
		}
	/* The sixth argument is past the kernel's data when the arguments are shifted. */
	static const ConfineCall sixth[] = { { 7, none, 1, 5, 0xffffffffu, 0 } };
	CHECK("the sixth argument, in place", confine_filter(f, 256, sixth, 1, ARCH, 16 + 4, REFUSE) > 0);
	CHECK("the sixth argument, shifted", confine_filter(f, 256, sixth, 1, ARCH, 16 + 8 + 4, REFUSE) < 0);
	static const ConfineCall empty[] = { { 7, none, 0, 0, 0xffffffffu, 0 } };
	CHECK("values without any", confine_filter(f, 256, empty, 1, ARCH, 16, REFUSE) < 0);
	printf("test_confine: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
