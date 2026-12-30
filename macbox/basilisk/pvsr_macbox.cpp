/*
 *  pvsr_macbox.cpp - paravirtual SR patches for macbox (docs/performance-030.md)
 *
 *  Mac OS masks interrupts with MOVE SR,-(SP) / ORI #$0700,SR ...
 *  MOVE (SP)+,SR. In a macbox every one of those is a privilege violation:
 *  a kernel entry on the personality's fast path, a SIGILL without it. On a
 *  16 MHz 68030 even the kernel's fast path costs tens of microseconds.
 *
 *  This file rewrites the hottest such sites of the ROM, once at startup,
 *  into jumps to trampolines that do the same thing in user mode against
 *  the virtual SR (macbox_vcpu.sr, which the kernel and the SIGILL path
 *  share). The sites are an explicit whitelist: ROM offset, the exact bytes
 *  expected there, and a window of whole instructions that was checked by
 *  hand in a disassembly (instruction boundaries) and is checked here
 *  against every PC-relative branch in the ROM (no Bcc/BSR/DBcc or
 *  JMP/JSR/LEA/PEA (d16,PC) may land inside the window except at its
 *  start). A site whose bytes differ (another ROM, or a Basilisk patch on
 *  top) is skipped.
 *
 *  What that scan cannot see: absolute addresses into the ROM (System
 *  patches that call or jump back into it, the trap dispatch tables, jump
 *  tables built at run time). PvsrAfterStartup(), at the end of startup
 *  (the first Sony accRun, after the System and its extensions installed
 *  their patches), scans low memory (both trap tables) and the System heap
 *  for any 32-bit word that holds the address of a window's interior, and
 *  puts the original ROM bytes back at such a window. An entry before that
 *  point, or from code that computes the address, is not caught: the
 *  words after the JMP are ILLEGAL ($4AFC), so an entry from 6 bytes on
 *  stops with an illegal-instruction exception instead of running on;
 *  an entry at +2 or +4 would run the JMP's address words. See
 *  docs/performance-030.md, 3.3.
 *
 *  Semantics kept:
 *   - the virtual SR: same S/IPL bits as the real instruction would leave,
 *     the CCR as the real instruction would leave it;
 *   - interrupts: a lowered mask is written first, then the pending word
 *     is tested; if anything is pending the trampoline executes the real
 *     privileged instruction, so the kernel (or the SIGILL handler) takes
 *     the interrupt exactly as before. An interrupt raised after the test
 *     is delivered by macbox's SIGUSR1 handler, which sees the lowered mask.
 *     Raising the mask is one read-modify-write instruction, so a host
 *     signal sees either the old or the new mask, as on hardware.
 *   - anything unusual (virtual S bit clear, a new SR with S clear, T or M
 *     set) executes the original privileged instruction instead.
 *  The trampolines live in their own mapping right after the ROM, at a
 *  fixed address (ROMBaseMac + 1 MB), so the ROM's JMPs to them are the
 *  same in every macbox with the same RAM size (snapshots).
 *
 *  MACBOX_PVSR=0 turns all of this off (A/B tests).
 */

#include "sysdeps.h"
#include <stdint.h>
#include <algorithm>
#include <arpa/inet.h>
#include <sys/mman.h>
#include "cpu_emulation.h"
#include "main.h"

// macbox_vcpu (main_macbox.cpp, C linkage): the virtual SR is its first
// word, the pending levels the second.
extern "C" char macbox_vcpu[];
extern "C" void EmulOpIrqEntry(void);	// asm_support.S
extern "C" { uint32 macbox_irq_jsr; }	// 60 Hz EMUL_OPs taken by the JSR (SIGUSR2)

#define PV_AREA_SIZE	0x10000
#define ROM_AREA_SIZE	0x100000	// ROM_MAX_SIZE in main_macbox.cpp

static uint16 *pv_base;		// trampoline area (host = Mac address)
struct pv_patched { uint32 start; uint8 len; uint16 bytes[6]; const char *what; };
static pv_patched pv_done[16];	// patched windows, for PvsrAfterStartup()
static uint32 pv_used;		// bytes
static int pv_nsites;
uint32 pvsr_area_mac, pvsr_area_size;	// for the SIGUSR2 sampler / profile

/*
 *  A tiny 68k assembler for the trampolines
 */
struct pv_asm {
	uint16 *p, *start;
	uint16 *fix[48]; int fix_label[48]; int nfix;
	uint16 *label[32];
	void w(uint16 x) { *p++ = x; }
	void l(uint32 x) { *p++ = x >> 16; *p++ = x; }
	void bra_s(uint16 op, int lbl) {	// Bcc.S to a label: patched in done()
		fix[nfix] = p; fix_label[nfix++] = lbl; w(op);
	}
	void here(int lbl) { label[lbl] = p; }
	bool done(void) {
		for (int i = 0; i < nfix; i++) {
			int d = (int)((uint8 *)label[fix_label[i]] - ((uint8 *)fix[i] + 2));
			if (d == 0 || d < -128 || d > 127) return false;
			*fix[i] |= (uint8)d;
		}
		return true;
	}
};

enum { BEQ_S = 0x6700, BNE_S = 0x6600, BLO_S = 0x6500, BHI_S = 0x6200, BRA_S = 0x6000 };
static uint32 VSR, PEND;	// absolute addresses of the virtual SR and pending words

// --- emitters for the privileged instructions (no registers clobbered) ---

// btst #5,vsr ; beq.s slow  (virtual user mode: the real instruction)
static void e_need_s(pv_asm &a, int slow) { a.w(0x0839); a.w(5); a.l(VSR); a.bra_s(BEQ_S, slow); }

// MOVE SR,-(SP)
static void e_push(pv_asm &a, int l_slow, int l_done)
{
	a.w(0x42e7);			// move.w ccr,-(sp)
	a.w(0x0839); a.w(5); a.l(VSR);	// btst #5,vsr
	a.bra_s(BEQ_S, l_slow);
	a.w(0x1eb9); a.l(VSR);		// move.b vsr,(sp)	(SR = system byte : CCR)
	a.w(0x44d7);			// move.w (sp),ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.w(0x40e7);			// move.w sr,-(sp)	(real)
	a.here(l_done);
}

// MOVE SR,-(SP) then ORI.W #imm,SR (the usual critical section entry)
static void e_push_ori(pv_asm &a, uint16 imm, int l_slow, int l_done)
{
	a.w(0x42e7);			// move.w ccr,-(sp)
	a.w(0x0839); a.w(5); a.l(VSR);	// btst #5,vsr
	a.bra_s(BEQ_S, l_slow);
	a.w(0x1eb9); a.l(VSR);		// move.b vsr,(sp)	(old SR = system byte : CCR)
	a.w(0x0079); a.w(imm & 0x0700); a.l(VSR);	// ori.w #ipl,vsr
	a.w(0x44d7);			// move.w (sp),ccr
	if (imm & 0x1f) { a.w(0x003c); a.w(imm & 0x1f); }	// ori.b #x,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.w(0x40e7);			// move.w sr,-(sp)	(real)
	a.w(0x007c); a.w(imm);		// ori.w #imm,sr	(real)
	a.here(l_done);
}

// ORI.W #imm,SR (imm only sets IPL/CCR bits)
static void e_ori(pv_asm &a, uint16 imm, int l_slow, int l_done)
{
	a.w(0x42e7);			// move.w ccr,-(sp)
	a.w(0x0839); a.w(5); a.l(VSR);	// btst #5,vsr
	a.bra_s(BEQ_S, l_slow);
	a.w(0x0079); a.w(imm & 0x0700); a.l(VSR);	// ori.w #ipl,vsr
	a.w(0x44df);			// move.w (sp)+,ccr
	if (imm & 0x1f) { a.w(0x003c); a.w(imm & 0x1f); }	// ori.b #x,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.w(0x007c); a.w(imm);		// ori.w #imm,sr	(real)
	a.here(l_done);
}

// ANDI.W #imm,SR (imm keeps S; may lower the IPL)
static void e_andi(pv_asm &a, uint16 imm, int l_slow, int l_done)
{
	a.w(0x42e7);			// move.w ccr,-(sp)
	a.w(0x0839); a.w(5); a.l(VSR);	// btst #5,vsr
	a.bra_s(BEQ_S, l_slow);
	a.w(0x0279); a.w(imm | 0x00ff); a.l(VSR);	// andi.w #imm,vsr (mask first)
	a.w(0x4a79); a.l(PEND);		// tst.w pending
	a.bra_s(BNE_S, l_slow);		// (the real ANDI repeats it; the kernel takes the IRQ)
	a.w(0x44df);			// move.w (sp)+,ccr
	if ((imm & 0x1f) != 0x1f) { a.w(0x023c); a.w((imm | 0xe0) & 0xff); }	// andi.b #x,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.w(0x027c); a.w(imm);		// andi.w #imm,sr	(real)
	a.here(l_done);
}

// MOVE #imm,SR (imm: S set, no T/M)
static void e_movei(pv_asm &a, uint16 imm, int l_slow, int l_done)
{
	e_need_s(a, l_slow);
	a.w(0x33fc); a.w(imm & 0xff00); a.l(VSR);	// move.w #sys,vsr
	if ((imm & 0x0700) != 0x0700) {
		a.w(0x4a79); a.l(PEND);	// tst.w pending
		a.bra_s(BNE_S, l_slow);
	}
	a.w(0x44fc); a.w(imm & 0xff);	// move.w #ccr,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x46fc); a.w(imm);		// move.w #imm,sr	(real)
	a.here(l_done);
}

// MOVE (SP)+,SR
static void e_pop(pv_asm &a, int l_slow, int l_done, int l_ipl7, int l_fast)
{
	e_need_s(a, l_slow);
	a.w(0x0c17); a.w(0x0020);	// cmpi.b #$20,(sp)	new S set, T/M clear,
	a.bra_s(BLO_S, l_slow);		// bit 11 clear: $20..$27
	a.w(0x0c17); a.w(0x0027);	// cmpi.b #$27,(sp)
	a.bra_s(BHI_S, l_slow);
	a.bra_s(BEQ_S, l_ipl7);		// IPL 7: nothing can be taken
	a.w(0x13d7); a.l(VSR);		// move.b (sp),vsr	(mask first, then:)
	a.w(0x4a79); a.l(PEND);		// tst.w pending
	a.bra_s(BNE_S, l_slow);		// the real MOVE repeats it; the kernel takes the IRQ
	a.bra_s(BRA_S, l_fast);
	a.here(l_ipl7);
	a.w(0x13d7); a.l(VSR);		// move.b (sp),vsr
	a.here(l_fast);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x46df);			// move.w (sp)+,sr	(real)
	a.here(l_done);
}

// MOVE SR,Dn
static void e_sr_to_d(pv_asm &a, int n, int l_slow, int l_done)
{
	a.w(0x42e7);			// move.w ccr,-(sp)
	a.w(0x0839); a.w(5); a.l(VSR);	// btst #5,vsr
	a.bra_s(BEQ_S, l_slow);
	a.w(0x1eb9); a.l(VSR);		// move.b vsr,(sp)
	a.w(0x3017 | (n << 9));		// move.w (sp),dn
	a.w(0x44df);			// move.w (sp)+,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slow);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.w(0x40c0 | n);		// move.w sr,dn	(real)
	a.here(l_done);
}

// MOVE Dn,SR
static void e_d_to_sr(pv_asm &a, int n, int l_slow, int l_done, int l_slowp, int l_fast)
{
	e_need_s(a, l_slow);
	a.w(0x3f00 | n);		// move.w dn,-(sp)
	a.w(0x0c17); a.w(0x0020);	// cmpi.b #$20,(sp)
	a.bra_s(BLO_S, l_slowp);
	a.w(0x0c17); a.w(0x0027);	// cmpi.b #$27,(sp)
	a.bra_s(BHI_S, l_slowp);
	a.w(0x13d7); a.l(VSR);		// move.b (sp),vsr	(mask first, then:)
	a.w(0x0c17); a.w(0x0027);	// cmpi.b #$27,(sp)	IPL 7: nothing to take
	a.bra_s(BEQ_S, l_fast);
	a.w(0x4a79); a.l(PEND);		// tst.w pending
	a.bra_s(BNE_S, l_slowp);
	a.here(l_fast);
	a.w(0x44df);			// move.w (sp)+,ccr
	a.bra_s(BRA_S, l_done);
	a.here(l_slowp);
	a.w(0x548f);			// addq.l #2,sp	(no flags)
	a.here(l_slow);
	a.w(0x46c0 | n);		// move.w dn,sr	(real)
	a.here(l_done);
}

/*
 *  Instruction lengths for the window: privileged SR instructions (emulated)
 *  and a few position-independent instructions that are copied as they are.
 *  Returns 0 for anything else (the window is then rejected).
 */
enum { I_COPY, I_PUSH, I_POP, I_ORI, I_ANDI, I_MOVEI, I_SRDN, I_DNSR, I_RTS };
static int insn_len(const uint16 *p, int *kind)
{
	uint16 w = p[0];
	*kind = I_COPY;
	switch (w) {
	case 0x40e7: *kind = I_PUSH; return 2;
	case 0x46df: *kind = I_POP; return 2;
	case 0x007c: *kind = I_ORI; return (p[1] & 0xd8e0) == 0 ? 4 : 0;	// IPL/S/CCR bits only
	case 0x027c: *kind = I_ANDI; return (p[1] & 0x2000) ? 4 : 0;		// keeps S
	case 0x46fc: *kind = I_MOVEI; return (p[1] & 0xf8e0) == 0x2000 ? 4 : 0;
	case 0x4e75: *kind = I_RTS; return 2;
	case 0x4e71: return 2;				// nop
	case 0x4cdf: case 0x48e7: return 4;		// movem.l (sp)+,list / list,-(sp)
	}
	if ((w & 0xfff8) == 0x40c0) { *kind = I_SRDN; return 2; }
	if ((w & 0xfff8) == 0x46c0) { *kind = I_DNSR; return 2; }
	if ((w & 0xf100) == 0x7000) return 2;		// moveq
	if ((w & 0xf1ff) == 0x201f || (w & 0xf1ff) == 0x205f) return 2;	// move.l (sp)+,Dn/An
	if ((w & 0xfff0) == 0x2f00) return 2;		// move.l Dn/An,-(sp)
	if ((w & 0xf1f0) == 0x2000 || (w & 0xf1f0) == 0x2040) return 2;	// move(a).l Rn,Rm
	if ((w & 0xfff8) == 0x4240 || (w & 0xfff8) == 0x4280) return 2;	// clr.w/l Dn
	if ((w & 0xfff8) == 0x4a40 || (w & 0xfff8) == 0x4a80) return 2;	// tst.w/l Dn
	if ((w & 0xfff8) == 0x4250) return 2;		// clr.w (An)
	if ((w & 0xfff8) == 0x42a8) return 4;		// clr.l (d16,An)
	if ((w & 0xfff8) == 0x4aa8) return 4;		// tst.l (d16,An)
	if ((w & 0xf1ff) == 0x2038) return 4;		// move.l (xxx).W,Dn
	if ((w & 0xf1f8) == 0x2068) return 4;		// movea.l (d16,An),Am
	if ((w & 0xf1f8) == 0x3140) return 4;		// move.w Dn,(d16,Am)
	if ((w & 0xf1f8) == 0x5048 || (w & 0xf1f8) == 0x5148) return 2;	// addq/subq.w #n,An
	return 0;
}

/*
 *  Branch targets in the ROM: decode every even offset as a branch
 *  (Bcc/BRA/BSR .S/.W/.L, DBcc, JMP/JSR/LEA/PEA (d16,PC)) and mark where it
 *  would land. Data decoded as branches only add targets, which can only
 *  reject sites.
 */
static uint8 *rom_targets;	// bitmap, one bit per ROM word

static void mark(uint32 off)
{
	if (off < ROMSize && !(off & 1))
		rom_targets[off >> 4] |= 1 << ((off >> 1) & 7);
}
static bool is_target(uint32 off) { return rom_targets[off >> 4] & (1 << ((off >> 1) & 7)); }

static void scan_rom_targets(void)
{
	rom_targets = (uint8 *)calloc(ROMSize / 16 + 1, 1);
	// ROM is word-aligned. Only fetch extension words for instructions
	// that actually use a displacement. Most words are not branches.
	const uint16 *r = (const uint16 *)ROMBaseHost;
	for (uint32 o = 0; o + 6 <= ROMSize; o += 2, r++) {
		uint16 w = ntohs(r[0]);
		if ((w & 0xf000) == 0x6000) {
			int8 d8 = w & 0xff;
			if (d8 == 0) mark(o + 2 + (int16)ntohs(r[1]));
			else if (d8 == -1) mark(o + 2 + ((uint32)ntohs(r[1]) << 16) + ntohs(r[2]));
			else mark(o + 2 + d8);
		} else if ((w & 0xf0f8) == 0x50c8 || w == 0x4efa || w == 0x4eba ||
		           w == 0x487a || (w & 0xf1ff) == 0x41fa) {
			mark(o + 2 + (int16)ntohs(r[1])); // DBcc or PC-relative JMP/JSR/PEA/LEA
		}
	}
}

/*
 *  The site whitelist (ROM F1ACAD13, Quadra 610/650/800; see
 *  docs/performance-030.md for how it was made). start = ROM offset of the
 *  window, bytes = what must be there, len = window length in bytes.
 */
struct pv_site { uint32 start; uint8 len; uint16 bytes[6]; const char *what; };
#include "pvsr_sites.h"

static uint32 emit_window(uint32 start, const uint16 *code, int len)
{
	pv_asm a;
	a.start = a.p = (uint16 *)((uint8 *)pv_base + pv_used);
	a.nfix = 0;
	int lbl = 0, off = 0;
	bool ends = false;
	while (off < len) {
		int kind, n = insn_len(code + off / 2, &kind);
		if (!n || off + n > len || lbl + 4 > 32) return 0;
		const uint16 *ins = code + off / 2;
		int ls = lbl, ld = lbl + 1, l3 = lbl + 2, l4 = lbl + 3;
		lbl += 4;
		int k2;
		if (kind == I_PUSH && off + 6 <= len && insn_len(ins + 1, &k2) == 4 && k2 == I_ORI) {
			e_push_ori(a, ins[2], ls, ld);	// fused
			off += 6;
			continue;
		}
		switch (kind) {
		case I_PUSH: e_push(a, ls, ld); break;
		case I_POP: e_pop(a, ls, ld, l3, l4); break;
		case I_ORI: e_ori(a, ins[1], ls, ld); break;
		case I_ANDI: e_andi(a, ins[1], ls, ld); break;
		case I_MOVEI: e_movei(a, ins[1], ls, ld); break;
		case I_SRDN: e_sr_to_d(a, ins[0] & 7, ls, ld); break;
		case I_DNSR: e_d_to_sr(a, ins[0] & 7, ls, ld, l3, l4); break;
		case I_RTS: a.w(0x4e75); ends = true; break;
		default: for (int k = 0; k < n / 2; k++) a.w(ins[k]); break;
		}
		off += n;
		if (ends && off < len) return 0;	// RTS must be the last one
	}
	if (!ends) { a.w(0x4ef9); a.l(ROMBaseMac + start + len); }	// jmp back
	if (!a.done()) return 0;
	uint32 at = (uint32)(uintptr_t)a.start;
	pv_used = ((uint8 *)a.p - (uint8 *)pv_base + 3) & ~3;
	return at;
}

/*
 *  The 60 Hz handler's EMUL_OP. Basilisk's patch_rom_32 (rom_patches.cpp)
 *  writes NOP; NOP; EMUL_OP_IRQ; TST.L D0; BEQ.S at ROM+a296. The first six
 *  bytes become JSR stub.L, the stub (in the trampoline area, so that the
 *  ROM holds no address of macbox's code and the area's CRC covers it, see
 *  PvsrSnapshotIdent) is JMP EmulOpIrqEntry.L. The JSR pushes ROM+a29c, the
 *  PC after the EMUL_OP, so EmulOp() sees the same registers and the TST.L
 *  D0 after it runs as before: one kernel entry less per interrupt.
 *  MACBOX_PVSR_IRQ=0 keeps the EMUL_OP.
 */
static const pv_site pv_irq_site = { 0xa296, 6, { 0x4e71, 0x4e71, 0x7129 }, "60 Hz EMUL_OP_IRQ" };

static void pv_install_irq_call(int &skipped)
{
	const pv_site &s = pv_irq_site;
	const char *e = getenv("MACBOX_PVSR_IRQ");
	const char *why = e && strcmp(e, "0") == 0 ? "off (MACBOX_PVSR_IRQ=0)" : NULL;
	uint16 *site = (uint16 *)(ROMBaseHost + s.start);
	for (int k = 0; !why && k < s.len / 2; k++)
		if (ntohs(site[k]) != s.bytes[k])
			why = "different bytes (other ROM, or patched)";
	for (int k = 2; !why && k < s.len; k += 2)
		if (is_target(s.start + k))
			why = "a branch lands inside";
	if (!why && pv_nsites >= (int)(sizeof pv_done / sizeof pv_done[0]))
		why = "table full";
	if (!why && pv_used + 8 > PV_AREA_SIZE)
		why = "no room";
	if (why) {
		skipped++;
		printf("macbox: pvsr: site ROM+%x (%s) skipped: %s\n", s.start, s.what, why);
		return;
	}
	uint16 *stub = (uint16 *)((uint8 *)pv_base + pv_used);
	uint32 entry = (uint32)(uintptr_t)EmulOpIrqEntry, at = (uint32)(uintptr_t)stub;
	stub[0] = 0x4ef9;			// jmp EmulOpIrqEntry.L
	stub[1] = entry >> 16;
	stub[2] = entry & 0xffff;
	pv_used = (pv_used + 6 + 3) & ~3;
	site[0] = htons(0x4eb9);		// jsr stub.L
	site[1] = htons(at >> 16);
	site[2] = htons(at & 0xffff);
	FlushCodeCache(site, 6);
	pv_patched &d = pv_done[pv_nsites++];
	d.start = s.start;
	d.len = s.len;
	memcpy(d.bytes, s.bytes, sizeof d.bytes);
	d.what = s.what;
	if (getenv("MACBOX_PVSR_DEBUG"))
		printf("macbox: pvsr: site ROM+%x (%s) -> %08x\n", s.start, s.what, at);
}

void PvsrInstall(void)
{
	const char *e = getenv("MACBOX_PVSR");
	if (e && strcmp(e, "0") == 0) {
		printf("macbox: paravirtual SR patches off (MACBOX_PVSR=0)\n");
		return;
	}
	uint32 at = ROMBaseMac + ROM_AREA_SIZE;
	// Inside the MacBox TT window (main_macbox.cpp) the memory is already
	// there, zeroed by the kernel; a mapping of its own would fail.
	extern uint32 macbox_tt_base, macbox_tt_size;
	void *m = macbox_tt_size && at >= macbox_tt_base &&
	          at + PV_AREA_SIZE <= macbox_tt_base + macbox_tt_size ? (void *)(uintptr_t)at :
	          mmap((void *)(uintptr_t)at, PV_AREA_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (m == MAP_FAILED || (uint32)(uintptr_t)m != at) {
		fprintf(stderr, "macbox: paravirtual SR patches: cannot map %08x: %s\n", at, strerror(errno));
		return;
	}
	pv_base = (uint16 *)m;
	pvsr_area_mac = at;
	pvsr_area_size = PV_AREA_SIZE;
	VSR = (uint32)(uintptr_t)macbox_vcpu;
	PEND = VSR + 2;
	scan_rom_targets();
	int skipped = 0;
	for (unsigned i = 0; i < sizeof pv_sites / sizeof pv_sites[0]; i++) {
		const pv_site &s = pv_sites[i];
		if (!s.len)
			continue;
		uint16 *site = (uint16 *)(ROMBaseHost + s.start);
		const char *why = NULL;
		if (s.start + s.len > ROMSize || s.len < 6 || s.len > 12)
			why = "bad entry";
		for (int k = 0; !why && k < s.len / 2; k++)
			if (ntohs(site[k]) != s.bytes[k])
				why = "different bytes (other ROM, or patched)";
		for (int k = 2; !why && k < s.len; k += 2)	// nothing may branch into the window
			if (is_target(s.start + k))
				why = "a branch lands inside";
		uint16 code[6];
		for (int k = 0; !why && k < s.len / 2; k++)
			code[k] = s.bytes[k];
		uint32 tramp = why ? 0 : emit_window(s.start, code, s.len);
		if (!tramp) {
			skipped++;
			printf("macbox: pvsr: site ROM+%x (%s) skipped: %s\n", s.start, s.what,
			       why ? why : "cannot emit");
			continue;
		}
		if (getenv("MACBOX_PVSR_DEBUG"))
			printf("macbox: pvsr: site ROM+%x (%s) -> %08x\n", s.start, s.what, tramp);
		if (pv_nsites >= (int)(sizeof pv_done / sizeof pv_done[0])) {
			skipped++;
			printf("macbox: pvsr: site ROM+%x skipped: table full\n", s.start);
			continue;
		}
		// jmp tramp, then ILLEGAL up to the window length: never reached
		// on the normal path; a stray entry there traps instead of running
		site[0] = htons(0x4ef9);
		site[1] = htons(tramp >> 16);
		site[2] = htons(tramp & 0xffff);
		for (int k = 3; k < s.len / 2; k++)
			site[k] = htons(0x4afc);
		pv_patched &d = pv_done[pv_nsites++];
		d.start = s.start;
		d.len = s.len;
		memcpy(d.bytes, s.bytes, sizeof d.bytes);
		d.what = s.what;
	}
	pv_install_irq_call(skipped);
	free(rom_targets);
	FlushCodeCache(pv_base, PV_AREA_SIZE);
	printf("macbox: paravirtual SR patches: %d ROM sites (%d skipped), %u bytes of trampolines at %08x\n",
	       pv_nsites, skipped, pv_used, at);
}

/*
 *  After startup (PatchAfterStartup(), the first Sony accRun): look for
 *  absolute pointers into a window's interior that the ROM branch scan
 *  cannot see: low memory (the OS and Toolbox trap tables at $400 and
 *  $E00) and the System heap, every even offset. Such a window gets its
 *  original ROM bytes back. Runs on the Mac thread inside an EMUL_OP, so
 *  no Mac code is between the window's JMP and its end (the interior is
 *  never executed, and a trampoline returns to the window's end, which
 *  does not change).
 */
void PvsrAfterStartup(void)
{
	static bool done;
	if (done || !pv_nsites)
		return;
	done = true;
	uint32 lo = ~0u, hi = 0;
	for (int i = 0; i < pv_nsites; i++) {
		lo = std::min(lo, ROMBaseMac + pv_done[i].start + 2);
		hi = std::max(hi, ROMBaseMac + pv_done[i].start + pv_done[i].len);
	}
	uint32 end = ReadMacInt32(0x2a6);		// SysZone
	if (end >= 0x2000 && end < RAMSize)
		end = ReadMacInt32(end);		// its bkLim
	if (end < 0x2000 || end > RAMSize)
		end = 0x2000;				// low memory only
	int restored = 0, hits = 0;
	auto check = [&](uint32 o, uint32 v) {
		for (int i = 0; i < pv_nsites; i++) {
			pv_patched &d = pv_done[i];
			uint32 w = ROMBaseMac + d.start;
			if (v <= w || v >= w + d.len)
				continue;
			hits++;
			printf("macbox: pvsr: %08x holds %08x, inside window ROM+%x (%s): ROM bytes restored\n",
			       o, v, d.start, d.what);
			uint16 *site = (uint16 *)(ROMBaseHost + d.start);
			for (int k = 0; k < d.len / 2; k++)
				site[k] = htons(d.bytes[k]);
			FlushCodeCache(site, d.len);
			d.len = 0;			// no longer patched
			restored++;
		}
	};
	const uint16 *m = (const uint16 *)Mac2HostAddr(0);
	const uint16 hw = htons(lo >> 16);
	for (uint32 o = 0; o + 4 <= end; o += 2) {
		if (m[o / 2] != hw && m[o / 2] != htons(hi >> 16))
			continue;
		uint32 v = (ntohs(m[o / 2]) << 16) | ntohs(m[o / 2 + 1]);
		if (v >= lo && v < hi)
			check(o, v);
	}
	// test hook: MACBOX_PVSR_FAKEPTR=<ROM offset> acts as one more such
	// pointer (shown at address ffffffff), to exercise the restore
	if (const char *f = getenv("MACBOX_PVSR_FAKEPTR"))
		check(0xffffffff, ROMBaseMac + (uint32)strtoul(f, NULL, 16));
	printf("macbox: pvsr: after startup, %u KB of low memory and System heap scanned: "
	       "%d pointer(s) into windows, %d window(s) restored\n", end / 1024, hits, restored);
}

/*
 *  Snapshots (docs/snapshots.md): a snapshot's ROM image holds the JMPs
 *  into the trampoline area and its stacks may hold return addresses in
 *  there, but the area itself is outside the RAM+ROM image. The snapshot
 *  records it (active, base, size, CRC of the code) and a restore refuses
 *  an instance whose area differs (snapshot_macbox.cpp).
 */
#include "snapshot_format.h"

void PvsrSnapshotIdent(uint32 &active, uint32 &base, uint32 &used, uint32 &crc)
{
	active = pv_base && pv_nsites > 0;
	base = active ? pvsr_area_mac : 0;
	used = active ? pv_used : 0;
	crc = active ? snapshot_crc32(0, pv_base, pv_used) : 0;
}
