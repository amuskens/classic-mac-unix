// Paravirtual SR sites in ROM F1ACAD13 (pvsr_macbox.cpp). Chosen from a
// MACBOX_PROFILE run of TrapLoad (tools/speed/profile.py, counts below are
// privilege violations per run) and checked by hand in a disassembly:
// every window is whole instructions, starts at an instruction boundary and
// executes in place in the ROM. PvsrInstall() re-checks the bytes and that no
// PC-relative branch in the ROM lands inside a window; PvsrAfterStartup()
// looks for stored pointers into one. docs/performance-030.md, 3.3.
//	ROM offset, length, bytes, what
static const pv_site pv_sites[] = {
	// queue at $14A: MOVE SR,-(SP); ORI #$700,SR (24051 x2)
	{ 0xb41c, 6, { 0x40e7, 0x007c, 0x0700 }, "b41c push+ori" },
	// its exit: MOVE (SP)+,SR; CLR.W (A0); CLR.L 2(A0); MOVEQ #-1,D0; RTS (24049)
	{ 0xb496, 12, { 0x46df, 0x4250, 0x42a8, 0x0002, 0x70ff, 0x4e75 }, "b496 pop..rts" },
	// interrupt dispatch tail: MOVE #$2000,SR; MOVE.L $110.W,D0 (23208)
	{ 0xa2a8, 8, { 0x46fc, 0x2000, 0x2038, 0x0110 }, "a2a8 move #2000" },
	// Enqueue: MOVE SR,-(SP); ADDQ.W #2,A1; ORI #$700,SR (5051 x2)
	{ 0x9930, 8, { 0x40e7, 0x5449, 0x007c, 0x0700 }, "Enqueue entry" },
	// Enqueue exit: SUBQ.W #2,A1; MOVE (SP)+,SR; RTS (5051)
	{ 0x9950, 6, { 0x5549, 0x46df, 0x4e75 }, "Enqueue exit" },
	// (1580 each)
	{ 0xb58a, 8, { 0x40e7, 0x40c1, 0x007c, 0x0700 }, "b58a push+sr+ori" },
	{ 0xb596, 8, { 0x007c, 0x0700, 0x4aa9, 0x0008 }, "b596 ori+tst" },
	{ 0xb5d8, 6, { 0x46c1, 0x3140, 0x0010 }, "b5d8 move d1,sr" },
	{ 0xb5fc, 6, { 0x40e7, 0x007c, 0x0700 }, "b5fc push+ori" },
	{ 0xb610, 6, { 0x7000, 0x46df, 0x4e75 }, "b610 pop+rts" },
	{ 0xb616, 6, { 0x46df, 0x2069, 0x0008 }, "b616 pop" },
	// (423 each: ROM+a3dc..a40e is rewritten by Basilisk's own ROM patches,
	// EMUL_OP $7123 at a3e2, so the original a3e4 bytes are gone; not patched)
	// (a41e MOVEQ/MOVE (SP)+,SR/MOVEM: a branch lands inside, not patched)
	// (375 each)
	{ 0x6cfa, 6, { 0x40e7, 0x007c, 0x0700 }, "6cfa push+ori" },
	{ 0x6d26, 6, { 0x40e7, 0x007c, 0x0700 }, "6d26 push+ori" },
	{ 0x6d40, 6, { 0x46df, 0x201f, 0x4e75 }, "6d40 pop+rts" },
	{ 0, 0, { 0 }, "end" }
};
