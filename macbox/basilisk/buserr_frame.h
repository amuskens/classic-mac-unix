// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * buserr_frame.h - the Linux frame macbox returns through after it hands a
 * bus error to Mac OS (main_macbox.cpp mac_bus_error). Plain C for the host
 * test (test_buserr_frame.c) and the in-guest test
 * (tools/crashtest/buserr-frame-test.c).
 *
 * A SIGSEGV or SIGBUS handler gets the CPU's fault frame format and vector
 * offset in the ucontext slot after the floating-point area
 * (uc->__glibc_reserved1[mac_format_slot], fpe_frame.h), and the rest of
 * the hardware frame after it. On sigreturn, Linux/m68k rebuilds that frame
 * on the kernel stack and returns with RTE (arch/m68k/kernel/signal.c,
 * rt_restore_ucontext -> mangle_kernel_stack).
 *
 * On a 68020 or 68030 a data fault stacks format $A (short bus cycle fault)
 * or $B (long bus cycle fault). These hold the instruction's internal state,
 * and RTE from them continues the instruction: with DF set in the SSW the
 * CPU reruns the faulting data cycle. It does not start at the PC in the
 * frame. Changing only the PC, as macbox does to enter the Mac's vector 8
 * handler, therefore faults again at the same access. The kernel does the
 * same when it enters a signal handler (setup_rt_frame): it drops the extra
 * frame and returns with format 0, which RTE restarts at the PC.
 *
 * macbox_buserr_formatvec() returns the format/vector word to put back:
 * format 0 with the same vector offset for $A and $B on an 020 or 030, and
 * the word unchanged otherwise. The 68040's format 7 restarts at the PC and
 * carries pending write-backs that Linux completes on sigreturn
 * (berr_040cleanup), so it stays as it is.
 */
#ifndef MACBOX_BUSERR_FRAME_H
#define MACBOX_BUSERR_FRAME_H

#include <stdint.h>

static inline uint32_t macbox_buserr_formatvec(uint32_t fv, int cpu_type)
{
	unsigned format = (fv >> 12) & 15;
	if (cpu_type < 4 && (format == 0xa || format == 0xb))
		return fv & 0x0fff;
	return fv;
}

/*
 * macbox_frame_redirectable() answers a different question, for a signal
 * that arrives on its own (SIG_IRQ, the Mac's interrupt): may the handler
 * send the interrupted code elsewhere by changing the PC and A7 in the
 * ucontext? Linux delivers such a signal on the way back from whatever
 * exception is returning to user mode. On a 68020 or 68030 that is often a
 * page fault: every first touch of a page of Mac RAM, and every page the
 * kernel reclaimed and has to read in again, is a bus error with a format
 * $A or $B frame. A 68882 that lets the CPU take an interrupt while it is
 * busy leaves a format $9 (coprocessor mid-instruction) frame. RTE from $A
 * or $B continues the faulting instruction from the CPU's internal state
 * and does not start at the new PC; RTE from $9 resumes the FPU
 * instruction's dialog with the coprocessor, which a move would break. A
 * handler that pushes the Mac's interrupt frame and moves the PC therefore
 * leaves the frame on the Mac's stack and returns into the code it
 * interrupted, 8 bytes lower and at virtual IPL 1. The next RTS pops the frame's SR word and the high
 * word of its PC as an address (macbox on a IIcx: "bus error at pc ...,
 * address 20080020"). The interrupt must then stay pending until the next
 * point where it can be taken (the next tick, trap or lowered IPL).
 * Format 0 and the 68040's format 7 (restarted at the PC) can be
 * redirected; Snow and QEMU restart every frame at the PC and do not show
 * the difference.
 */
static inline int macbox_frame_redirectable(uint32_t fv)
{
	unsigned format = (fv >> 12) & 15;
	return format != 0x9 && format != 0xa && format != 0xb;
}

#endif
