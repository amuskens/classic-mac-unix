#ifndef MACBOX_FPE_FRAME_H
#define MACBOX_FPE_FRAME_H

#include <stdint.h>
#include <signal.h>
#include <ucontext.h>

// Linux/m68k arch/m68k/kernel/signal.c stores uc_formatvec after the
// 216-byte floating-point area, followed by the extra hardware frame.
// This offset is independent of the kernel's per-task FPSTATESIZE.
static const int mac_format_slot = 216 / 4;

// Linux/m68k maps several different vectors to the same signal code.
// Check the pair before looking up the Mac handler. Only accept the
// format-0 FP and format-2 integer frames we know how to reconstruct.
static inline bool macbox_arithmetic_vector(int code, uint32_t fv)
{
	switch (code) {
	case FPE_INTDIV: return fv == 0x2014;
	case FPE_INTOVF: return fv == 0x2018 || fv == 0x201c;
	case FPE_FLTINV: return fv == 0xc0 || fv == 0xd0 || fv == 0xd8;
	case FPE_FLTRES: return fv == 0xc4;
	case FPE_FLTDIV: return fv == 0xc8;
	case FPE_FLTUND: return fv == 0xcc;
	case FPE_FLTOVF: return fv == 0xd4;
	default: return false;
	}
}

// Keep Linux's saved frame, current FP registers and continuation
// intact. Mac OS decides whether and how to resume the calculation.
static inline bool macbox_arithmetic_frame(int code, uint32_t addr, ucontext_t *uc,
        uint32_t memory_end, uint32_t ram_size, uint16_t virtual_sr,
        uint32_t handler, uint16_t &vector)
{
	const uint32_t fv = uc->__glibc_reserved1[mac_format_slot];
	if (!macbox_arithmetic_vector(code, fv)) return false;
	const bool instruction_address = (fv >> 12) == 2;
	greg_t *g = uc->uc_mcontext.gregs;
	uint32_t pc = g[R_PC], sp = g[R_A7];
	if (!(virtual_sr & 0x2000) || ((handler | addr | pc | sp) & 1) ||
	    addr < 0x100 || pc >= memory_end || handler == pc ||
	    handler < 0x100 || handler >= memory_end || sp < 0x1000 || sp > ram_size)
		return false;
	if (instruction_address) {
		if (addr != uc->__glibc_reserved1[mac_format_slot + 1] ||
		    pc <= addr || pc - addr > 22) return false;
	} else if (pc != addr) return false;
	sp -= instruction_address ? 12 : 8;
	// Native, big-endian guest. The frame is only word aligned.
	uint16_t *frame = (uint16_t *)(uintptr_t)sp;
	frame[0] = (g[R_PS] & 0xff) | virtual_sr;
	frame[1] = pc >> 16;
	frame[2] = pc;
	frame[3] = fv;
	if (instruction_address) {
		frame[4] = addr >> 16;
		frame[5] = addr;
	}
	g[R_A7] = sp;
	g[R_PC] = handler;
	vector = fv & 0xfff;
	return true;
}

#endif
