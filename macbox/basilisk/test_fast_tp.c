/* Host test of fast_tp_lookup(), the C reference for fast_tp_asm.S. */
#include <assert.h>
#include <stdio.h>
#include <string.h>

/* Every single store of fast_tp_slot_open/close is a state that a
 * reader on another thread can see (fast_tp_asm.S reads lo and hi of a
 * slot at once). After each one, check that no foreign stack pointer
 * matches the slot being changed. */
struct macbox_fast_tp_slot;
static void check_state(void);
#define FAST_TP_STORE(p, v) (*(p) = (v), check_state())
#include "fast_tp.h"

static struct macbox_fast_tp_slot seq[FAST_TP_SLOTS];
static const uint32_t foreign[] = { 0x00000010u, 0x00fffffcu, 0x80000000u, 0xbfff0000u,
                                    0xc0100010u, 0xc01ffff0u, 0xd0000010u, 0xefff0000u };
static uint32_t owner_lo = 1, owner_hi = 0;	/* the range that may match now */
static unsigned states;

/* The last three states: a reader that loads lo and hi with two
 * instructions can pair lo of one with hi of a later one. */
#define HISTORY 3
static struct macbox_fast_tp_slot hist[HISTORY][FAST_TP_SLOTS];

static void check_state(void)
{
	states++;
	memmove(hist[1], hist[0], sizeof hist[0] * (HISTORY - 1));
	memcpy(hist[0], seq, sizeof hist[0]);
	for (unsigned i = 0; i < sizeof foreign / sizeof foreign[0]; i++) {
		uint32_t sp = foreign[i];
		if (sp >= owner_lo && sp < owner_hi)
			continue;		/* inside the owner's own stack */
		/* fast_tp_asm.S reads lo and hi of a slot at once */
		assert(fast_tp_lookup(seq, FAST_TP_SLOTS, sp) == 0);
		/* and even a split read across one open or one close is safe */
		for (int k = 1; k < HISTORY; k++) {
			struct macbox_fast_tp_slot torn[FAST_TP_SLOTS];
			memcpy(torn, seq, sizeof torn);
			for (int j = 0; j < FAST_TP_SLOTS; j++)
				torn[j].lo = hist[k][j].lo;
			assert(fast_tp_lookup(torn, FAST_TP_SLOTS, sp) == 0);
		}
	}
}

static void sequences(void)
{
	for (int i = 0; i < FAST_TP_SLOTS; i++)
		fast_tp_slot_close(&seq[i]);
	/* a thread with the stack [c0100000, c0200000) opens slot 3, closes
	 * it, and a thread on [d0000000, d0010000) reuses it; then Mac RAM
	 * from 0 opens slot 0 */
	owner_lo = 0xc0100000u, owner_hi = 0xc0200000u;
	fast_tp_slot_open(&seq[3], owner_lo, owner_hi, 0x80001000u);
	assert(fast_tp_lookup(seq, FAST_TP_SLOTS, 0xc0100010u) == 0x80001000u);
	fast_tp_slot_close(&seq[3]);
	owner_lo = 0xd0000000u, owner_hi = 0xd0010000u;
	fast_tp_slot_open(&seq[3], owner_lo, owner_hi, 0x80002000u);
	assert(fast_tp_lookup(seq, FAST_TP_SLOTS, 0xd0000010u) == 0x80002000u);
	assert(fast_tp_lookup(seq, FAST_TP_SLOTS, 0xc0100010u) == 0);
	fast_tp_slot_close(&seq[3]);
	owner_lo = 0, owner_hi = 0x01000000u;
	fast_tp_slot_open(&seq[0], owner_lo, owner_hi, 0x80003000u);
	assert(fast_tp_lookup(seq, FAST_TP_SLOTS, 0x00000010u) == 0x80003000u);
	fast_tp_slot_close(&seq[0]);
	owner_lo = 1, owner_hi = 0;
	check_state();
}

int main(void)
{
	struct macbox_fast_tp_slot t[FAST_TP_SLOTS];
	memset(t, 0, sizeof t);
	/* an empty table: every read is the system call */
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0) == 0);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xeffffff0u) == 0);

	/* the Mac thread: Mac RAM from 0, a signal stack on the heap, the main stack */
	const uint32_t mac = 0x80123450u, input = 0x80345670u;
	t[0] = (struct macbox_fast_tp_slot){ 0, 0x01000000u, mac, mac };
	t[1] = (struct macbox_fast_tp_slot){ 0x80812000u, 0x80822000u, mac, mac };
	t[2] = (struct macbox_fast_tp_slot){ 0xefe00000u, 0xf0000000u, mac, mac };
	/* another thread's stack, after a freed slot */
	t[4] = (struct macbox_fast_tp_slot){ 0xc0100000u, 0xc0200000u, input, input };
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0x00000000u) == mac);	/* Mac RAM from 0 */
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0x00fffffcu) == mac);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0x01000000u) == 0);	/* the ROM above it */
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xefe00000u) == mac);	/* lo is inside */
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xeffffffcu) == mac);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xf0000000u) == 0);	/* hi is outside */
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0x80821ffcu) == mac);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0x80822000u) == 0);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xc0100000u) == input);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xc01ffffcu) == input);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xc0200000u) == 0);
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xc0300000u) == 0);	/* a thread without a slot */

	/* a slot closed by its hi word never matches, whatever lo says */
	t[4].hi = 0;
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xc0100000u) == 0);
	/* the last slot is searched too */
	t[FAST_TP_SLOTS - 1] = (struct macbox_fast_tp_slot){ 0xd0000000u, 0xd0010000u, input, input };
	assert(fast_tp_lookup(t, FAST_TP_SLOTS, 0xd0000010u) == input);
	sequences();
	printf("fast_tp: ok (%u slot states checked)\n", states);
	return 0;
}
