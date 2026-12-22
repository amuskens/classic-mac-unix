/* Host test of fast_tp_lookup(), the C reference for fast_tp_asm.S. */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "fast_tp.h"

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
	printf("fast_tp: ok\n");
	return 0;
}
