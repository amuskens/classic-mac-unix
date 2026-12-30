/*
 * personality_test - exercise the m68k "Mac OS personality" kernel fast path
 * (patches/kernel/, docs/kernel-personality.md).
 *
 * 1. Slow-path baseline: the same loops as trapbench (A-line trap, ORI/ANDI
 *    to SR), handled by a SIGILL handler.  Numbers are comparable with
 *    trapbench's output.
 * 2. prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, &vcpu, flags): if the kernel
 *    does not know it, stop here with exit status 3.
 * 3. Correctness: SR emulation (all addressing modes the kernel decodes),
 *    CCR preservation, the format $0 A-line frame, RTE, MOVE USP, virtual
 *    user mode with stack switching and a virtual privilege violation,
 *    virtual interrupt delivery from the kernel when the IPL drops, and
 *    delivery from a SIGALRM handler (the userspace half of the design),
 *    fork inheritance, exec clearing, DISABLE, a CLONE_VM thread that has
 *    not registered, PTRACE_SINGLESTEP over an A-line, the same A-line
 *    workload on the C and the assembly path with the same results, the
 *    assembly path faster than the C one (so it is really taken), and
 *    signals arriving during a tight A-line loop.  Cache instructions
 *    (M68K_MACOS_F_CACHE), TRAP #n from the guest range (PR_M68K_MACOS_TRAPS),
 *    the kernel's BlockMove flush and line/page pushes (M68K_MACOS_F_KFLUSH,
 *    68040, root), FSAVE -(SP)/FRESTORE (SP)+ of an idle or null frame
 *    (M68K_MACOS_F_FPUIDLE), and the SIGILL fallbacks for an unusable
 *    vector table.
 * 4. Fast-path timings, printed in trapbench's format.
 *
 * Exit status: 0 all passed, 1 a check failed, 3 kernel lacks the prctl.
 * No root or vm.mmap_min_addr change needed.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/wait.h>

/* ---- uapi (include/uapi/linux/prctl.h, arch/m68k/include/uapi/asm/macos.h) */
#ifndef PR_M68K_MACOS
#define PR_M68K_MACOS		0x4d61634f
#define PR_M68K_MACOS_ENABLE	1
#define PR_M68K_MACOS_DISABLE	2
#define PR_M68K_MACOS_GET	3
#endif
#ifndef PR_M68K_MACOS_TRAPS
#define PR_M68K_MACOS_TRAPS	4
#endif
#ifndef PR_M68K_MACOS_VIRQ
#define PR_M68K_MACOS_VIRQ	6	/* patches/kernel/0150 */
#endif

#ifndef PR_M68K_MACOS_TICK
#define PR_M68K_MACOS_TICK	7	/* patches/kernel/0151 */
#endif

/* PR_M68K_MACOS_TICK: the timer of those interrupts, from the kernel's tick */
struct m68k_macos_tick {
	uint32_t n_frame, n_counted, n_signal;
};

/* PR_M68K_MACOS_VIRQ: interrupts without the signal handler */
struct m68k_macos_virq {
	uint32_t intflags, timer_bits, wake, stack_limit, max_periods;
	uint32_t inhibit;
	uint32_t periods, heartbeat, signals, overruns, dropped;
	uint32_t n_virq, n_fallback;
	uint32_t pace_period, pace_interval, pace_rest;
};

struct m68k_macos_vcpu {
	uint16_t sr;
	uint16_t pending;
	uint32_t vbr;
	uint32_t alt_sp;
	uint32_t n_ipl0;
	uint32_t n_aline, n_priv, n_irq, n_slow;
	uint32_t n_trap;
	uint32_t n_emulop;		/* patches/kernel/0071 */
	uint32_t emulop_entry;
};

#define M68K_MACOS_F_ALINE	0x1
#define M68K_MACOS_F_PRIV	0x2
#define M68K_MACOS_F_STATS	0x4
#define M68K_MACOS_F_CACHE	0x8
#define M68K_MACOS_F_FASTASM	0x10	/* patches/kernel/0070 */
#define M68K_MACOS_F_EMULOP	0x20	/* patches/kernel/0071 */
#define M68K_MACOS_F_KFLUSH	0x40	/* patches/kernel/0100 */
#define M68K_MACOS_F_FPUIDLE	0x80	/* patches/kernel/0238 */
#define M68K_MACOS_F_BMRANGE	0x100	/* patches/kernel/0239 */

#define SR_S	0x2000
#define SR_IPL	0x0700

/* ---- state shared with the "Mac" code below (globals: absolute addressing) */
struct m68k_macos_vcpu macos_vcpu __attribute__((aligned(4)));
uint32_t vectors[256] __attribute__((aligned(4)));
volatile uint32_t aline_count, irq_count, irq1_count, priv_count;
volatile uint32_t last_pc, last_fv, priv_pc, irq_seen_progress, progress;
volatile uint16_t last_sr, irq_fv, irq_sr;
volatile uint32_t stop_flag;
volatile uint32_t trap_count, trap_nr;
volatile uint32_t virq_intflags __attribute__((aligned(4)));
volatile uint32_t virq_wake __attribute__((aligned(4)));
volatile uint32_t irqv_count, irqv_target, irqv_bad_ipl, irqv_last_pc;
volatile uint32_t *volatile irqv_flagp = &virq_intflags;	/* the flags word irqv_handler clears */
volatile uint32_t spin_sp, spin_saved_sp;	/* spin_virq_sp: the A7 to spin on */
static uint8_t user_stack[4096] __attribute__((aligned(4)));

/* ---- "Mac code": handlers and test sequences, run with the personality on */
void mac_code_start(void), mac_code_end(void);
void aline_rts(void), aline_rte(void), aline_super(void);
void priv_handler(void), irq2_handler(void), irq1_handler(void);
void irq_probe(void), irqv_handler(void);
long spin_masked(void), spin_virq(void), spin_virq_sp(void);
long test_smode(void), test_irq(void), spin_until_stop(void);
long test_irq_pop(void), test_irq_move(void), push_sr_on(uint32_t sp), aline_on(uint32_t sp);
void aline_insn(void), smode_ori(void);
void trap_handler(void), after_trap0(void);
long do_trap0(void), do_trap5(void);
void emulop_entry(void), do_emulop(void), after_emulop(void), do_illegal(void);
void pop_sr_on(uint32_t sp), emulop_on(uint32_t sp), ori_sr_try(void), call_page(uint32_t pc);
void pop_sr_back(void), emulop_on_back(void), ori_sr_back(void), call_page_back(void);
uint32_t rte_on(uint32_t sp);
void rte_back(void);
uint32_t fsave_on(uint32_t sp), frestore_on(uint32_t sp);
void fsave_back(void), frestore_back(void);
volatile uint32_t page_saved_sp;
volatile uint32_t emulop_count, emulop_pc;
long kflush_call(uint32_t start, uint32_t len), kflush_lines(uint32_t addr);

__asm__(
"	.text\n"
"	.even\n"
"	.globl mac_code_start\n"
"mac_code_start:\n"

/* A-line handler returning with RTS, as a user-mode-friendly dispatcher
 * would: records the frame, skips the trap word, restores CCR. 1 kernel entry. */
"	.globl aline_rts\n"
"aline_rts:\n"
"	addql	#1,aline_count\n"
"	movew	%sp@,last_sr\n"
"	movel	%sp@(2),last_pc\n"
"	clrl	last_fv\n"
"	movew	%sp@(6),last_fv+2\n"
"	movel	%sp@(2),%sp@(4)\n"		/* PC over the format word */
"	addql	#2,%sp@(4)\n"			/* skip the A-line opcode   */
"	movew	%sp@,%ccr\n"			/* CCR from the frame (MOVE to CCR is user-mode) */
"	addql	#4,%sp\n"
"	rts\n"

/* A-line handler returning with RTE: 2 kernel entries per trap. */
"	.globl aline_rte\n"
"aline_rte:\n"
"	addql	#1,aline_count\n"
"	addql	#2,%sp@(2)\n"
"	rte\n"

/* A-line from virtual user mode: stay in supervisor mode, continue after it. */
"	.globl aline_super\n"
"aline_super:\n"
"	movel	%sp@(2),%a0\n"
"	addql	#8,%sp\n"
"	jmp	%a0@(2)\n"

/* Virtual privilege violation: record, skip the 4-byte instruction, RTE. */
"	.globl priv_handler\n"
"priv_handler:\n"
"	addql	#1,priv_count\n"
"	movel	%sp@(2),priv_pc\n"
"	addql	#4,%sp@(2)\n"
"	rte\n"

/* Level 2 autovector: deassert the line (level triggered), RTE. */
"	.globl irq2_handler\n"
"irq2_handler:\n"
"	addql	#1,irq_count\n"
"	movel	progress,irq_seen_progress\n"
"	bclr	#2,macos_vcpu+3\n"
"	rte\n"

/* Level 1 autovector, raised from SIGALRM. */
"	.globl irq1_handler\n"
"irq1_handler:\n"
"	addql	#1,irq1_count\n"
"	bclr	#1,macos_vcpu+3\n"
"	rte\n"

/* Level 1 autovector for the virq tests: as the Mac's handler, take the
 * flags and deassert the line; stop the spin after irqv_target. Records a
 * delivery whose stacked SR had the IPL above 0 (must never happen). */
"	.globl irqv_handler\n"
"irqv_handler:\n"
"	addql	#1,irqv_count\n"
"	movel	%sp@(2),irqv_last_pc\n"		/* where it was taken */
"	movel	%d0,%sp@-\n"
"	movew	%sp@(4),%d0\n"
"	andiw	#0x0700,%d0\n"
"	beqs	1f\n"
"	addql	#1,irqv_bad_ipl\n"
"1:	movel	%a0,%sp@-\n"
"	movel	irqv_flagp,%a0\n"
"	clrl	%a0@\n"
"	movel	%sp@+,%a0\n"
"	bclr	#1,macos_vcpu+3\n"
"	movel	irqv_count,%d0\n"
"	cmpl	irqv_target,%d0\n"
"	bcss	2f\n"
"	movel	#1,stop_flag\n"
"2:	movel	%sp@+,%d0\n"
"	rte\n"

/* The virq tests' spins: from IPL 7, spin at IPL 0 (spin_virq) or IPL 1
 * (spin_masked, which then drops to 0 once) until stop_flag, and go back
 * to IPL 7, so that no interrupt lands in the C code between tests. */
"	.globl spin_virq\n"
"spin_virq:\n"
"	movew	#0x2000,%sr\n"
"5:	tstl	stop_flag\n"
"	beqs	5b\n"
"	movew	#0x2700,%sr\n"
"	moveq	#0,%d0\n"
"	rts\n"
/* spin_virq on another A7 (spin_sp), which nothing in the loop touches */
"	.globl spin_virq_sp\n"
"spin_virq_sp:\n"
"	movel	%sp,spin_saved_sp\n"
"	movel	spin_sp,%sp\n"
"	movew	#0x2000,%sr\n"
"6:	tstl	stop_flag\n"
"	beqs	6b\n"
"	movew	#0x2700,%sr\n"
"	movel	spin_saved_sp,%sp\n"
"	moveq	#0,%d0\n"
"	rts\n"
"	.globl spin_masked\n"
"spin_masked:\n"
"	movew	#0x2100,%sr\n"
"4:	tstl	stop_flag\n"
"	beqs	4b\n"
"	movew	#0x2000,%sr\n"
"	movew	#0x2700,%sr\n"
"	moveq	#0,%d0\n"
"	rts\n"

/* Record the IRQ level and pre-interrupt SR, then deassert all lines. */
"	.globl irq_probe\n"
"irq_probe:\n"
"	movew	%sp@(6),irq_fv\n"
"	movew	%sp@,irq_sr\n"
"	clrw	macos_vcpu+2\n"
"	rte\n"

/* IRQ ordering: pending level 2 is set by the caller; IPL 7 -> 0 must take
 * it before the instruction after the ANDI. */
"	.globl test_irq\n"
"test_irq:\n"
"	clrl	progress\n"
"	oriw	#0x0700,%sr\n"
"	movel	#1,progress\n"
"	andiw	#0xf8ff,%sr\n"
"	movel	#2,progress\n"
"	moveq	#0,%d0\n"
"	rts\n"

/* Same with MOVE SR,-(SP) / ORI / MOVE (SP)+,SR (the ROM's critical
 * section): the IRQ must come right after the MOVE (SP)+,SR. */
"	.globl test_irq_pop\n"
"test_irq_pop:\n"
"	clrl	progress\n"
"	movew	%sr,%sp@-\n"
"	oriw	#0x0700,%sr\n"
"	movel	#1,progress\n"
"	movew	#0x2000,%sp@\n"	/* the caller runs at IPL 7: restore an IPL 0 SR */
"	movew	%sp@+,%sr\n"
"	movel	#2,progress\n"
"	moveq	#0,%d0\n"
"	rts\n"

/* MOVE #$2700,SR then MOVE #$2000,SR. */
"	.globl test_irq_move\n"
"test_irq_move:\n"
"	clrl	progress\n"
"	movew	#0x2700,%sr\n"
"	movel	#1,progress\n"
"	movew	#0x2000,%sr\n"
"	movel	#2,progress\n"
"	moveq	#0,%d0\n"
"	rts\n"

/* MOVE SR,-(SP) and an A-line trap with A7 = the argument (an unwritable
 * page): the kernel cannot push, so it must decline (SIGILL, no oops). The
 * SIGILL handler (on the altstack) moves the PC to the label after it. */
"	.globl push_sr_on\n"
"push_sr_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	movew	%sr,%sp@-\n"
"	.globl push_sr_back\n"
"push_sr_back:\n"
"	movel	%a1,%sp\n"
"	rts\n"
"	.globl aline_on\n"
"aline_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	.short	0xA9FF\n"
"	.globl aline_back\n"
"aline_back:\n"
"	movel	%a1,%sp\n"
"	rts\n"

/* Virtual user mode.  Caller sets vcpu.alt_sp = top of user_stack. */
"	.globl test_smode\n"
"test_smode:\n"
"	movel	%sp,%a1\n"
"	movew	#0x0000,%sr\n"			/* S=0: A7 <- alt_sp */
"	movel	%sp,%d1\n"
"	.globl smode_ori\n"
"smode_ori:\n"
"	oriw	#0x0700,%sr\n"			/* virtual privilege violation */
"	cmpl	%sp,%d1\n"
"	bnes	1f\n"
"	.short	0xA0FE\n"			/* A-line -> aline_super, S=1 */
"	cmpl	%sp,%a1\n"
"	bnes	2f\n"
"	moveq	#0,%d0\n"
"	rts\n"
"1:	moveq	#1,%d0\n"
"	movel	%a1,%sp\n"
"	rts\n"
"2:	moveq	#2,%d0\n"
"	movel	%a1,%sp\n"
"	rts\n"

/* Spin in "Mac code" with IPL 0 until SIGALRM-delivered IRQs set stop_flag. */
"	.globl spin_until_stop\n"
"spin_until_stop:\n"
"	andiw	#0xf8ff,%sr\n"
"3:	tstl	stop_flag\n"
"	beqs	3b\n"
"	moveq	#0,%d0\n"
"	rts\n"

/* TRAP #n handler: record the frame, RTE (emulated by the kernel). */
"	.globl trap_handler\n"
"trap_handler:\n"
"	addql	#1,trap_count\n"
"	movel	%sp@(2),last_pc\n"
"	clrl	last_fv\n"
"	movew	%sp@(6),last_fv+2\n"
"	rte\n"

/* TRAP #0 with d0 = SYS_getpid: returns d0 (getpid's result if it was a
 * system call, SYS_getpid if it went to the guest vector). */
"	.globl do_trap0\n"
"do_trap0:\n"
"	movel	trap_nr,%d0\n"
"	trap	#0\n"
"	.globl after_trap0\n"
"after_trap0:\n"
"	rts\n"

"	.globl do_trap5\n"
"do_trap5:\n"
"	movel	trap_nr,%d0\n"
"	trap	#5\n"
"	rts\n"

/* EMUL_OP entry (F_EMULOP): (sp) = address of the $71xx; continue after it. */
"	.globl emulop_entry\n"
"emulop_entry:\n"
"	addql	#1,emulop_count\n"
"	movel	%sp@,emulop_pc\n"
"	addql	#2,%sp@\n"
"	rts\n"
"	.globl do_emulop\n"
"do_emulop:\n"
"	.short	0x7123\n"
"	.globl after_emulop\n"
"after_emulop:\n"
"	rts\n"
/* BlockMove's tail as patched by Basilisk: A0 start, A1 length, $7130.
 * F_KFLUSH: the kernel pushes the whole cache (0239; with F_BMRANGE just
 * the range) and continues after it; returns 1 + 5 (D0 kept, A0 and A1
 * kept). */
"	.globl kflush_call\n"
"kflush_call:\n"
"	movel	%sp@(4),%a0\n"
"	movel	%sp@(8),%a1\n"
"	moveq	#1,%d0\n"
"	.short	0x7130\n"
"	cmpl	%sp@(4),%a0\n"
"	jne	1f\n"
"	cmpl	%sp@(8),%a1\n"
"	jne	1f\n"
"	addql	#5,%d0\n"
"1:	rts\n"
/* Line and page pushes through every address register: CPUSHL BC,(A0)..(A6),
 * (A7); CPUSHP BC,(A0),(A6); CINVL DC,(A0),(A3).  12 privilege traps.
 * Returns A0 + ... + A6, which must be 7 * addr. */
"	.globl kflush_lines\n"
"kflush_lines:\n"
"	moveml	%a2-%a6,%sp@-\n"
"	movel	%sp@(24),%a0\n"
"	movel	%a0,%a1\n"
"	movel	%a0,%a2\n"
"	movel	%a0,%a3\n"
"	movel	%a0,%a4\n"
"	movel	%a0,%a5\n"
"	movel	%a0,%a6\n"
"	.short	0xf4e8,0xf4e9,0xf4ea,0xf4eb,0xf4ec,0xf4ed,0xf4ee,0xf4ef\n"
"	.short	0xf4f0,0xf4f6,0xf448,0xf44b\n"
"	movel	%a0,%d0\n"
"	addl	%a1,%d0\n"
"	addl	%a2,%d0\n"
"	addl	%a3,%d0\n"
"	addl	%a4,%d0\n"
"	addl	%a5,%d0\n"
"	addl	%a6,%d0\n"
"	moveml	%sp@+,%a2-%a6\n"
"	rts\n"
"	.globl do_illegal\n"
"do_illegal:\n"
"	.short	0x4afc\n"
"	rts\n"

/* Fault tests (fault_tests()): the same instructions with A7 = the argument.
 * The SIGILL/SIGSEGV handler moves the PC to the *_back label. */
"	.globl pop_sr_on\n"
"pop_sr_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	movew	%sp@+,%sr\n"
"	.globl pop_sr_back\n"
"pop_sr_back:\n"
"	movel	%a1,%sp\n"
"	rts\n"
"	.globl rte_on\n"
"rte_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	rte\n"
"	.globl rte_back\n"
"rte_back:\n"
"	movel	%sp,%d0\n"
"	movel	%a1,%sp\n"
"	rts\n"
"	.globl emulop_on\n"
"emulop_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	.short	0x7123\n"
"	.globl emulop_on_back\n"
"emulop_on_back:\n"
"	movel	%a1,%sp\n"
"	rts\n"
"	.globl ori_sr_try\n"
"ori_sr_try:\n"
"	oriw	#0x0700,%sr\n"
"	.globl ori_sr_back\n"
"ori_sr_back:\n"
"	rts\n"
/* Run code at the argument (an instruction at the end of a page); the
 * SIGSEGV on the next page's fetch continues at call_page_back. */
"	.globl call_page\n"
"call_page:\n"
"	movel	%sp@(4),%a0\n"
"	movel	%sp,page_saved_sp\n"
"	jsr	%a0@\n"
"	.globl call_page_back\n"
"call_page_back:\n"
"	movel	page_saved_sp,%sp\n"
"	rts\n"
/* FSAVE -(SP) / FRESTORE (SP)+ with A7 = the argument; returns A7 after
 * it.  A SIGILL (declined) continues at the *_back label with A7 as the
 * kernel left it. */
"	.globl fsave_on\n"
"fsave_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	.short	0xf327\n"
"	.globl fsave_back\n"
"fsave_back:\n"
"	movel	%sp,%d0\n"
"	movel	%a1,%sp\n"
"	rts\n"
"	.globl frestore_on\n"
"frestore_on:\n"
"	movel	%sp,%a1\n"
"	movel	%sp@(4),%sp\n"
"	.short	0xf35f\n"
"	.globl frestore_back\n"
"frestore_back:\n"
"	movel	%sp,%d0\n"
"	movel	%a1,%sp\n"
"	rts\n"

"	.globl aline_insn\n"
"aline_insn:\n"
"	.short	0xA9FF\n"
"	rts\n"

"	.globl mac_code_end\n"
"mac_code_end:\n"
"	rts\n"

/* aline_sigloop(n): n A-lines in a tight loop with known values in d0-d6
 * and a0-a5; returns 0 if they are all still there afterwards.  The
 * vbr[10] handler aline_sig_h changes no register: it skips the trap
 * word and returns with the frame's CCR. */
"	.globl aline_sigloop, aline_sigword, aline_sigloop_out\n"
"	.globl aline_sig_h, aline_sig_h_end\n"
"aline_sigloop:\n"
"	movel	%sp@(4),%d0\n"
"	moveml	%d2-%d7/%a2-%a5,%sp@-\n"
"	movel	%d0,%d7\n"
"	movel	#0x10000001,%d0\n"
"	movel	#0x11000011,%d1\n"
"	movel	#0x12000012,%d2\n"
"	movel	#0x13000013,%d3\n"
"	movel	#0x14000014,%d4\n"
"	movel	#0x15000015,%d5\n"
"	movel	#0x16000016,%d6\n"
"	movel	#0x20000002,%a0\n"
"	movel	#0x21000021,%a1\n"
"	movel	#0x22000022,%a2\n"
"	movel	#0x23000023,%a3\n"
"	movel	#0x24000024,%a4\n"
"	movel	#0x25000025,%a5\n"
"aline_sigword:\n"
"	.short	0xA9FF\n"
"	subql	#1,%d7\n"
"	jne	aline_sigword\n"
"aline_sigloop_out:\n"
"	moveq	#1,%d7\n"
"	cmpil	#0x10000001,%d0\n"
"	jne	1f\n"
"	cmpil	#0x11000011,%d1\n"
"	jne	1f\n"
"	cmpil	#0x12000012,%d2\n"
"	jne	1f\n"
"	cmpil	#0x13000013,%d3\n"
"	jne	1f\n"
"	cmpil	#0x14000014,%d4\n"
"	jne	1f\n"
"	cmpil	#0x15000015,%d5\n"
"	jne	1f\n"
"	cmpil	#0x16000016,%d6\n"
"	jne	1f\n"
"	cmpal	#0x20000002,%a0\n"
"	jne	1f\n"
"	cmpal	#0x21000021,%a1\n"
"	jne	1f\n"
"	cmpal	#0x22000022,%a2\n"
"	jne	1f\n"
"	cmpal	#0x23000023,%a3\n"
"	jne	1f\n"
"	cmpal	#0x24000024,%a4\n"
"	jne	1f\n"
"	cmpal	#0x25000025,%a5\n"
"	jne	1f\n"
"	moveq	#0,%d7\n"
"1:	movel	%d7,%d0\n"
"	moveml	%sp@+,%d2-%d7/%a2-%a5\n"
"	rts\n"
"aline_sig_h:\n"
"	addql	#2,%sp@(2)\n"			/* past the trap word */
"	movew	%sp@+,%ccr\n"
"	rtd	#2\n"				/* drop the format word */
"aline_sig_h_end:\n"
);
long aline_sigloop(long n);
void aline_sigword(void), aline_sigloop_out(void), aline_sig_h(void), aline_sig_h_end(void);

/* ---------------------------------------------------------------- helpers */
static int failures;

static void check(int ok, const char *what)
{
	printf("  %-52s %s\n", what, ok ? "ok" : "FAIL");
	if (!ok)
		failures++;
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static long macos_prctl(long op, unsigned long a3, unsigned long a4)
{
	return prctl(PR_M68K_MACOS, op, a3, a4, 0);
}

/* ---- slow path: SIGILL handler as in trapbench */
static volatile unsigned long slow_atraps, slow_sr_ops, unexpected_sigill;
static volatile unsigned long trap_sigills;
static unsigned expected_slow;		/* deliberate fallbacks (n_slow) */
static volatile int expect_trap_sigill;
static volatile uint16_t slow_virt_sr = 0x2000;
static volatile int slow_mode;	/* read by on_sigill */
static int asm_mode, emulop_bench;
static unsigned long base_flags = M68K_MACOS_F_ALINE | M68K_MACOS_F_PRIV | M68K_MACOS_F_STATS;
static volatile uint32_t fault_resume;	/* SIGILL on a bad stack: continue here */
static volatile unsigned long fault_sigills;
static volatile uint32_t fault_sp;		/* A7 at the deliberate SIGILL */
static volatile int fault_si_code;		/* and its si_code */
static volatile uint32_t segv_resume;	/* SIGSEGV expected: continue here */
static volatile unsigned long segv_count;
static volatile uint32_t segv_pc, segv_sp, segv_addr;
extern void push_sr_back(void), aline_back(void);

static void on_sigill(int sig, siginfo_t *si, void *uc_)
{
	ucontext_t *uc = uc_;
	greg_t *g = uc->uc_mcontext.gregs;
	uint16_t *pc = (uint16_t *)g[R_PC];
	uint16_t op = pc[0];

	(void)sig;
	if (fault_resume) {		/* deliberate: the guest stack is unwritable */
		fault_sigills++;
		fault_sp = g[R_SP];
		fault_si_code = si->si_code;
		g[R_PC] = fault_resume;
		fault_resume = 0;
		return;
	}
	if (expect_trap_sigill) {	/* TRAP: the PC is already past it */
		trap_sigills++;
		return;
	}
	if (slow_mode) {
		if ((op & 0xF000) == 0xA000 || (op & 0xFF00) == 0x7100) {
			slow_atraps++;		/* A-line, or an EMUL_OP for the bench */
			g[R_PC] += 2;
			return;
		}
		switch (op) {
		case 0x007C: slow_virt_sr |= pc[1]; slow_sr_ops++; g[R_PC] += 4; return;
		case 0x027C: slow_virt_sr &= pc[1]; slow_sr_ops++; g[R_PC] += 4; return;
		case 0x46FC: slow_virt_sr = pc[1]; slow_sr_ops++; g[R_PC] += 4; return;
		case 0x40E7:		/* MOVE SR,-(SP) */
			g[R_SP] -= 2;
			*(uint16_t *)g[R_SP] = (slow_virt_sr & 0xFF00) | (g[R_PS] & 0x1F);
			slow_sr_ops++; g[R_PC] += 2; return;
		case 0x46DF:		/* MOVE (SP)+,SR */
			slow_virt_sr = *(uint16_t *)g[R_SP] & 0xFF00;
			g[R_PS] = (g[R_PS] & 0xFF00) | (*(uint16_t *)g[R_SP] & 0x1F);
			g[R_SP] += 2;
			slow_sr_ops++; g[R_PC] += 2; return;
		}
	}
	/* With the personality on, any SIGILL means the fast path declined. */
	fprintf(stderr, "personality_test: SIGILL at %p op=%04x\n", (void *)pc, op);
	unexpected_sigill++;
	g[R_PC] += ((op & 0xF000) == 0xA000) ? 2 : 4;	/* best effort */
}

static void on_sigsegv(int sig, siginfo_t *si, void *uc_)
{
	ucontext_t *uc = uc_;
	greg_t *g = uc->uc_mcontext.gregs;

	if (!segv_resume) {
		fprintf(stderr, "personality_test: SIGSEGV at %08x, address %p\n",
			(unsigned)g[R_PC], si->si_addr);
		signal(sig, SIG_DFL);
		return;			/* faults again, now fatal */
	}
	segv_count++;
	segv_pc = g[R_PC];
	segv_sp = g[R_SP];
	segv_addr = (uint32_t)si->si_addr;
	g[R_PC] = segv_resume;
	segv_resume = 0;
}

/*
 * Userspace half of virtual interrupts: a host signal handler raising a
 * virtual IRQ.  It sets the pending bit; if the interrupted code is Mac
 * code and the virtual IPL allows it, it delivers the interrupt itself by
 * editing the ucontext (same frame as the kernel builds).  Otherwise the
 * kernel delivers it at the next fast-path trap that lowers the IPL.
 *
 * The handler MUST run on a sigaltstack (SA_ONSTACK).  On the interrupted
 * stack, the kernel's rt_sigframe ends 0 or 4 bytes below the interrupted
 * A7 (get_sigframe(): (usp - 684) & -8), so the 8-byte frame written at
 * A7-8 below would overwrite uc_sigmask, and rt_sigreturn would install
 * SR/PC/vector bits as the blocked-signal mask.
 */
static uint8_t virq_sigstack[16384] __attribute__((aligned(8)));

static void raise_virq(ucontext_t *uc, int level)
{
	greg_t *g = uc->uc_mcontext.gregs;
	struct m68k_macos_vcpu *v = &macos_vcpu;
	uint32_t pc = g[R_PC], sp;
	uint16_t sr;

	v->pending |= 1u << level;
	if (pc < (uint32_t)mac_code_start || pc >= (uint32_t)mac_code_end)
		return;
	if (((v->sr & SR_IPL) >> 8) >= level)
		return;
	sr = (v->sr & 0xF700) | (g[R_PS] & 0x1F);
	sp = g[R_SP];
	if (!(v->sr & SR_S)) {			/* to the supervisor stack */
		uint32_t t = v->alt_sp;
		v->alt_sp = sp;
		sp = t;
	}
	sp -= 8;
	*(uint16_t *)sp = sr;
	*(uint32_t *)(sp + 2) = pc;
	*(uint16_t *)(sp + 6) = (24 + level) * 4;
	g[R_SP] = sp;
	g[R_PC] = vectors[24 + level];
	v->sr = (v->sr & ~SR_IPL) | SR_S | (level << 8);
}

static volatile int alarm_ticks;

static void on_sigalrm(int sig, siginfo_t *si, void *uc_)
{
	(void)sig; (void)si;
	raise_virq(uc_, 1);
	if (++alarm_ticks >= 5)
		stop_flag = 1;
}


/*
 * PR_M68K_MACOS_VIRQ (patches/kernel/0150).  virq_handler is the reference:
 * the same rules as macbox's sigirq_handler (tick post, then the level-1
 * frame at IPL 0 with A7 below the limit).  The kernel must either do
 * exactly that without calling it, or leave the signal to it.
 */
static struct m68k_macos_virq virq_blk __attribute__((aligned(4)));
static volatile unsigned long virq_handler_calls, virq_handler_stop;
static volatile unsigned long virq_handler_irqs;
static volatile uint32_t virq_snap_nvirq;	/* n_virq when the handler stopped a spin */
static volatile int virq_handler_count_only;	/* count the call, change nothing */

static void virq_handler(int sig, siginfo_t *si, void *uc_)
{
	ucontext_t *uc = uc_;
	greg_t *g = uc->uc_mcontext.gregs;
	struct m68k_macos_vcpu *v = &macos_vcpu;
	uint32_t sp;

	(void)sig;
	virq_handler_calls++;
	if (virq_handler_stop && virq_handler_calls >= virq_handler_stop) {
		virq_snap_nvirq = virq_blk.n_virq;
		stop_flag = 1;
	}
	if (virq_handler_count_only)
		return;
	if (si->si_code == SI_TIMER) {
		uint32_t n = 1 + (si->si_overrun > 0 ? si->si_overrun : 0), d = 0;

		if (n > virq_blk.max_periods) {
			d = n - virq_blk.max_periods;
			n = virq_blk.max_periods;
		}
		if (virq_blk.pace_period && virq_blk.pace_interval != virq_blk.pace_period) {
			uint32_t i, k = 0;

			for (i = 0; i < n; i++) {
				virq_blk.pace_rest += virq_blk.pace_interval;
				while (virq_blk.pace_rest >= virq_blk.pace_period) {
					virq_blk.pace_rest -= virq_blk.pace_period;
					k++;
				}
			}
			n = k;
		}
		virq_blk.signals++;
		virq_blk.overruns += n - 1;
		virq_blk.dropped += d;
		virq_blk.heartbeat += n;
		virq_blk.periods += n;
		__atomic_or_fetch(&virq_intflags, virq_blk.timer_bits, __ATOMIC_RELAXED);
		v->pending = 1 << 1;
		if (virq_wake)
			virq_wake = 0;
	}
	if ((v->sr & SR_IPL) || !*irqv_flagp)
		return;
	if ((uint32_t)g[R_SP] >= virq_blk.stack_limit)
		return;
	sp = g[R_SP] - 8;
	*(uint16_t *)sp = (g[R_PS] & 0xff) | v->sr;
	*(uint32_t *)(sp + 2) = g[R_PC];
	*(uint16_t *)(sp + 6) = 0x64;
	g[R_SP] = sp;
	v->sr |= 0x2100;
	g[R_PC] = vectors[25];
	virq_handler_irqs++;
}

static int virq_register(uint32_t limit)
{
	virq_blk.intflags = (uint32_t)&virq_intflags;
	virq_blk.timer_bits = 1;
	virq_blk.wake = (uint32_t)&virq_wake;
	virq_blk.stack_limit = limit;
	virq_blk.max_periods = 60;
	return macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == 0 ? 0 : -1;
}

static void virq_tests(void)
{
	struct m68k_macos_vcpu *v = &macos_vcpu;
	struct sigaction sa;
	struct sigevent sev;
	struct itimerspec its;
	timer_t tm;
	double t0, dt;
	uint32_t p0, n0, f0, h0, i0 = 0;
	stack_t ss;
	uint32_t below_stack = (uint32_t)&sa - 65536;

	printf("virtual interrupts without a signal (PR_M68K_MACOS_VIRQ)\n");
	if (macos_prctl(PR_M68K_MACOS_VIRQ, 0, 0) != 0) {
		printf("  (PR_M68K_MACOS_VIRQ refused: %s; kernel without 0150, skipped)\n", strerror(errno));
		return;
	}
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk + 2, SIGUSR1) == -1 &&
	      errno == EINVAL, "VIRQ rejects a misaligned block");
	virq_blk.intflags = (uint32_t)&virq_intflags + 2;
	virq_blk.max_periods = 60;
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == -1 &&
	      errno == EINVAL, "VIRQ rejects a misaligned flags word");
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGKILL) == -1 &&
	      errno == EINVAL, "VIRQ rejects SIGKILL");
	virq_blk.intflags = (uint32_t)&virq_intflags;
	virq_blk.pace_period = 1000;
	virq_blk.pace_interval = 999;
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == -1 &&
	      errno == EINVAL, "VIRQ rejects a pacing interval below the period");
	virq_blk.pace_interval = 17000;
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == -1 &&
	      errno == EINVAL, "VIRQ rejects a pacing interval over 16 periods");
	virq_blk.pace_period = 0;
	virq_blk.pace_interval = 1500;
	check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == -1 &&
	      errno == EINVAL, "VIRQ rejects a pacing interval without a period");
	virq_blk.pace_interval = 0;

	memset(&ss, 0, sizeof ss);
	ss.ss_sp = virq_sigstack;
	ss.ss_size = sizeof virq_sigstack;
	sigaltstack(&ss, NULL);
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = virq_handler;
	sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
	sigaction(SIGUSR1, &sa, NULL);
	memset(&sev, 0, sizeof sev);
	sev.sigev_notify = SIGEV_SIGNAL;
	sev.sigev_signo = SIGUSR1;
	if (timer_create(CLOCK_MONOTONIC, &sev, &tm) != 0) {
		check(0, "timer_create for the 60 Hz tick");
		return;
	}
	its.it_interval.tv_sec = 0;
	its.it_interval.tv_nsec = 16625000;	/* macbox's TICK_PERIOD_NS */
	its.it_value = its.it_interval;
	vectors[25] = (uint32_t)irqv_handler;
	v->sr = 0x2000;
	v->pending = 0;

	/* 1. a busy loop at IPL 0 gets 60 periods a second, all from the kernel */
	v->sr = 0x2700;		/* C code between the spins: masked */
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ (A7 limit: everything)");
	virq_intflags = 0;
	irqv_count = irqv_bad_ipl = 0;
	irqv_target = 60;
	virq_wake = 5;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = virq_handler_stop = 0;
	p0 = virq_blk.periods;
	n0 = virq_blk.n_virq;
	f0 = virq_blk.n_fallback;
	t0 = now();
	timer_settime(tm, 0, &its, NULL);
	spin_virq();
	dt = now() - t0;
	{
		uint32_t periods = virq_blk.periods - p0;
		double rate = periods / dt;

		printf("  %u interrupts, %u periods in %.3f s = %.1f/s; kernel %u, handler %lu (%lu frames)\n",
		       irqv_count, periods, dt, rate, virq_blk.n_virq - n0,
		       virq_handler_calls, virq_handler_irqs);
		check(rate > 57.0 && rate < 63.0, "busy loop: 60 periods/s (57-63)");
		check(virq_blk.n_virq - n0 + 2 >= irqv_count && virq_handler_irqs <= 2,
		      "the kernel took the interrupts, not the handler");
		check(virq_blk.n_fallback - f0 == virq_handler_calls, "n_fallback = handler calls");
		check(virq_blk.signals + virq_blk.overruns == virq_blk.heartbeat &&
		      virq_blk.heartbeat == virq_blk.periods, "period counters agree");
		check(irqv_bad_ipl == 0, "frames only at IPL 0");
	}

	/* the wake word was cleared by a timer signal */
	check(virq_wake == 0, "busy loop: the wake word cleared");

	/* 2. at IPL 1 none arrive: every signal goes to the handler, which only
	 * posts; the kernel then takes the pending level 1 at the IPL drop */
	irqv_count = irqv_bad_ipl = 0;
	irqv_target = 1000000;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	virq_handler_stop = 12;
	n0 = virq_blk.n_virq;
	virq_snap_nvirq = ~0u;
	spin_masked();
	printf("  IPL 1: handler %lu, kernel %u, interrupts at the drop %u\n",
	       virq_handler_calls, virq_snap_nvirq - n0, irqv_count);
	check(virq_snap_nvirq == n0 && virq_handler_irqs == 0,
	      "IPL 1: no frame; every signal left to the handler");
	check(irqv_count >= 1 && irqv_count <= 2 && irqv_bad_ipl == 0,
	      "IPL 1 -> 0: the posted interrupt is taken at the drop");

	/* 3. A7 outside "Mac RAM": every signal goes to the handler */
	check(virq_register(below_stack) == 0, "PR_M68K_MACOS_VIRQ (A7 limit below the stack)");
	irqv_count = 0;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	virq_handler_stop = 12;
	n0 = virq_blk.n_virq;
	f0 = virq_blk.n_fallback;
	h0 = virq_blk.heartbeat;
	spin_virq();
	check(virq_blk.n_virq == n0 && virq_handler_irqs == 0 && irqv_count <= 1,
	      "A7 outside the limit: no frame from either path");
	check(virq_blk.n_fallback - f0 == virq_handler_calls && virq_blk.heartbeat - h0 >= 12,
	      "A7 outside the limit: the handler counted every tick");

	/* 4. a system call in progress: the handler, as before (EINTR rules) */
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ again");
	virq_handler_calls = virq_handler_irqs = 0;
	virq_handler_stop = 0;
	n0 = virq_blk.n_virq;
	{
		struct timespec until;

		/* To an absolute time, as in test 4 of the tick timer below: a
		 * relative sleep restarted with the remainder after each tick's
		 * signal gains a jiffy each time on a 60 Hz kernel, and with a
		 * signal every tick it never ends (seen on a IIcx). */
		clock_gettime(CLOCK_MONOTONIC, &until);
		until.tv_nsec += 100000000;
		if (until.tv_nsec >= 1000000000) {
			until.tv_nsec -= 1000000000;
			until.tv_sec++;
		}
		virq_wake = 3;
		v->sr = 0x2000;		/* IPL 0: only the system call rule applies */
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR)
			;
		v->sr = 0x2700;
	}
	/* (on a loaded machine a signal can land in the few instructions
	 * between two nanosleep calls, at IPL 0: that one the kernel takes) */
	check(virq_handler_calls >= 3 && virq_blk.n_virq - n0 <= virq_handler_calls / 3,
	      "signals during nanosleep go to the handler");
	check(virq_wake == 0, "nanosleep: the handler cleared the wake word");

	/* 4b. inhibit: every signal to the handler, read on each signal */
	virq_blk.inhibit = 1;
	irqv_count = 0;
	irqv_target = 1000000;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	virq_handler_stop = 12;
	n0 = virq_blk.n_virq;
	f0 = virq_blk.n_fallback;
	spin_virq();
	virq_blk.inhibit = 0;
	check(virq_blk.n_virq == n0 && virq_blk.n_fallback - f0 == virq_handler_calls &&
	      virq_handler_irqs + 1 >= irqv_count,
	      "inhibit: the handler takes every signal");

	/* 4c. the frame cannot be written (A7 in a PROT_NONE page below the
	 * limit): the kernel commits nothing and leaves the signal to the
	 * handler, which here only counts it */
	{
		uint8_t *pg = mmap(NULL, 4096, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

		if (pg == MAP_FAILED) {
			check(0, "mmap a PROT_NONE page");
		} else {
			uint32_t pend0, per0, sr0, flags0, per1, nv1, fb1;
			unsigned long handler_calls0;

			/* count-only before the clears and until every value is
			 * taken: once it is off, the next signal (one comes
			 * during the printf below on a 68030, where a line to
			 * a terminal takes longer than a tick) raises the flags
			 * and counts a period, as it should */
			virq_handler_count_only = 1;
			virq_intflags = 0;
			v->pending = 0;
			spin_sp = (uint32_t)pg + 2048;
			irqv_count = 0;
			stop_flag = 0;
			virq_handler_calls = virq_handler_irqs = 0;
			virq_handler_stop = 12;
			n0 = virq_blk.n_virq;
			f0 = virq_blk.n_fallback;
			per0 = virq_blk.periods;
			spin_virq_sp();
			pend0 = v->pending;
			sr0 = v->sr;
			flags0 = virq_intflags;
			per1 = virq_blk.periods;
			nv1 = virq_blk.n_virq;
			fb1 = virq_blk.n_fallback;
			handler_calls0 = virq_handler_calls;
			virq_handler_count_only = 0;
			printf("  frame fault: handler %lu, kernel %u, fallback %u, periods %u; flags %x pending %x vSR %04x\n",
			       handler_calls0, nv1 - n0, fb1 - f0, per1 - per0, flags0, pend0, sr0);
			check(nv1 == n0 && fb1 - f0 == handler_calls0 && irqv_count == 0,
			      "frame fault: no frame; every signal left to the handler");
			check(per1 == per0 && flags0 == 0 && pend0 == 0 &&
			      (sr0 & SR_IPL) == 0x0700,
			      "frame fault: nothing committed (counters, flags, pending)");
			munmap(pg, 4096);
		}
	}

	/* 4d. another thread's interrupt (not a timer signal; here a child
	 * process ORs a bit into a shared flags word and sends SIGUSR1, as
	 * macbox's input and Time Manager threads tgkill SIG_IRQ): the kernel
	 * pushes the frame and counts no period */
	memset(&its, 0, sizeof its);
	timer_settime(tm, 0, &its, NULL);
	{
		volatile uint32_t *sh = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
					     MAP_SHARED | MAP_ANONYMOUS, -1, 0);
		pid_t kid;

		if (sh == MAP_FAILED) {
			check(0, "mmap a shared flags word");
		} else {
			uint32_t per0 = virq_blk.periods, s0 = virq_blk.signals;
			uint32_t old_flags = virq_blk.intflags;

			*sh = 0;
			virq_blk.intflags = (uint32_t)sh;
			check(macos_prctl(PR_M68K_MACOS_VIRQ, (unsigned long)&virq_blk, SIGUSR1) == 0,
			      "PR_M68K_MACOS_VIRQ (shared flags word)");
			irqv_flagp = sh;
			irqv_count = irqv_bad_ipl = 0;
			irqv_target = 10;
			stop_flag = 0;
			virq_handler_calls = virq_handler_irqs = 0;
			virq_handler_stop = 40;		/* failsafe */
			n0 = virq_blk.n_virq;
			kid = fork();
			if (kid == 0) {
				pid_t pp = getppid();
				int i;

				for (i = 0; i < 60; i++) {
					usleep(20000);
					__atomic_or_fetch(sh, 2, __ATOMIC_RELAXED);
					kill(pp, SIGUSR1);
				}
				_exit(0);
			}
			spin_virq();
			if (kid > 0) {
				kill(kid, SIGKILL);
				waitpid(kid, NULL, 0);
			}
			printf("  other thread: %u interrupts; kernel %u, handler %lu (%lu frames)\n",
			       irqv_count, virq_blk.n_virq - n0, virq_handler_calls, virq_handler_irqs);
			check(irqv_count >= 10 && virq_blk.n_virq - n0 + 2 >= irqv_count &&
			      irqv_bad_ipl == 0,
			      "other thread: the kernel delivers the interrupt");
			check(virq_blk.periods == per0 && virq_blk.signals == s0,
			      "other thread: no timer period counted");
			irqv_flagp = &virq_intflags;
			virq_blk.intflags = old_flags;
			munmap((void *)sh, 4096);
		}
	}
	its.it_interval.tv_sec = 0;
	its.it_interval.tv_nsec = 16625000;
	its.it_value = its.it_interval;
	timer_settime(tm, 0, &its, NULL);

	/* 4e. pacing (a 60 Hz kernel's 16.667 ms expiries, here 1.5 periods
	 * each): both paths pace with the shared remainder, so the periods
	 * are 1.5 times the expiries, to within the remainder */
	virq_blk.pace_period = 1000;
	virq_blk.pace_interval = 1500;
	virq_blk.pace_rest = 0;
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ (pacing 1.5 periods an expiry)");
	{
		uint32_t s0, per0;
		uint32_t exp, per, hb, sig, nv, rest, bad;
		unsigned long calls;
		sigset_t usr1, old;

		/* the counters' starting values with the signal held, so
		 * that no interrupt falls between two of them */
		sigemptyset(&usr1);
		sigaddset(&usr1, SIGUSR1);
		sigprocmask(SIG_BLOCK, &usr1, &old);
		irqv_count = irqv_bad_ipl = 0;
		irqv_target = 30;
		stop_flag = 0;
		virq_handler_calls = virq_handler_irqs = virq_handler_stop = 0;
		s0 = virq_blk.signals;
		per0 = virq_blk.periods;
		n0 = virq_blk.n_virq;
		h0 = virq_blk.heartbeat;
		sigprocmask(SIG_SETMASK, &old, NULL);
		spin_virq();
		v->sr = 0x2700;
		/* expiries = signals + the expiries their overruns stood for;
		 * overruns counts periods - 1 after pacing, so count from the
		 * periods instead: 2 * periods + rest/500 == 3 * expiries */
		/* every value at once, with the signal held, and before the
		 * printf: a signal during it (a line to a terminal takes
		 * longer than a tick on a 68030) counts more periods */
		sigprocmask(SIG_BLOCK, &usr1, &old);
		per = virq_blk.periods - per0;
		hb = virq_blk.heartbeat - h0;
		sig = virq_blk.signals - s0;
		nv = virq_blk.n_virq - n0;
		rest = virq_blk.pace_rest;
		calls = virq_handler_calls;
		bad = irqv_bad_ipl;
		sigprocmask(SIG_SETMASK, &old, NULL);
		exp = (2 * per + rest / 500) / 3;
		printf("  pacing: %u signals, %u periods, rest %u; kernel %u, handler %lu\n",
		       sig, per, rest, nv, calls);
		check(nv > 20, "pacing: the kernel took the interrupts");
		check(rest < 1000 && 2 * per + rest / 500 == 3 * exp && exp >= sig && per > sig,
		      "pacing: 1.5 periods an expiry, remainder kept");
		check(hb == per && bad == 0,
		      "pacing: heartbeat follows the periods; frames only at IPL 0");
	}
	virq_blk.pace_period = virq_blk.pace_interval = virq_blk.pace_rest = 0;

	/* 5. off: everything on the handler again */
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ (back to the flags global)");
	check(macos_prctl(PR_M68K_MACOS_VIRQ, 0, 0) == 0, "PR_M68K_MACOS_VIRQ 0 turns it off");
	irqv_count = 0;
	irqv_target = 10;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = virq_handler_stop = 0;
	n0 = virq_blk.n_virq;
	f0 = virq_blk.n_fallback;
	spin_virq();
	check(virq_blk.n_virq == n0 && virq_blk.n_fallback == f0 && virq_handler_irqs + 1 >= irqv_count,
	      "off: the handler delivers the interrupts");
	(void)i0;

	memset(&its, 0, sizeof its);
	timer_settime(tm, 0, &its, NULL);
	timer_delete(tm);
	signal(SIGUSR1, SIG_IGN);
	virq_intflags = 0;
	v->pending = 0;
	v->sr = 0x2000;
}

/*
 * PR_M68K_MACOS_TICK (patches/kernel/0151): the kernel's tick is the timer.
 * No POSIX timer here: every expiry comes from the tick, without a signal
 * where it finds this thread in user mode, by SIGUSR1 (to virq_handler,
 * the reference) everywhere else.
 */
static struct m68k_macos_tick tick_blk __attribute__((aligned(4)));

static void tick_stop_alarm(int sig)
{
	(void)sig;
	stop_flag = 1;
}

/* stop_flag after ms, from SIGALRM on the signal stack */
static void tick_stop_after(int ms)
{
	struct itimerval it;

	memset(&it, 0, sizeof it);
	it.it_value.tv_usec = ms * 1000;
	stop_flag = 0;
	setitimer(ITIMER_REAL, &it, NULL);
}

static void tick_tests(void)
{
	struct m68k_macos_vcpu *v = &macos_vcpu;
	const uint32_t period = 16625000;	/* macbox's TICK_PERIOD_NS */
	uint32_t interval = period, below_stack = (uint32_t)&v - 65536;
	uint32_t p0, n0, f0, c0, s0;
	struct sigaction sa;
	struct timespec res;
	sigset_t set;
	double t0, dt;
	stack_t ss;
	pid_t kid;
	int st;

	printf("the 60 Hz interrupt paced by the kernel's tick (PR_M68K_MACOS_TICK)\n");
	if (macos_prctl(PR_M68K_MACOS_VIRQ, 0, 0) != 0) {
		printf("  (kernel without 0150, skipped)\n");
		return;
	}
	check(macos_prctl(PR_M68K_MACOS_TICK, interval, 0) == -1 && errno == EINVAL,
	      "TICK needs PR_M68K_MACOS_VIRQ first");
	if (clock_getres(CLOCK_MONOTONIC, &res) == 0 && !res.tv_sec &&
	    (uint32_t)res.tv_nsec > period)
		interval = res.tv_nsec;	/* a 60 Hz kernel, as tick_signal_start */
	memset(&virq_blk, 0, sizeof virq_blk);
	if (interval != period) {
		virq_blk.pace_period = period;
		virq_blk.pace_interval = interval;
	}
	memset(&ss, 0, sizeof ss);
	ss.ss_sp = virq_sigstack;
	ss.ss_size = sizeof virq_sigstack;
	sigaltstack(&ss, NULL);
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = virq_handler;
	sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
	sigaction(SIGUSR1, &sa, NULL);
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = tick_stop_alarm;
	sa.sa_flags = SA_ONSTACK;
	/* The alarm's handler runs on virq_sigstack, which lies below every
	 * A7 limit used here.  A tick's signal taken at its first instruction
	 * would get a Mac frame pushed there by the kernel (and by
	 * virq_handler), as A7 is "in Mac RAM": "A7 outside the limit" saw
	 * one on a IIcx, where a signal delivery takes 2 ms.  macbox's own
	 * handlers run on a stack above its limit. */
	sigaddset(&sa.sa_mask, SIGUSR1);
	sigaction(SIGALRM, &sa, NULL);
	vectors[25] = (uint32_t)irqv_handler;
	irqv_flagp = &virq_intflags;
	virq_handler_count_only = 0;
	v->sr = 0x2700;		/* C code between the spins: masked */
	v->pending = 0;
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ for the tick");
	if (macos_prctl(PR_M68K_MACOS_TICK, interval, (unsigned long)&tick_blk) != 0) {
		printf("  (PR_M68K_MACOS_TICK refused: %s; kernel without 0151, skipped)\n",
		       strerror(errno));
		goto out;
	}
	printf("  timer interval %u ns (period %u)\n", interval, period);
	check(macos_prctl(PR_M68K_MACOS_TICK, 999999, 0) == -1 && errno == EINVAL,
	      "TICK rejects an interval below 1 ms");
	check(macos_prctl(PR_M68K_MACOS_TICK, 0x80000000u, 0) == -1 && errno == EINVAL,
	      "TICK rejects an interval of 2^31 ns");
	check(macos_prctl(PR_M68K_MACOS_TICK, interval, (unsigned long)&tick_blk + 2) == -1 &&
	      errno == EINVAL, "TICK rejects a misaligned counter block");
	check(macos_prctl(PR_M68K_MACOS_TICK, 0, (unsigned long)&tick_blk) == -1 &&
	      errno == EINVAL, "TICK off takes no block");
	check(macos_prctl(PR_M68K_MACOS_TICK, interval, 1 << 12) == -1 && errno == EFAULT,
	      "TICK rejects an unmapped counter block");
	check(macos_prctl(PR_M68K_MACOS_TICK, interval, (unsigned long)&tick_blk) == 0,
	      "TICK again on the same thread (restarts the count)");

	/* 1. a busy loop at IPL 0: 60.15 periods a second for 3 s, every one
	 * taken from the tick with a frame, no signal */
	virq_intflags = 0;
	v->pending = 0;
	irqv_count = irqv_bad_ipl = 0;
	irqv_target = 180;
	virq_wake = 5;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = virq_handler_stop = 0;
	p0 = virq_blk.periods;
	n0 = virq_blk.n_virq;
	f0 = tick_blk.n_frame;
	c0 = tick_blk.n_counted;
	s0 = tick_blk.n_signal;
	t0 = now();
	spin_virq();
	dt = now() - t0;
	{
		uint32_t periods = virq_blk.periods - p0;
		double rate = periods / dt;

		printf("  %u interrupts, %u periods in %.3f s = %.2f/s; tick: frame %u counted %u signal %u; handler %lu\n",
		       irqv_count, periods, dt, rate, tick_blk.n_frame - f0,
		       tick_blk.n_counted - c0, tick_blk.n_signal - s0, virq_handler_calls);
		check(rate > 58.6 && rate < 61.7, "busy loop: 60.15 periods/s (58.6-61.7)");
		/* expiries that came while another task ran arrive by the
		 * signal, which the kernel takes as well (n_virq) */
		/* (a few handler calls on a loaded machine: a system call's
		 * return, or a signal sent just before the tick was taken) */
		check(virq_blk.n_virq - n0 + 2 >= irqv_count && 10 * virq_handler_calls <= irqv_count,
		      "busy loop: the kernel delivered the interrupts, not the handler");
		check(tick_blk.n_frame - f0 <= virq_blk.n_virq - n0 &&
		      2 * (tick_blk.n_frame - f0) >= irqv_count,
		      "busy loop: most from the tick with no signal, each counted in n_virq");
		check(virq_blk.signals + virq_blk.overruns == virq_blk.heartbeat &&
		      virq_blk.heartbeat == virq_blk.periods, "period counters agree");
		check(irqv_bad_ipl == 0, "frames only at IPL 0");
		check(virq_wake == 0, "busy loop: the wake word cleared");
	}

	/* 2. at IPL 1: counted from the tick (periods, flags, pending level),
	 * no frame and no signal; the interrupt is taken at the IPL drop */
	virq_intflags = 0;
	v->pending = 0;
	irqv_count = irqv_bad_ipl = 0;
	irqv_target = 1000000;
	virq_handler_calls = virq_handler_irqs = virq_handler_stop = 0;
	virq_wake = 7;
	p0 = virq_blk.periods;
	f0 = tick_blk.n_frame;
	c0 = tick_blk.n_counted;
	tick_stop_after(400);
	spin_masked();
	printf("  IPL 1: counted %u, periods %u, frames %u, handler %lu, interrupts at the drop %u\n",
	       tick_blk.n_counted - c0, virq_blk.periods - p0, tick_blk.n_frame - f0,
	       virq_handler_calls, irqv_count);
	check(tick_blk.n_counted - c0 >= 12 && virq_blk.periods - p0 >= 12 &&
	      virq_handler_calls <= 4, "IPL 1: the kernel counted the periods, no frame");
	check(irqv_count >= 1 && irqv_count <= 2 && irqv_bad_ipl == 0,
	      "IPL 1 -> 0: the interrupt the tick posted is taken at the drop");
	check(virq_wake == 0, "IPL 1: the wake word cleared");

	/* 3. A7 outside "Mac RAM" at IPL 0: counted, never a frame */
	check(virq_register(below_stack) == 0, "PR_M68K_MACOS_VIRQ (A7 limit below the stack)");
	virq_intflags = 0;
	v->pending = 0;
	irqv_count = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	p0 = virq_blk.periods;
	n0 = virq_blk.n_virq;
	c0 = tick_blk.n_counted;
	tick_stop_after(400);
	spin_virq();
	printf("  A7 outside: counted %u, periods %u, handler %lu, interrupts %u (last at %08x)\n",
	       tick_blk.n_counted - c0, virq_blk.periods - p0, virq_handler_calls, irqv_count,
	       irqv_last_pc);
	check(tick_blk.n_counted - c0 >= 12 && virq_blk.periods - p0 >= 12 &&
	      virq_blk.n_virq == n0 && irqv_count == 0 && virq_handler_calls <= 4,
	      "A7 outside the limit: counted by the kernel, no frame");
	check((virq_intflags & 1) && v->pending == 1 << 1,
	      "A7 outside the limit: flags and pending level raised");
	check(virq_register(0xfffffff0) == 0, "PR_M68K_MACOS_VIRQ (A7 limit: everything) again");
	virq_intflags = 0;
	v->pending = 0;

	/* 4. asleep in a system call: the signal wakes it, as the POSIX
	 * timer's did, and the handler gets every expiry */
	virq_handler_calls = virq_handler_irqs = 0;
	p0 = virq_blk.periods;
	s0 = tick_blk.n_signal;
	{
		struct timespec until;
		uint32_t per, sig;
		unsigned long calls;
		int eintr = 0;

		/* to an absolute time: a relative sleep restarted after every
		 * tick gains a jiffy each time on a low-resolution kernel */
		clock_gettime(CLOCK_MONOTONIC, &until);
		until.tv_nsec += 300000000;
		if (until.tv_nsec >= 1000000000) {
			until.tv_nsec -= 1000000000;
			until.tv_sec++;
		}
		t0 = now();
		while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &until, NULL) == EINTR)
			eintr++;
		dt = now() - t0;
		per = virq_blk.periods - p0;
		sig = tick_blk.n_signal - s0;
		calls = virq_handler_calls;
		printf("  asleep %.3f s: EINTR %d, handler %lu, by signal %u, periods %u\n",
		       dt, eintr, calls, sig, per);
		check(eintr >= 10 && calls >= 10,
		      "asleep: each expiry's signal ends the sleep and runs the handler");
		check(sig >= 10 && per + 3 >= dt * 60.15 && per <= dt * 60.15 + 3,
		      "asleep: 60.15 periods a second (within 3)");
	}
	virq_intflags = 0;
	v->pending = 0;

	/* 5. the signal blocked (macbox's pause): one pending signal, and it
	 * pays every expiry that passed when it is unblocked */
	sigemptyset(&set);
	sigaddset(&set, SIGUSR1);
	sigprocmask(SIG_BLOCK, &set, NULL);
	virq_handler_calls = virq_handler_irqs = 0;
	p0 = virq_blk.periods;
	f0 = tick_blk.n_frame;
	c0 = tick_blk.n_counted;
	t0 = now();
	while (now() - t0 < 0.3)
		;
	check(virq_handler_calls == 0 && virq_blk.periods == p0 &&
	      tick_blk.n_frame == f0 && tick_blk.n_counted == c0,
	      "blocked: nothing is taken while the signal is blocked");
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	{
		unsigned long calls = virq_handler_calls;
		uint32_t per = virq_blk.periods - p0;

		dt = now() - t0;
		printf("  blocked %.3f s: handler %lu, periods %u\n", dt, calls, per);
		check(calls == 1, "unblocked: one signal to the handler");
		check(per + 3 >= dt * 60.15 && per <= dt * 60.15 + 3,
		      "unblocked: it paid every period that passed (60.15 a second, within 3)");
	}
	virq_intflags = 0;
	v->pending = 0;

	/* 6. inhibit: the tick leaves every expiry to the handler */
	virq_blk.inhibit = 1;
	irqv_count = 0;
	irqv_target = 1000000;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	virq_handler_stop = 12;
	f0 = tick_blk.n_frame;
	c0 = tick_blk.n_counted;
	spin_virq();
	virq_blk.inhibit = 0;
	virq_handler_stop = 0;
	check(tick_blk.n_frame == f0 && tick_blk.n_counted == c0 && virq_handler_calls >= 12 &&
	      virq_handler_irqs + 1 >= irqv_count,
	      "inhibit: the handler takes every expiry");
	check(virq_blk.signals + virq_blk.overruns == virq_blk.heartbeat &&
	      virq_blk.heartbeat == virq_blk.periods, "period counters agree after all paths");
	virq_intflags = 0;
	v->pending = 0;

	/* 7. a child has no tick; one that registers its own and exits, or
	 * execs, with it on leaves the kernel's table (and this thread's
	 * tick) in order */
	fflush(stdout);
	kid = fork();
	if (kid == 0) {
		uint32_t per = virq_blk.periods;
		unsigned long calls = virq_handler_calls;
		double c = now();

		while (now() - c < 0.2)
			;
		_exit(virq_blk.periods != per || virq_handler_calls != calls);
	}
	st = -1;
	while (waitpid(kid, &st, 0) < 0 && errno == EINTR)
		;
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a forked child gets no ticks");
	kid = fork();
	if (kid == 0)
		_exit(macos_prctl(PR_M68K_MACOS_TICK, interval, 0) != 0);
	st = -1;
	while (waitpid(kid, &st, 0) < 0 && errno == EINTR)
		;
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a child registers its own tick and exits with it");
	kid = fork();
	if (kid == 0) {
		double c = now();

		/* An expiry that falls inside execve() sends the signal, and
		 * a pending signal survives the exec like any other: with
		 * the handler gone it would end the new program.  Ignored
		 * signals stay ignored across an exec. */
		signal(SIGUSR1, SIG_IGN);
		if (macos_prctl(PR_M68K_MACOS_TICK, interval, 0) != 0)
			_exit(3);
		while (now() - c < 0.05)
			;
		execl("/bin/true", "true", (char *)NULL);
		_exit(4);
	}
	st = -1;
	while (waitpid(kid, &st, 0) < 0 && errno == EINTR)
		;
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "a child registers its own tick and execs with it");
	virq_intflags = 0;
	v->pending = 0;
	irqv_count = irqv_bad_ipl = 0;
	irqv_target = 30;
	stop_flag = 0;
	virq_handler_calls = virq_handler_irqs = 0;
	f0 = tick_blk.n_frame;
	spin_virq();
	check(tick_blk.n_frame - f0 + 2 >= irqv_count && virq_handler_calls <= 2 && irqv_bad_ipl == 0,
	      "after the children: this thread's tick still delivers");

	/* 8. off: no more expiries; and off with PR_M68K_MACOS_VIRQ */
	check(macos_prctl(PR_M68K_MACOS_TICK, 0, 0) == 0, "PR_M68K_MACOS_TICK 0 turns it off");
	virq_intflags = 0;
	v->pending = 0;
	irqv_count = 0;
	virq_handler_calls = 0;
	p0 = virq_blk.periods;
	tick_stop_after(300);
	spin_virq();
	check(virq_blk.periods == p0 && irqv_count == 0 && virq_handler_calls == 0,
	      "off: no expiries");
	check(macos_prctl(PR_M68K_MACOS_TICK, interval, (unsigned long)&tick_blk) == 0 &&
	      macos_prctl(PR_M68K_MACOS_VIRQ, 0, 0) == 0, "TICK on, then VIRQ off");
	p0 = virq_blk.periods;
	tick_stop_after(300);
	spin_virq();
	check(virq_blk.periods == p0 && irqv_count == 0 && virq_handler_calls == 0,
	      "VIRQ off turned the tick off");
out:
	macos_prctl(PR_M68K_MACOS_TICK, 0, 0);
	macos_prctl(PR_M68K_MACOS_VIRQ, 0, 0);
	signal(SIGUSR1, SIG_IGN);
	signal(SIGALRM, SIG_DFL);
	memset(&virq_blk, 0, sizeof virq_blk);
	virq_intflags = 0;
	v->pending = 0;
	v->sr = 0x2000;
}

#define N 20000

static void bench(const char *label, long n, unsigned long fast)
{
	double t0, t_loop, t_a, t_sr, t_rte = 0;

	t0 = now();
	for (long i = 0; i < n; i++)
		__asm__ volatile("nop");
	t_loop = now() - t0;

	vectors[10] = (uint32_t)aline_rts;
	t0 = now();
	for (long i = 0; i < n; i++)
		__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
	t_a = now() - t0 - t_loop;

	if (fast) {
		vectors[10] = (uint32_t)aline_rte;
		t0 = now();
		for (long i = 0; i < n; i++)
			__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
		t_rte = now() - t0 - t_loop;
		vectors[10] = (uint32_t)aline_rts;
	}

	t0 = now();
	for (long i = 0; i < n; i++)
		__asm__ volatile("ori.w #0x0700,%%sr\n\tandi.w #0xF8FF,%%sr" ::: "cc", "memory");
	t_sr = now() - t0 - t_loop;

	/* the ROM's critical section: MOVE SR,-(SP); ORI #$700,SR; MOVE (SP)+,SR */
	double t_cs;
	t0 = now();
	for (long i = 0; i < n; i++)
		__asm__ volatile("move.w %%sr,-(%%sp)\n\tori.w #0x0700,%%sr\n\tmove.w (%%sp)+,%%sr" ::: "cc", "memory");
	t_cs = now() - t0 - t_loop;

	/* EMUL_OP ($71xx): SIGILL, or emulop_entry with F_EMULOP */
	double t_e = -1;
	if (!fast || emulop_bench) {
		t0 = now();
		for (long i = 0; i < n; i++)
			__asm__ volatile("jsr do_emulop" ::: "cc", "memory", "d0", "d1", "a0", "a1");
		t_e = now() - t0 - t_loop;
	}

	printf("%s\n", label);
	printf("iterations:        %ld\n", n);
	printf("A-line traps:      %ld   %.1f us each   (%.0f/s)\n",
	       n, t_a / n * 1e6, n / t_a);
	if (fast)
		printf("A-line + RTE:      %ld   %.1f us each   (%.0f/s)\n",
		       n, t_rte / n * 1e6, n / t_rte);
	printf("SR ops (privviol): %ld   %.1f us each   (%.0f/s)\n",
	       2 * n, t_sr / (2.0 * n) * 1e6, 2.0 * n / t_sr);
	printf("SR save/mask/restore (3 insns): %ld   %.1f us each\n", n, t_cs / n * 1e6);
	if (t_e >= 0)
		printf("EMUL_OP ($7123):   %ld   %.1f us each\n", n, t_e / n * 1e6);

	if (fast && macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
				(base_flags & ~M68K_MACOS_F_STATS) | M68K_MACOS_F_CACHE) == 0) {
		/* Read and write the virtual CACR, as in a 68030 cache flush. */
		t0 = now();
		for (long i = 0; i < n; i++)
			__asm__ volatile(".short 0x4e7a,0x0002,0x4e7b,0x0002" ::: "d0", "memory");
		double t_cache = now() - t0 - t_loop;
		printf("CACR read + write: %ld   %.1f us each\n", n, t_cache / n * 1e6);
	}
}

/* PT_MINBATCH=1: each figure is the fastest of 40 batches of 150, so the time
 * lost to other tasks and interrupts drops out (the means above include it).
 * On a 68030 with a 60 Hz tick a batch of 150 A-lines (about 6 ms) often runs
 * between two ticks. */
#define MINB(what, per, stmt) do { double best = 1e9; \
	for (int r = 0; r < 40; r++) { double t1 = now(); \
		for (int i = 0; i < 150; i++) { stmt; } \
		double d = now() - t1; if (d < best) best = d; } \
	printf("  min-batch %-28s %8.1f us\n", what, best / (150.0 * per) * 1e6); } while (0)
static void bench_min(void)
{
	printf("== fast path, fastest of 40 batches of 150 ==\n");
	MINB("empty loop", 1, __asm__ volatile("nop"));
	vectors[10] = (uint32_t)aline_rts;
	MINB("A-line (RTS return)", 1, __asm__ volatile(".short 0xA9FF" ::: "cc", "memory"));
	vectors[10] = (uint32_t)aline_rte;
	MINB("A-line + RTE", 1, __asm__ volatile(".short 0xA9FF" ::: "cc", "memory"));
	vectors[10] = (uint32_t)aline_rts;
	MINB("SR op (ORI/ANDI)", 2, __asm__ volatile("ori.w #0x0700,%%sr\n\tandi.w #0xF8FF,%%sr" ::: "cc", "memory"));
	MINB("MOVE SR/ORI/MOVE SR (3)", 1, __asm__ volatile("move.w %%sr,-(%%sp)\n\tori.w #0x0700,%%sr\n\tmove.w (%%sp)+,%%sr" ::: "cc", "memory"));
	if (emulop_bench)
		MINB("EMUL_OP $7123", 1, __asm__ volatile("jsr do_emulop" ::: "cc", "memory", "d0", "d1", "a0", "a1"));
	MINB("getpid", 1, syscall(SYS_getpid));
}

/* /proc/m68k_atc (patches/kernel/0098): one counter, or -1 */
static long atc_counter(const char *name)
{
	FILE *f = fopen("/proc/m68k_atc", "r");
	char line[96], key[48];
	long v, r = -1;

	while (f && fgets(line, sizeof line, f))
		if (sscanf(line, "%47s %li", key, &v) == 2 && !strcmp(key, name))
			r = v;
	if (f)
		fclose(f);
	return r;
}

static int cpu_is_040(void)
{
	char line[128];
	int r = 0;
	FILE *f = fopen("/proc/cpuinfo", "r");

	while (f && fgets(line, sizeof line, f))
		if (!strncmp(line, "CPU:", 4) && strstr(line, "68040"))
			r = 1;
	if (f)
		fclose(f);
	return r;
}

/* code coherence: rewrite "moveq #k,d0; rts", flush with $7130, run */
static int kflush_coherence(uint32_t len)
{
	uint16_t *code = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC,
			      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	int bad = 0;

	if (code == MAP_FAILED)
		return -1;
	for (int k = 0; k < 2000; k++) {
		int at = (k * 6) % 2040;
		code[at] = 0x7000 | (k & 0x7f);
		code[at + 1] = 0x4e75;
		kflush_call((uint32_t)&code[at], len);
		if (((long (*)(void))(void *)&code[at])() != (k & 0x7f))
			bad++;
	}
	munmap(code, 4096);
	return bad;
}

/*
 * M68K_MACOS_F_KFLUSH (patch 0100): flag checks, BlockMove's $7130 and
 * line/page CINV/CPUSH pushed in the kernel, and a code-coherence loop
 * (patch code, push it with $7130, run it).  Since 0239 $7130 is CPUSHA
 * BC, so the loop also passes a length of 0; with F_BMRANGE it is the
 * ranged push of 0100.  The coherence loop only proves something on a
 * real 68040; QEMU has no caches.
 */
static void kflush_tests(struct m68k_macos_vcpu *v)
{
	unsigned long fl = base_flags | M68K_MACOS_F_CACHE | M68K_MACOS_F_EMULOP;
	unsigned long u0 = unexpected_sigill;
	uint32_t e0, p0;
	long l0, r;
	int bad, is040 = cpu_is_040();

	printf("kernel cache pushes (M68K_MACOS_F_KFLUSH)\n");
	check(macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			  base_flags | M68K_MACOS_F_EMULOP | M68K_MACOS_F_KFLUSH) == -1 &&
	      (errno == EINVAL || errno == EPERM), "F_KFLUSH without F_CACHE refused");
	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			fl | M68K_MACOS_F_KFLUSH) != 0) {
		if (errno == EPERM)
			printf("  (F_KFLUSH needs F_CACHE: CAP_SYS_ADMIN; skipped)\n");
		else if (!is040)
			check(errno == EINVAL, "F_KFLUSH refused on a CPU other than the 68040");
		else
			printf("  (F_KFLUSH refused: %s; kernel without 0100, skipped)\n", strerror(errno));
		return;
	}
	check(is040, "F_KFLUSH accepted only on a 68040");
	check(macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			  (fl & ~M68K_MACOS_F_EMULOP) | M68K_MACOS_F_KFLUSH) == -1 && errno == EINVAL,
	      "F_KFLUSH without F_EMULOP refused");
	check(macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			  fl | M68K_MACOS_F_BMRANGE) == -1 && errno == EINVAL,
	      "F_BMRANGE without F_KFLUSH refused");
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, fl | M68K_MACOS_F_KFLUSH);
	v->emulop_entry = (uint32_t)emulop_entry;

	/* 0239: the whole cache, whatever A0/A1 say */
	e0 = v->n_emulop;
	p0 = v->n_priv;
	emulop_count = 0;
	r = kflush_call((uint32_t)user_stack, 64);
	r += kflush_call((uint32_t)user_stack, 0);
	r += kflush_call(0xfffffff0u, 0x100);
	check(r == 18 && emulop_count == 0 && v->n_emulop == e0 + 3 && v->n_priv == p0 &&
	      unexpected_sigill == u0,
	      "$7130: whole cache in the kernel, no emulop_entry, D0/A0/A1 kept, n_emulop");
	bad = kflush_coherence(4);
	bad += kflush_coherence(0);
	if (bad >= 0)
		check(!bad, "patched code runs after $7130 with its range and with length 0 (2 x 2000 rounds)");

	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			fl | M68K_MACOS_F_KFLUSH | M68K_MACOS_F_BMRANGE) != 0) {
		printf("  (F_BMRANGE refused: %s; kernel without 0239, ranged tests skipped)\n",
		       strerror(errno));
		macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, fl | M68K_MACOS_F_KFLUSH);
	}
	e0 = v->n_emulop;
	emulop_count = 0;
	l0 = atc_counter("kflush_line");
	r = kflush_call((uint32_t)user_stack, 64);
	check(r == 6 && emulop_count == 0 && v->n_emulop == e0 + 1 && unexpected_sigill == u0,
	      "$7130: pushed in the kernel, no emulop_entry, D0/A0/A1 kept");
	/* The counter is system-wide: a MacBox running beside the test
	 * (the desktop image boots one) pushes lines too, so at least one. */
	if (l0 >= 0)
		check(atc_counter("kflush_line") >= l0 + 1, "/proc/m68k_atc kflush_line counted it");
	r = kflush_call((uint32_t)user_stack, 0);
	r += kflush_call(0xfffffff0u, 0x100);		/* wraps: CPUSHA */
	r += kflush_call(0x10, 8192);			/* page 0 not mapped: skipped */
	r += kflush_call((uint32_t)user_stack, 1 << 20);
	check(r == 24 && emulop_count == 0, "$7130 with empty, wrapping, unmapped and large ranges");

	p0 = v->n_priv;
	r = kflush_lines((uint32_t)user_stack + 100);
	check(r == 7 * ((long)(uint32_t)user_stack + 100) && v->n_priv == p0 + 12 &&
	      unexpected_sigill == u0, "CPUSHL/CPUSHP/CINVL through A0-A7: emulated, registers kept");

	bad = kflush_coherence(4);
	if (bad >= 0)
		check(!bad, "patched code runs after the $7130 push (2000 rounds)");
	unexpected_sigill = u0;
}

static uint16_t get_sr(void)
{
	uint16_t v;
	__asm__ volatile("move.w %%sr,%0" : "=d"(v) :: "memory");
	return v;
}

/*
 * A fault on every user access of the trap path (patch 0070/0071's MOVES,
 * and the C path's get_user/put_user): an unreadable or read-only vcpu
 * block, a block that straddles a page boundary so that only some fields
 * fault, a guest stack that ends at a page boundary in the middle of a
 * frame, an instruction whose second word is on an unmapped page.  Each
 * must end as the C path ends it (handled, SIGILL or SIGSEGV), never in a
 * kernel oops, and must leave A7 and the virtual SR as they were.
 * Every case runs on both paths; the label in [] is the access in entry.S
 * that faults first on the assembly path.  On a vcpu block that is
 * read-only or partly unmapped the two paths may end differently (the
 * assembly path neither rewrites an unchanged vSR nor reads fields it does
 * not need): both outcomes are checked, each on its own path.  The 68040 case of a store fault
 * reported at the next instruction cannot be forced in QEMU or Snow:
 * tools/speed/check-mactrap-extable.py checks those table entries.
 */
static uint8_t *map2(int prot0, int prot1)
{
	uint8_t *p = mmap(NULL, 8192, PROT_READ | PROT_WRITE | PROT_EXEC,
			  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

	if (p == MAP_FAILED)
		return NULL;
	memset(p, 0, 8192);
	if (prot0 >= 0)
		mprotect(p, 4096, prot0);
	if (prot1 >= 0)
		mprotect(p + 4096, 4096, prot1);
	return p;
}

/* a vcpu block at pg + off, set up and enabled; prot0/prot1 applied after */
static struct m68k_macos_vcpu *vcpu_on(uint8_t *pg, int off, unsigned long flags,
				       int prot0, int prot1)
{
	struct m68k_macos_vcpu *t = (struct m68k_macos_vcpu *)(pg + off);

	memset(t, 0, sizeof *t);
	t->sr = 0x2000;
	t->vbr = (uint32_t)vectors;
	t->emulop_entry = (uint32_t)emulop_entry;
	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)t, flags) != 0)
		return NULL;
	if (prot0 >= 0)
		mprotect(pg, 4096, prot0);
	if (prot1 >= 0)
		mprotect(pg + 4096, 4096, prot1);
	return t;
}

static int has_fpu(void);

static void fault_tests(void)
{
	static uint8_t fstack[2048] __attribute__((aligned(4)));
	uint32_t top = (uint32_t)(fstack + sizeof fstack);
	unsigned long fl = base_flags, fs;
	struct m68k_macos_vcpu *t;
	uint8_t *pg;
	uint32_t a0;

	printf("faults on each access of the trap path\n");
	vectors[10] = (uint32_t)aline_rts;

	/* [.Lmf1] the whole block unreadable */
	pg = map2(-1, -1);
	t = vcpu_on(pg, 0, fl, PROT_NONE, -1);
	check(t != NULL, "vcpu block enabled, then made unreadable");
	fs = fault_sigills;
	a0 = aline_count;
	fault_resume = (uint32_t)aline_back;
	aline_on(top);
	check(fault_sigills == fs + 1 && aline_count == a0 && fault_sp == top,
	      "[mf1] A-line, vcpu unreadable: SIGILL, A7 kept");
	fault_resume = (uint32_t)ori_sr_back;
	ori_sr_try();
	check(fault_sigills == fs + 2, "[mf1] ORI #,SR, vcpu unreadable: SIGILL");
	munmap(pg, 8192);

	/* [.Lmf4] read-only block: the virtual SR write faults.  The C path
	 * reads it, cannot write it back: SIGSEGV at the block (mac_fast). */
	pg = map2(-1, -1);
	t = vcpu_on(pg, 0, fl, PROT_READ, -1);
	segv_count = 0;
	segv_resume = (uint32_t)ori_sr_back;
	ori_sr_try();
	check(segv_count == 1 && segv_addr == (uint32_t)t && t->sr == 0x2000,
	      "[mf4] ORI #,SR, vcpu read-only: SIGSEGV, vSR kept");
	segv_resume = 0;
	/* [.Lmf12] same block, A-line.  The assembly path does not write the
	 * vSR (it is unchanged); only the counter store faults, after the
	 * commit: handled, not counted.  mac_fast() writes the vSR back for
	 * every exception: SIGSEGV, as for the ORI. */
	fs = fault_sigills;
	a0 = aline_count;
	segv_count = 0;
	segv_resume = (uint32_t)aline_back;
	aline_on(top);
	if (asm_mode)
		check(aline_count == a0 + 1 && fault_sigills == fs && segv_count == 0 &&
		      t->n_aline == 0, "[mf12] A-line, counters read-only: handled, not counted");
	else
		check(aline_count == a0 && segv_count == 1 && segv_sp == top,
		      "A-line, vcpu read-only: SIGSEGV, A7 kept (C path)");
	segv_resume = 0;
	munmap(pg, 8192);

	/* [.Lmf6, .Lmf11] SR word on page 0, the rest on an unreadable page 1 */
	pg = map2(-1, -1);
	t = vcpu_on(pg, 4096 - 4, fl, -1, PROT_NONE);
	fs = fault_sigills;
	a0 = aline_count;
	fault_resume = (uint32_t)aline_back;
	aline_on(top);
	check(fault_sigills == fs + 1 && aline_count == a0 && fault_sp == top,
	      "[mf6] A-line, vbr on an unreadable page: SIGILL");
	/* As for [mf12], the paths differ on a broken block: mac_fast()
	 * reads vbr and alt_sp for every trap and declines; the assembly
	 * path does not need them for an SR instruction and only skips the
	 * counters. */
	fault_resume = (uint32_t)ori_sr_back;
	ori_sr_try();
	if (asm_mode)
		check(fault_sigills == fs + 1 && fault_resume && t->sr == 0x2700,
		      "[mf11] ORI #,SR, counters unreadable: handled");
	else
		check(fault_sigills == fs + 2 && t->sr == 0x2000,
		      "ORI #,SR, vbr unreadable: SIGILL (C path)");
	fault_resume = 0;
	t->sr = 0x2000;
	munmap(pg, 8192);

	/* [.Lmf14] n_ipl0 on a read-only page 0, n_aline on page 1 */
	pg = map2(-1, -1);
	t = vcpu_on(pg, 4096 - 16, fl, PROT_READ, -1);
	a0 = aline_count;
	fs = fault_sigills;
	segv_count = 0;
	segv_resume = (uint32_t)aline_back;
	aline_on(top);
	if (asm_mode)
		check(aline_count == a0 + 1 && fault_sigills == fs && segv_count == 0 &&
		      t->n_aline == 1 && t->n_ipl0 == 0,
		      "[mf14] A-line at IPL 0, n_ipl0 read-only: counted n_aline only");
	else
		check(aline_count == a0 && segv_count == 1,
		      "A-line, vSR read-only: SIGSEGV (C path)");
	segv_resume = 0;
	munmap(pg, 8192);

	/* the guest stack: back to the real block */
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, fl);

	/* [.Lmf3] MOVE (SP)+,SR from an unreadable page */
	pg = map2(PROT_NONE, -1);
	fs = fault_sigills;
	a0 = macos_vcpu.n_slow;
	fault_resume = (uint32_t)pop_sr_back;
	pop_sr_on((uint32_t)pg + 2048);
	check(fault_sigills == fs + 1 && fault_sp == (uint32_t)pg + 2048 &&
	      macos_vcpu.sr == 0x2000 && macos_vcpu.n_slow == a0 + 1,
	      "[mf3] MOVE (SP)+,SR, stack unreadable: SIGILL, A7 kept");
	expected_slow++;

	/* [.Lmf5] MOVE SR,-(SP) with A7 at the start of a writable page, the
	 * page below unreadable; then A-line frames cut by the boundary:
	 * each of the two long stores starting in or spanning the bad page. */
	munmap(pg, 8192);
	pg = map2(PROT_READ, -1);
	fault_resume = (uint32_t)push_sr_back;
	push_sr_on((uint32_t)pg + 4096);
	check(fault_sigills == fs + 2 && fault_sp == (uint32_t)pg + 4096,
	      "[mf5] MOVE SR,-(SP) across a page boundary: SIGILL, A7 kept");
	expected_slow++;
	{
		static const int off[4] = { 0, 2, 4, 6 };
		static const char *what[4] = {
			"[mf8] A-line frame, low PC and format read-only",
			"[mf8] A-line frame, only format writable",
			"[mf10] A-line frame, SR and high PC read-only",
			"[mf10] A-line frame, only SR read-only",
		};
		for (int i = 0; i < 4; i++) {
			uint32_t sp = (uint32_t)pg + 4096 + off[i];

			fs = fault_sigills;
			a0 = aline_count;
			fault_resume = (uint32_t)aline_back;
			aline_on(sp);
			check(fault_sigills == fs + 1 && fault_sp == sp && aline_count == a0 &&
			      macos_vcpu.sr == 0x2000, what[i]);
			expected_slow++;
		}
	}
	munmap(pg, 8192);

	/* RTE must read the entire frame before committing A7 or SR. */
	pg = map2(-1, PROT_NONE);
	static const int sizes[] = {0, 2, 6};
	static const char *names[] = {
		"[mf18] RTE unreadable SR: SIGILL, A7 and SR kept",
		"[mf19] RTE unreadable PC: SIGILL, A7 and SR kept",
		"[mf20] RTE unreadable format: SIGILL, A7 and SR kept",
	};
	for (int i = 0; i < 3; i++) {
		uint8_t *frame = pg + 4096 - sizes[i];
		if (i) *(uint16_t *)frame = 0x2300;
		if (i == 2) *(uint32_t *)(frame + 2) = (uint32_t)rte_back;
		fs = fault_sigills;
		fault_resume = (uint32_t)rte_back;
		uint32_t sp = rte_on((uint32_t)frame);
		check(fault_sigills == fs + 1 && fault_sp == (uint32_t)frame &&
		      sp == fault_sp && macos_vcpu.sr == 0x2000, names[i]);
		expected_slow++;
	}
	munmap(pg, 8192);

	/* [.Lmf2] MOVE SR,-(SP) as the last word of a page, the next page
	 * unmapped: the fast path's 4-byte opcode read faults, the C path
	 * reads one word and pushes; then the next fetch is a SIGSEGV */
	pg = map2(-1, -1);
	*(uint16_t *)(pg + 4094) = 0x40e7;
	__builtin___clear_cache((char *)pg + 4094, (char *)pg + 4096);
	mprotect(pg + 4096, 4096, PROT_NONE);
	a0 = macos_vcpu.n_priv;
	fs = fault_sigills;
	segv_count = 0;
	segv_resume = (uint32_t)call_page_back;
	call_page((uint32_t)pg + 4094);
	check(segv_count == 1 && segv_pc == (uint32_t)pg + 4096 && fault_sigills == fs &&
	      segv_sp == page_saved_sp - 6 && (*(uint16_t *)segv_sp & 0xff00) == 0x2000 &&
	      macos_vcpu.n_priv == a0 + 1,
	      "[mf2] MOVE SR,-(SP) at a page end: pushed, then SIGSEGV");
	segv_resume = 0;
	munmap(pg, 8192);

	/* [.Lmfs1] FSAVE -(SP) with A7 at the start of a writable page and
	 * the page below read-only; [.Lmfs2] FRESTORE (SP)+ from an
	 * unreadable page, and of a frame that runs into an unmapped page */
	if (!has_fpu()) {
		printf("  (no FPU: FSAVE is an F-line trap, [mfs1]/[mfs2] skipped)\n");
	} else if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			       fl | M68K_MACOS_F_FPUIDLE) != 0) {
		printf("  (F_FPUIDLE refused; kernel without 0238, skipped)\n");
	} else {
		uint32_t sp;

		fs = fault_sigills;
		a0 = macos_vcpu.n_priv;
		pg = map2(PROT_READ, -1);
		fault_resume = (uint32_t)fsave_back;
		sp = fsave_on((uint32_t)pg + 4096);
		check(fault_sigills == fs + 1 && fault_sp == (uint32_t)pg + 4096 &&
		      sp == fault_sp && macos_vcpu.n_priv == a0,
		      "[mfs1] FSAVE -(SP), the page below read-only: SIGILL, A7 kept");
		expected_slow++;
		munmap(pg, 8192);
		pg = map2(PROT_NONE, -1);
		fault_resume = (uint32_t)frestore_back;
		sp = frestore_on((uint32_t)pg + 2048);
		check(fault_sigills == fs + 2 && fault_sp == (uint32_t)pg + 2048 &&
		      sp == fault_sp && macos_vcpu.n_priv == a0,
		      "[mfs2] FRESTORE (SP)+, stack unreadable: SIGILL, A7 kept");
		expected_slow++;
		munmap(pg, 8192);
		pg = map2(-1, PROT_NONE);
		*(uint16_t *)(pg + 4094) = 0x4100;	/* half an idle frame */
		fault_resume = (uint32_t)frestore_back;
		sp = frestore_on((uint32_t)pg + 4094);
		check(fault_sigills == fs + 3 && fault_sp == (uint32_t)pg + 4094 &&
		      sp == fault_sp && macos_vcpu.n_priv == a0,
		      "[mfs2] FRESTORE (SP)+ of a frame cut by the page end: SIGILL");
		expected_slow++;
		fault_resume = 0;
		munmap(pg, 8192);

		/* [mfs3] the vcpu block as in [mf11]: the SR word on page 0,
		 * vbr, alt_sp and the counters on an unreadable page 1.  This
		 * tells the paths apart: mac_fast() reads vbr and alt_sp for
		 * every trap and declines (SIGILL), while .Lmac_fsave and
		 * .Lmac_frestore need only the flags and the SR word and skip
		 * the counters.  If the assembly path declined these to C,
		 * the asm-mode checks here would fail. */
		pg = map2(-1, -1);
		t = vcpu_on(pg, 4096 - 4, fl | M68K_MACOS_F_FPUIDLE, -1, PROT_NONE);
		fs = fault_sigills;
		*(uint32_t *)(top - 4) = 0xdeadbeef;
		fault_resume = (uint32_t)fsave_back;
		sp = fsave_on(top);
		if (asm_mode)
			check(t && fault_sigills == fs && sp == top - 4 &&
			      *(uint32_t *)(top - 4) == 0x41000000,
			      "[mfs3] FSAVE -(SP), counters unreadable: handled by the assembly path");
		else
			check(t && fault_sigills == fs + 1 && fault_sp == top && sp == top &&
			      *(uint32_t *)(top - 4) == 0xdeadbeef,
			      "FSAVE -(SP), vbr unreadable: SIGILL, A7 kept (C path)");
		*(uint32_t *)(top - 4) = 0x41000000;
		fault_resume = (uint32_t)frestore_back;
		sp = frestore_on(top - 4);
		if (asm_mode)
			check(fault_sigills == fs && sp == top,
			      "[mfs3] FRESTORE (SP)+, counters unreadable: handled by the assembly path");
		else
			check(fault_sigills == fs + 2 && fault_sp == top - 4 && sp == top - 4,
			      "FRESTORE (SP)+, vbr unreadable: SIGILL, A7 kept (C path)");
		/* a frame the kernel never pushes: declined on both paths */
		*(uint32_t *)(top - 4) = 0x12345678;
		fault_resume = (uint32_t)frestore_back;	/* one-shot: re-arm */
		sp = frestore_on(top - 4);
		check(fault_sigills == fs + (asm_mode ? 1 : 3) && sp == top - 4,
		      "[mfs3] FRESTORE (SP)+ of a $12345678 frame, counters unreadable: SIGILL");
		fault_resume = 0;
		munmap(pg, 8192);
		macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, fl);
	}

	if (asm_mode) {			/* EMUL_OP (0071): the C path has none */
		fs = fault_sigills;
		pg = map2(-1, -1);
		/* [.Lmf16] emulop_entry on an unreadable page */
		t = vcpu_on(pg, 4096 - 40, fl | M68K_MACOS_F_EMULOP, -1, PROT_NONE);
		if (!t) {
			printf("  (F_EMULOP refused; kernel without 0071, skipped)\n");
		} else {
			macos_prctl(PR_M68K_MACOS_TRAPS, (unsigned long)mac_code_start,
				    (unsigned long)mac_code_end);
			a0 = emulop_count;
			fault_resume = (uint32_t)after_emulop;
			do_emulop();
			check(fault_sigills == fs + 1 && emulop_count == a0,
			      "[mf16] EMUL_OP, emulop_entry unreadable: SIGILL");
			/* [.Lmf17] the push on a read-only stack */
			macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
				    fl | M68K_MACOS_F_EMULOP);
			macos_vcpu.emulop_entry = (uint32_t)emulop_entry;
			munmap(pg, 8192);
			pg = map2(PROT_READ, -1);
			fault_resume = (uint32_t)emulop_on_back;
			emulop_on((uint32_t)pg + 4096);
			check(fault_sigills == fs + 2 && fault_sp == (uint32_t)pg + 4096 &&
			      emulop_count == a0, "[mf17] EMUL_OP, stack read-only: SIGILL, A7 kept");
			macos_prctl(PR_M68K_MACOS_TRAPS, 0, 0);
		}
		munmap(pg, 8192);
	}
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, fl);
	check(macos_vcpu.sr == 0x2000, "vSR untouched by all of it");
}

/*
 * FSAVE -(SP) / FRESTORE (SP)+ (M68K_MACOS_F_FPUIDLE, patch 0238): as
 * macbox's SIGILL handler does them, FSAVE pushes the 68040 idle frame
 * $41000000 and FRESTORE pops an idle or a null frame, with no signal and
 * without touching the FPU.  Any other frame, and both instructions
 * without the flag, are declined: SIGILL with A7 as it was.  They come
 * through the privilege violation vector on a CPU with an FPU.  Without
 * one (68LC040, "FPU: none" in /proc/cpuinfo) FSAVE is an F-line trap,
 * the flag does nothing and only the SIGILL checks run.  The math
 * emulator also reports such an F-line FSAVE with si_code ILL_PRVOPC
 * (fpemu_unimplemented), so the si_code alone does not tell the two
 * apart.  QEMU's FPU frames are not a real 68040's, but only the
 * kernel's own constant is pushed here, so that does not matter.
 */
static int has_fpu(void)
{
	char line[128];
	int fpu = 0;
	FILE *f = fopen("/proc/cpuinfo", "r");

	while (f && fgets(line, sizeof line, f))
		if (!strncmp(line, "FPU:", 4)) {
			char *n = line + 4;

			while (*n == ' ' || *n == '\t')
				n++;
			fpu = strncmp(n, "none", 4) != 0;
		}
	if (f)
		fclose(f);
	return fpu;
}

static void fpuidle_tests(struct m68k_macos_vcpu *v)
{
	static uint32_t fstk[16] __attribute__((aligned(4)));
	uint32_t top = (uint32_t)&fstk[8], sp, p0, s0;
	unsigned long fs, u0 = unexpected_sigill;
	unsigned bad = 0;
	int fpu = has_fpu();

	printf("FSAVE/FRESTORE of an idle FPU (M68K_MACOS_F_FPUIDLE)\n");
	/* without the flag: declined, SIGILL as before */
	fstk[7] = 0xdeadbeef;
	fs = fault_sigills;
	s0 = v->n_slow;
	fault_si_code = 0;
	fault_resume = (uint32_t)fsave_back;
	sp = fsave_on(top);
	check(fault_sigills == fs + 1 && fault_sp == top && sp == top &&
	      fstk[7] == 0xdeadbeef && (!fpu || v->n_slow == s0 + 1),
	      "FSAVE -(SP) without F_FPUIDLE: SIGILL, A7 kept");
	if (fpu)
		check(fault_si_code == ILL_PRVOPC, "FSAVE comes as a privilege violation (ILL_PRVOPC)");
	printf("  (FSAVE: si_code %d, FPU %s)\n", fault_si_code, fpu ? "present" : "none");
	if (fpu)
		expected_slow++;	/* else F-line: not a fast-path decline */
	fault_resume = (uint32_t)frestore_back;
	sp = frestore_on(top - 4);
	check(fault_sigills == fs + 2 && fault_sp == top - 4 && sp == top - 4,
	      "FRESTORE (SP)+ without F_FPUIDLE: SIGILL, A7 kept");
	if (fpu)
		expected_slow++;
	fault_resume = 0;
	if (!fpu) {
		printf("  (no FPU: FSAVE is an F-line trap, F_FPUIDLE checks skipped)\n");
		return;
	}

	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			base_flags | M68K_MACOS_F_FPUIDLE) != 0) {
		printf("  (F_FPUIDLE refused: %s; kernel without 0238, skipped)\n", strerror(errno));
		return;
	}
	{
		unsigned long p = 0;

		check(macos_prctl(PR_M68K_MACOS_GET, (unsigned long)&p, 0) ==
		      (long)(base_flags | M68K_MACOS_F_FPUIDLE), "PR_M68K_MACOS_GET has F_FPUIDLE");
	}
	fs = fault_sigills;
	p0 = v->n_priv;
	s0 = v->n_slow;
	fstk[7] = 0xdeadbeef;
	fstk[8] = 0x5a5a5a5a;
	fault_resume = (uint32_t)fsave_back;	/* a SIGILL would end here */
	sp = fsave_on(top);
	check(sp == top - 4 && fstk[7] == 0x41000000 && fstk[8] == 0x5a5a5a5a &&
	      v->n_priv == p0 + 1 && fault_sigills == fs && unexpected_sigill == u0,
	      "FSAVE -(SP): idle frame $41000000, A7 - 4, no signal");
	fault_resume = (uint32_t)frestore_back;
	sp = frestore_on(sp);
	check(sp == top && v->n_priv == p0 + 2 && fault_sigills == fs,
	      "FRESTORE (SP)+ of the idle frame: A7 + 4, no signal");
	fstk[7] = 0;
	fault_resume = (uint32_t)frestore_back;
	sp = frestore_on(top - 4);
	check(sp == top && v->n_priv == p0 + 3 && fault_sigills == fs,
	      "FRESTORE (SP)+ of a null frame: A7 + 4, no signal");
	/* a 68881/2 idle frame, never one the kernel pushed: declined */
	fstk[7] = 0x1f180000;
	fault_resume = (uint32_t)frestore_back;
	sp = frestore_on(top - 4);
	check(fault_sigills == fs + 1 && fault_sp == top - 4 && sp == top - 4 &&
	      v->n_priv == p0 + 3 && v->n_slow == s0 + 1,
	      "FRESTORE (SP)+ of a $1F180000 frame: SIGILL, A7 kept");
	expected_slow++;
	/* the ROM's pair, many times: A7 ends where it started */
	fault_resume = (uint32_t)fsave_back;
	for (int i = 0; i < 1000; i++) {
		sp = fsave_on(top);
		if (sp != top - 4 || fstk[7] != 0x41000000)
			bad++;
		fstk[7] = i & 1 ? 0 : 0x41000000;
		if (frestore_on(sp) != top)
			bad++;
	}
	check(!bad && fault_sigills == fs + 1 && v->n_priv == p0 + 3 + 2000 &&
	      unexpected_sigill == u0, "1000 FSAVE/FRESTORE pairs: no signal, counted");
	fault_resume = 0;
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, base_flags);
}

/* Patch 0085 takes D0..D5 from mactrap's MOVEM save area. D6/D7 use
 * the C path's switch stack. Exercise each slot with all IPL/CCR pairs.
 * Change the destination before reading SR so a missing write is visible.
 */
static void test_sr_registers(void)
{
	uint32_t before = macos_vcpu.n_priv;
	unsigned bad = 0;

#define SR_PAIR(n) do { \
	register uint32_t reg __asm__("d" #n) = 0xdec00000u | sr; \
	uint16_t live; \
	__asm__ volatile ("move.w %0,%%sr\n\t" \
			  "move.w %%ccr,%1\n\t" \
			  "move.l #0x5caaffff,%0\n\t" \
			  "move.w %1,%%ccr\n\t" \
			  "move.w %%sr,%0" \
			  : "+d"(reg), "=&d"(live) :: "cc", "memory"); \
	if (live != ccr || reg != (0x5caa0000u | sr) || macos_vcpu.sr != sys) \
		bad |= 1u << (n); \
} while (0)
	for (unsigned sys = 0x2000; sys <= 0x2700; sys += 0x100) {
		for (unsigned ccr = 0; ccr < 32; ccr++) {
			uint32_t sr = sys | ccr;

			SR_PAIR(0); SR_PAIR(1); SR_PAIR(2); SR_PAIR(3);
			SR_PAIR(4); SR_PAIR(5); SR_PAIR(6); SR_PAIR(7);
		}
	}
#undef SR_PAIR
	if (bad)
		printf("  failed data register mask $%02x\n", bad);
	check(!bad, "D0..D7 SR moves preserve IPL, CCR and high word");
	check(macos_vcpu.n_priv - before == 8 * 32 * 8 * 2,
	      "D0..D7 SR moves counted exactly once");
}

/* Patch 0088 uses the hardware A-line frame and tests just the pending
 * byte. Exercise all masks, including a shift by eight, multiple requests
 * and stray bits outside levels 1..7. The highest unmasked level wins.
 */
static void test_irq_masks(void)
{
	struct m68k_macos_vcpu *v = &macos_vcpu;
	uint32_t saved[7], before = v->n_ipl0, irqs = v->n_irq;
	unsigned bad_a = 0, bad_sr = 0;

	memcpy(saved, vectors + 25, sizeof saved);
	for (unsigned i = 25; i <= 31; i++)
		vectors[i] = (uint32_t)irq_probe;
	vectors[10] = (uint32_t)aline_rts;
	for (unsigned mask = 0; mask < 8; mask++) {
		for (unsigned level = 0; level < 8; level++) {
			uint16_t sys = SR_S | (mask << 8);
			uint16_t ccr = (mask * 8 + level) & 31;
			uint16_t sr = sys | ccr;
			uint16_t pending = 0xff00 | ((2u << level) - 1);
			uint16_t vector = level > mask ? (24 + level) * 4 : 0;
			uint16_t live;

			v->sr = sys;
			v->pending = pending;
			irq_fv = irq_sr = 0;
			__asm__ volatile ("move.w %1,%%ccr\n\tjsr aline_insn\n\tmove.w %%ccr,%0"
					  : "=d"(live) : "d"(ccr) : "cc", "memory");
			if (last_sr != sr || last_pc != (uint32_t)aline_insn || last_fv != 0x28 ||
			    live != ccr || v->sr != sys || irq_fv != vector ||
			    irq_sr != (vector ? sr : 0) || v->pending != (vector ? 0 : pending))
				bad_a++;

			v->sr = 0x2700;
			v->pending = pending;
			irq_fv = irq_sr = 0;
			__asm__ volatile ("move.w %1,%%sr\n\tmove.w %%ccr,%0"
					  : "=d"(live) : "d"(sr) : "cc", "memory");
			if (live != ccr || v->sr != sys || irq_fv != vector ||
			    irq_sr != (vector ? sr : 0) || v->pending != (vector ? 0 : pending))
				bad_sr++;
		}
	}
	v->pending = 0;
	v->sr = SR_S;
	memcpy(vectors + 25, saved, sizeof saved);
	check(!bad_a, "A-line frame, CCR and IRQ ordering at every IPL");
	check(!bad_sr, "MOVE to SR delivers highest unmasked IRQ at every IPL");
	check(v->n_irq - irqs == 56 && v->n_ipl0 - before == 8,
	      "IRQ and entry IPL counters across all masks");
}

/*
 * One A-line workload, run with the given flags: virtual IPL 0, 1, 3 and
 * 7, a pending level 2 every fifth trap (taken at IPL 0 and 1, held at 3
 * and 7), every CCR value, and two kinds of decline (unreadable vector
 * table, odd handler), each answered by the SIGILL handler.  With and
 * without M68K_MACOS_F_FASTASM the results must be the same: the
 * assembly entry (mac_aline, patch 0237) and mac_fast() push the same
 * frames, keep the same CCR, deliver the same interrupts, decline the
 * same traps and count the same.  The block is macos_vcpu (irq2_handler
 * acks it); its counters are put back afterwards.
 */
struct aline_run {
	uint32_t n_aline, n_ipl0, n_irq, n_priv, n_slow;
	uint32_t handled, irqs, sigills, frames_at, sum_sr, sum_ccr;
};

static int aline_workload(unsigned long flags, struct aline_run *r)
{
	static const uint16_t srs[4] = { 0x2000, 0x2300, 0x2700, 0x2100 };
	struct m68k_macos_vcpu *v = &macos_vcpu, save = macos_vcpu;
	uint32_t a0 = aline_count, i0 = irq_count;
	unsigned long s0 = slow_atraps;
	int sm = slow_mode;

	memset(r, 0, sizeof *r);
	v->n_aline = v->n_ipl0 = v->n_irq = v->n_priv = v->n_slow = 0;
	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)v, flags) != 0)
		return -1;
	vectors[10] = (uint32_t)aline_rts;
	vectors[26] = (uint32_t)irq2_handler;
	slow_mode = 1;
	for (int i = 0; i < 240; i++) {
		uint16_t ccr;

		v->sr = srs[i & 3];
		v->pending = i % 5 == 0 ? 1 << 2 : 0;
		if (i % 24 == 7)
			v->vbr = 0x1000;			/* unmapped */
		if (i % 24 == 13)
			vectors[10] = (uint32_t)aline_rts + 1;	/* odd */
		last_sr = 0;
		last_pc = 0;
		__asm__ volatile("move.w %1,%%ccr\n\tjsr aline_insn\n\tmove.w %%ccr,%0"
				 : "=d"(ccr) : "d"((uint16_t)(i & 0x1f))
				 : "cc", "memory", "a0", "a1", "d0", "d1");
		v->vbr = (uint32_t)vectors;
		vectors[10] = (uint32_t)aline_rts;
		r->frames_at += last_pc == (uint32_t)aline_insn;
		r->sum_sr += (uint32_t)last_sr * (i + 1);
		r->sum_ccr += (uint32_t)ccr * (i + 1);
		v->pending = 0;
	}
	r->n_aline = v->n_aline;
	r->n_ipl0 = v->n_ipl0;
	r->n_irq = v->n_irq;
	r->n_priv = v->n_priv;
	r->n_slow = v->n_slow;
	r->handled = aline_count - a0;
	r->irqs = irq_count - i0;
	r->sigills = slow_atraps - s0;
	slow_mode = sm;
	v->n_aline = save.n_aline;
	v->n_ipl0 = save.n_ipl0;
	v->n_irq = save.n_irq;
	v->n_priv = save.n_priv;
	v->n_slow = save.n_slow;
	v->sr = 0x2000;
	v->pending = 0;
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)v, base_flags);
	return 0;
}

static void print_aline_run(const char *what, const struct aline_run *r)
{
	printf("  %s: aline=%u ipl0=%u irq=%u priv=%u slow=%u handled=%u irqs=%u "
	       "sigill=%u frames=%u sr=%08x ccr=%08x\n", what, r->n_aline, r->n_ipl0,
	       r->n_irq, r->n_priv, r->n_slow, r->handled, r->irqs, r->sigills,
	       r->frames_at, r->sum_sr, r->sum_ccr);
}

/*
 * Work pending on the way out of a fast A-line (mac_aline's .Lma_work, or
 * ret_from_exception on the C path): ITIMER_PROF ticks while a tight
 * A-line loop runs, so most ticks land in the kernel's A-line code and the
 * signal is delivered on the way back to the guest.  The handler must see
 * the loop's registers and, when it interrupts the vbr[10] handler's first
 * instruction, the A-line's frame on the guest stack.
 */
static volatile uint32_t asig_n, asig_at_h, asig_bad;

static void on_aline_sigprof(int sig, siginfo_t *si, void *uc_)
{
	static const uint32_t want[14] = {
		0x10000001, 0x11000011, 0x12000012, 0x13000013, 0x14000014,
		0x15000015, 0x16000016, 0, 0x20000002, 0x21000021, 0x22000022,
		0x23000023, 0x24000024, 0x25000025 };
	ucontext_t *uc = uc_;
	greg_t *g = uc->uc_mcontext.gregs;
	uint32_t pc = g[R_PC];

	(void)sig; (void)si;
	asig_n++;
	if ((pc >= (uint32_t)aline_sigword && pc <= (uint32_t)aline_sigloop_out) ||
	    (pc >= (uint32_t)aline_sig_h && pc < (uint32_t)aline_sig_h_end)) {
		for (int i = 0; i < 14; i++)
			if (i != 7 && (uint32_t)g[i] != want[i])	/* d0-d6, a0-a5 */
				asig_bad |= 1;
	}
	if (pc == (uint32_t)aline_sig_h) {
		const uint8_t *sp = (const uint8_t *)g[R_SP];
		uint16_t sr, fv;
		uint32_t fpc;

		memcpy(&sr, sp, 2);
		memcpy(&fpc, sp + 2, 4);
		memcpy(&fv, sp + 6, 2);
		asig_at_h++;
		if ((sr & 0xff00) != (macos_vcpu.sr & 0xf700) ||
		    fpc != (uint32_t)aline_sigword || fv != 0x0028)
			asig_bad |= 2;
	}
}

/*
 * The workload above gives the same results on both paths by design, so it
 * would also pass if every A-line declined from mac_aline to the C path.
 * There is no counter that tells them apart (adding one would cost every
 * trap), so compare speeds: how many A-lines run in 16 ticks of ITIMER_PROF
 * (CPU time, counted by the timer tick, so neither the clocksource nor
 * time spent in other tasks enters), with and without F_FASTASM,
 * alternately, best of 5 (in QEMU a busy host takes time from a round).
 * A decline costs the C path plus mac_aline's tests, so a broken assembly
 * path would be slower than the C path, not faster.  In QEMU q800 the
 * assembly path does 1.3-1.8 times as many; the check asks for 1.1.
 */
static long aline_rate(unsigned long flags)
{
	struct itimerval it = { { 0, 1000 }, { 0, 1000 } }, off;
	long n = 0;
	uint32_t t0;

	memset(&off, 0, sizeof off);
	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, flags) != 0)
		return -1;
	asig_n = 0;
	setitimer(ITIMER_PROF, &it, NULL);
	while (asig_n == 0)		/* start on a tick */
		;
	t0 = asig_n;
	while (asig_n - t0 < 16) {
		aline_sigloop(500);
		n += 500;
	}
	setitimer(ITIMER_PROF, &off, NULL);
	return n;
}

static void aline_asm_used(void)
{
	unsigned long fl = base_flags & ~(M68K_MACOS_F_STATS | M68K_MACOS_F_FASTASM);
	struct sigaction sa, old;
	long c = 0, a = 0;

	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_aline_sigprof;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGPROF, &sa, &old);
	macos_vcpu.sr = 0x2000;
	macos_vcpu.pending = 0;
	vectors[10] = (uint32_t)aline_sig_h;
	for (int r = 0; r < 5 && a >= 0; r++) {
		long t = aline_rate(fl);

		if (t > c)
			c = t;
		t = aline_rate(fl | M68K_MACOS_F_FASTASM);
		a = t < 0 ? t : (t > a ? t : a);
	}
	sigaction(SIGPROF, &old, NULL);
	vectors[10] = (uint32_t)aline_rts;
	macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, base_flags);
	if (a < 0) {
		printf("  (F_FASTASM refused; kernel without 0070, skipped)\n");
		return;
	}
	printf("  A-lines in 16 ticks of CPU time, best of 5: C path %ld, assembly %ld (x%.2f)\n",
	       c, a, c ? (double)a / c : 0.0);
	check(a * 10 > c * 11, "F_FASTASM A-lines take the assembly entry (10 % faster)");
}

static void aline_signal_tests(void)
{
	struct itimerval it = { { 0, 1000 }, { 0, 1000 } }, off;
	struct sigaction sa, old;
	double t0 = now();
	long bad = 0, loops = 0;

	memset(&off, 0, sizeof off);
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_aline_sigprof;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGPROF, &sa, &old);
	asig_n = asig_at_h = asig_bad = 0;
	macos_vcpu.sr = 0x2000;
	macos_vcpu.pending = 0;
	vectors[10] = (uint32_t)aline_sig_h;
	setitimer(ITIMER_PROF, &it, NULL);
	while (asig_n < 20 && now() - t0 < 5) {
		bad |= aline_sigloop(20000);
		loops++;
	}
	setitimer(ITIMER_PROF, &off, NULL);
	sigaction(SIGPROF, &old, NULL);
	vectors[10] = (uint32_t)aline_rts;
	printf("  SIGPROF during A-lines: %u in %ld x 20000, %u at the vbr[10] handler's entry\n",
	       asig_n, loops, asig_at_h);
	check(!bad, "A-line loop: registers intact across signals");
	check(asig_n >= 5 && !(asig_bad & 1), "signal handler sees the loop's registers");
	check(!(asig_bad & 2), "signal right after an A-line sees its frame on the guest stack");
}

/* CLONE_VM thread (process semantics): shares the address space, not the
 * personality, until it registers its own block */
static struct m68k_macos_vcpu thread_vcpu __attribute__((aligned(4)));
static uint8_t thread_stack[16384] __attribute__((aligned(8)));

static int clone_vm_thread(void *arg)
{
	unsigned long fl = *(unsigned long *)arg;
	uint32_t a0 = aline_count, n0 = macos_vcpu.n_aline;
	unsigned long s0 = slow_atraps;
	int bad = 0;

	if (macos_prctl(PR_M68K_MACOS_GET, 0, 0) != 0)
		bad |= 1;
	/* slow_mode is set by the parent: the SIGILL handler skips it */
	__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
	if (slow_atraps != s0 + 1 || aline_count != a0)
		bad |= 2;
	memset(&thread_vcpu, 0, sizeof thread_vcpu);
	thread_vcpu.sr = 0x2000;
	thread_vcpu.vbr = (uint32_t)vectors;
	if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&thread_vcpu, fl) != 0)
		return bad | 4;
	__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
	if (aline_count != a0 + 1 || slow_atraps != s0 + 1 ||
	    thread_vcpu.n_aline != 1 || thread_vcpu.n_ipl0 != 1 ||
	    macos_vcpu.n_aline != n0)
		bad |= 8;
	return bad;
}

/* PTRACE_SINGLESTEP over an A-line: stop with SIGSTOP (a system call
 * written out here, so that the stop is right before the A-line), then
 * the tracer steps it. */
void step_aline(void), step_after(void);

static void __attribute__((noinline)) stop_then_aline(void)
{
	long pid = getpid();	/* no call once the registers are set */
	register long d0 __asm__("d0") = SYS_kill;
	register long d1 __asm__("d1") = pid;
	register long d2 __asm__("d2") = SIGSTOP;

	__asm__ volatile("trap #0\n"
			 "	.globl step_aline\n"
			 "step_aline:\n"
			 "	.short 0xA9FF\n"
			 "	.globl step_after\n"
			 "step_after:\n"
			 : "+d"(d0) : "d"(d1), "d"(d2) : "cc", "memory");
}

static void step_tests(void)
{
	long pc = 0, usp0 = 0, usp1 = 0;
	int st = 0, steps = 0, sig = 0;
	pid_t pid = fork();

	if (pid == 0) {
		uint32_t n0 = macos_vcpu.n_aline, sl0 = macos_vcpu.n_slow;
		int bad = 0;

		ptrace(PTRACE_TRACEME, 0, 0, 0);
		vectors[10] = (uint32_t)aline_rts;
		aline_count = 0;
		slow_atraps = 0;
		slow_mode = 1;
		stop_then_aline();
		/* traced: the C path, trap_c(), SIGILL; the tracer passed it on */
		if (slow_atraps != 1)
			bad |= 1;
		if (aline_count != 0 || macos_vcpu.n_aline != n0)
			bad |= 2;
		if (macos_vcpu.n_slow != sl0)
			bad |= 4;
		slow_mode = 0;
		__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
		if (aline_count != 1 || macos_vcpu.n_aline != n0 + 1)
			bad |= 8;
		_exit(bad);
	}
	waitpid(pid, &st, 0);
	if (WIFSTOPPED(st) && WSTOPSIG(st) == SIGSTOP) {
		pc = ptrace(PTRACE_PEEKUSER, pid, (void *)(18 * 4), 0);	/* PT_PC */
		usp0 = ptrace(PTRACE_PEEKUSER, pid, (void *)(15 * 4), 0);	/* PT_USP */
	}
	check(pc == (long)step_aline, "PTRACE_SINGLESTEP: stopped before the A-line");
	/* a step may first report the step of the stop itself (SIGTRAP) */
	while (pc == (long)step_aline && steps < 4) {
		steps++;
		if (ptrace(PTRACE_SINGLESTEP, pid, 0, 0) != 0)
			break;
		waitpid(pid, &st, 0);
		if (!WIFSTOPPED(st))
			break;
		sig = WSTOPSIG(st);
		pc = ptrace(PTRACE_PEEKUSER, pid, (void *)(18 * 4), 0);
		usp1 = ptrace(PTRACE_PEEKUSER, pid, (void *)(15 * 4), 0);
		if (sig != SIGTRAP)
			break;
	}
	printf("  single step: %d step(s), signal %d, PC %08lx (A-line %08lx), A7 %08lx -> %08lx\n",
	       steps, sig, (unsigned long)pc, (unsigned long)step_aline,
	       (unsigned long)usp0, (unsigned long)usp1);
	check(sig == SIGILL && pc == (long)step_aline && usp1 == usp0,
	      "PTRACE_SINGLESTEP over an A-line: SIGILL, no frame");
	if (WIFSTOPPED(st))
		ptrace(PTRACE_CONT, pid, 0, sig == SIGILL ? SIGILL : 0);
	while (waitpid(pid, &st, 0) == pid && WIFSTOPPED(st)) {
		printf("  single step: then stopped by signal %d\n", WSTOPSIG(st));
		ptrace(PTRACE_CONT, pid, 0, WSTOPSIG(st) == SIGTRAP ? 0 : WSTOPSIG(st));
	}
	if (!WIFEXITED(st) || WEXITSTATUS(st))
		printf("  single step: child status %#x\n", st);
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0,
	      "after the step: handler ran, then the fast path again");
}

static void tests(void)
{
	struct m68k_macos_vcpu *v = &macos_vcpu;
	volatile uint16_t mem = 0, mem2 = 0;
	volatile uint16_t arr[4] = { 0, 0, 0, 0 };
	uint32_t a, b, sp0, sp1;
	uint16_t r;

	printf("SR emulation\n");
	v->sr = 0x2000;
	__asm__ volatile("move.w #0x1f,%%ccr\n\tmove.w %%sr,%0" : "=d"(r) :: "cc");
	check(r == 0x201f, "MOVE SR,Dn = vSR | live CCR ($201F)");
	__asm__ volatile("move.w #0x2300,%%sr\n\tmove.w %%ccr,%0" : "=d"(r) :: "cc", "memory");
	check(v->sr == 0x2300 && r == 0, "MOVE #$2300,SR sets vSR, clears CCR");
	/* the CCR is set in the same asm: compiled code in between changes it */
	__asm__ volatile("move.w #0,%%ccr\n\tori.w #0x0705,%%sr\n\tmove.w %%ccr,%0" : "=d"(r) :: "cc", "memory");
	check(v->sr == 0x2700 && r == 0x05, "ORI #$0705,SR");
	__asm__ volatile("move.w #5,%%ccr\n\tandi.w #0xf8fe,%%sr\n\tmove.w %%ccr,%0" : "=d"(r) :: "cc", "memory");
	check(v->sr == 0x2000 && r == 0x04, "ANDI #$F8FE,SR");
	__asm__ volatile("eori.w #0x0500,%%sr" ::: "cc", "memory");
	check(v->sr == 0x2500, "EORI #$0500,SR");
	__asm__ volatile("move.l %%sp,%0\n\t"
			 "move.w %%sr,-(%%sp)\n\t"
			 "ori.w #0x0700,%%sr\n\t"
			 "move.w (%%sp)+,%%sr\n\t"
			 "move.l %%sp,%1" : "=&d"(sp0), "=d"(sp1) :: "cc", "memory");
	check(sp0 == sp1 && v->sr == 0x2500, "MOVE SR,-(SP) / ORI / MOVE (SP)+,SR");
	__asm__ volatile("move.w %%sr,%0" : "=m"(mem) :: "memory");
	check((mem & 0xff00) == 0x2500, "MOVE SR,(d16,An)/(xxx).L");
	mem2 = 0x2200;
	__asm__ volatile("lea %0,%%a0\n\tmove.w (%%a0),%%sr" :: "m"(mem2) : "a0", "cc", "memory");
	check(v->sr == 0x2200, "MOVE (An),SR");
	arr[2] = 0x2600;
	__asm__ volatile("lea %0,%%a0\n\tmoveq #2,%%d1\n\tmove.w 0(%%a0,%%d1.l*2),%%sr"
			 :: "m"(arr) : "a0", "d1", "cc", "memory");
	check(v->sr == 0x2600, "MOVE (d8,An,Xn*2),SR");
	__asm__ volatile("lea %0,%%a0\n\tmoveq #3,%%d1\n\tmove.w %%sr,(%%a0,%%d1.w*2)"
			 :: "m"(arr) : "a0", "d1", "cc", "memory");
	check((arr[3] & 0xff00) == 0x2600, "MOVE SR,(d8,An,Xn.W*2)");
	__asm__ volatile("move.w 1f(%%pc),%%sr\n\tbra 2f\n1:\t.short 0x2100\n2:" ::: "cc", "memory");
	check(v->sr == 0x2100, "MOVE (d16,PC),SR");
	__asm__ volatile("moveq #-1,%%d6\n\tmove.w %%sr,%%d6\n\tmove.l %%d6,%0"
			 : "=d"(a) :: "d6", "cc", "memory");
	mem = a;
	check((a >> 16) == 0xffff, "MOVE SR,D6 leaves the upper word alone");
	check((mem & 0xff00) == 0x2100, "MOVE SR,D6 (switch_stack register)");
	test_sr_registers();
	__asm__ volatile("move.w #0x2000,%%sr" ::: "cc", "memory");

	printf("MOVE USP\n");
	__asm__ volatile("move.l #0x12345678,%%a3\n\tmove.l %%a3,%%usp\n\t"
			 "sub.l %%a3,%%a3\n\tmove.l %%usp,%%a3\n\tmove.l %%a3,%0"
			 : "=d"(a) :: "a3", "memory");
	check(a == 0x12345678 && v->alt_sp == 0x12345678, "MOVE A3,USP / MOVE USP,A3 via vcpu.alt_sp");

	printf("A-line\n");
	vectors[10] = (uint32_t)aline_rts;
	aline_count = 0;
	__asm__ volatile("move.w #0x0b,%%ccr\n\tjsr aline_insn\n\tmove.w %%ccr,%0"
			 : "=d"(r) :: "cc", "memory", "a0", "a1", "d0", "d1");
	check(aline_count == 1, "redirected to vbr[10]");
	check(last_fv == 0x0028, "frame format $0, vector offset $28");
	check(last_pc == (uint32_t)aline_insn, "stacked PC = address of the A-line word");
	check(r == 0x0b, "CCR preserved across trap + RTS-style return");
	vectors[10] = (uint32_t)aline_rte;
	__asm__ volatile("move.w #0x13,%%ccr\n\t.short 0xA123\n\tmove.w %%ccr,%0"
			 : "=d"(r) :: "cc", "memory");
	check(aline_count == 2 && r == 0x13, "handler returning with RTE (emulated)");
	check(v->sr == 0x2000, "vSR unchanged by A-line + RTE");
	{
		uint16_t frame[6] = {0x231f, 0, 0, 0x2028, 0, 0};
		uint32_t pc = (uint32_t)rte_back;
		memcpy(frame + 1, &pc, sizeof pc);
		uint32_t sp = rte_on((uint32_t)frame);
		check(sp == (uint32_t)(frame + 6) && v->sr == 0x2300,
		      "RTE format 2 restores SR and advances A7 by 12");
		v->sr = 0x2000;
	}
	{
		struct aline_run c, as;
		int rc = aline_workload(base_flags & ~M68K_MACOS_F_FASTASM, &c);
		int ra = aline_workload(base_flags | M68K_MACOS_F_FASTASM, &as);

		print_aline_run("C path  ", &c);
		if (ra)
			printf("  (F_FASTASM refused; kernel without 0070, skipped)\n");
		else
			print_aline_run("assembly", &as);
		check(!rc && c.handled == 220 && c.sigills == 20 && c.n_slow == 20 &&
		      c.frames_at >= 200, "A-line workload on the C path");
		check(ra || !memcmp(&c, &as, sizeof c),
		      "same frames, CCR, interrupts and counters on both paths");
	}
	aline_asm_used();
	aline_signal_tests();

	printf("virtual interrupts\n");
	test_irq_masks();
	vectors[26] = (uint32_t)irq2_handler;
	irq_count = 0;
	v->pending = 1 << 2;
	__asm__ volatile("move.w #0x2700,%%sr" ::: "cc", "memory");
	check(irq_count == 0, "level 2 pending, IPL 7: held off");
	test_irq();
	check(irq_count == 1, "delivered when ANDI lowers IPL to 0");
	check(irq_seen_progress == 1, "taken before the next instruction");
	check(v->pending == 0 && (v->sr & SR_IPL) == 0, "handler acked; RTE restored IPL 0");
	v->pending = 1 << 2;
	vectors[10] = (uint32_t)aline_rts;
	irq_count = 0;
	__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
	check(irq_count == 1 && v->pending == 0, "pending IRQ taken at an A-line trap");
	irq_count = 0;
	v->pending = 1 << 2;
	__asm__ volatile("move.w #0x2700,%%sr\n\tori.w #0x0700,%%sr\n\tmove.w %%sr,-(%%sp)\n\t"
			 "addq.l #2,%%sp" ::: "cc", "memory");
	check(irq_count == 0 && v->pending == 1 << 2, "IPL 7: ORI and MOVE SR,-(SP) do not take it");
	test_irq_pop();
	check(irq_count == 1 && irq_seen_progress == 1 && (v->sr & SR_IPL) == 0,
	      "MOVE (SP)+,SR lowering the IPL takes it at once");
	v->pending = 1 << 2;
	test_irq_move();
	check(irq_count == 2 && irq_seen_progress == 1 && (v->sr & SR_IPL) == 0,
	      "MOVE #$2000,SR lowering the IPL takes it at once");
	v->pending = 1 << 2;
	__asm__ volatile("move.w #0x2300,%%sr\n\tandi.w #0xfeff,%%sr" ::: "cc", "memory");
	check(irq_count == 2 && v->pending == 1 << 2 && (v->sr & SR_IPL) == 0x200,
	      "level 2 pending, IPL 3 -> 2: still held off");
	__asm__ volatile("andi.w #0xfdff,%%sr" ::: "cc", "memory");
	check(irq_count == 3 && v->pending == 0 && (v->sr & SR_IPL) == 0,
	      "IPL 2 -> 0: taken");
	{
		uint16_t frame[4] = {0x2000, 0, 0, 0x0028};
		uint32_t pc = (uint32_t)rte_back;
		memcpy(frame + 1, &pc, sizeof pc);
		v->sr = 0x2700;
		v->pending = 1 << 2;
		uint32_t sp = rte_on((uint32_t)frame);
		check(irq_count == 4 && !v->pending && sp == (uint32_t)(frame + 4) &&
		      v->sr == 0x2000, "RTE lowering IPL delivers the unmasked IRQ");
	}
	__asm__ volatile("move.w #0x2000,%%sr" ::: "cc", "memory");

	printf("virtual user mode\n");
	vectors[8] = (uint32_t)priv_handler;
	vectors[10] = (uint32_t)aline_super;
	v->alt_sp = (uint32_t)(user_stack + sizeof user_stack);
	priv_count = 0;
	b = test_smode();
	check(b == 0, "S=0 switches to alt_sp; A-line switches back");
	check(priv_count == 1 && priv_pc == (uint32_t)smode_ori,
	      "privileged insn in S=0 -> virtual vector 8");
	check(v->sr == 0x2000 && v->alt_sp == (uint32_t)(user_stack + sizeof user_stack),
	      "vSR S=1 again, alt_sp = user stack");
	if (b) {		/* test_smode restored A7; repair the vcpu */
		v->sr = 0x2000;
	}
	vectors[10] = (uint32_t)aline_rts;

	printf("virtual IRQ from a host signal (userspace delivery)\n");
	{
		struct sigaction sa;
		struct itimerval it = { { 0, 10000 }, { 0, 10000 } };
		stack_t ss;

		/* see raise_virq(): must not run on the Mac stack */
		memset(&ss, 0, sizeof ss);
		ss.ss_sp = virq_sigstack;
		ss.ss_size = sizeof virq_sigstack;
		check(sigaltstack(&ss, NULL) == 0, "sigaltstack for the IRQ-raising handler");
		memset(&sa, 0, sizeof sa);
		sa.sa_sigaction = on_sigalrm;
		sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_ONSTACK;
		sigaction(SIGALRM, &sa, NULL);
		vectors[25] = (uint32_t)irq1_handler;
		irq1_count = 0;
		stop_flag = 0;
		setitimer(ITIMER_REAL, &it, NULL);
		spin_until_stop();
		memset(&it, 0, sizeof it);
		setitimer(ITIMER_REAL, &it, NULL);
		check(irq1_count >= 3, "level 1 IRQs delivered into a spinning loop");
		check(v->pending == 0 && (v->sr & SR_IPL) == 0, "all acked, IPL back to 0");
	}

	virq_tests();
	tick_tests();

	printf("cache instructions (M68K_MACOS_F_CACHE)\n");
	{
		unsigned long u0 = unexpected_sigill;
		uint32_t p0 = v->n_priv;
		int is040 = 0;
		char line[128];
		FILE *f = fopen("/proc/cpuinfo", "r");

		while (f && fgets(line, sizeof line, f))
			if (!strncmp(line, "CPU:", 4) && (strstr(line, "68040") || strstr(line, "68060")))
				is040 = 1;
		if (f)
			fclose(f);
		/* without the flag: declined, SIGILL as before */
		__asm__ volatile("moveq #0,%%d0\n\t.short 0x4e7b,0x0002" ::: "d0", "cc", "memory");
		check(unexpected_sigill == u0 + 1, "MOVEC D0,CACR without F_CACHE: SIGILL");
		expected_slow++;
		unexpected_sigill = u0;
		if (macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
				base_flags | M68K_MACOS_F_CACHE) != 0) {
			printf("  (F_CACHE refused: %s; needs CAP_SYS_ADMIN, skipped)\n", strerror(errno));
		} else {
			p0 = v->n_priv;
			__asm__ volatile("moveq #0,%%d0\n\t.short 0x4e7b,0x0002" ::: "d0", "cc", "memory");
			check(unexpected_sigill == u0 && v->n_priv == p0 + 1, "MOVEC D0,CACR emulated (cache flush)");
			__asm__ volatile("move.w #0x15,%%ccr\n\t.short 0x4e7a,0x0002,0x4e7b,0x0002\n\t"
					 "move.w %%ccr,%0\n\tmove.l %%d0,%1"
					 : "=d"(r), "=d"(a) :: "d0", "cc", "memory");
			check(a == 0x3111 && r == 0x15 && v->n_priv == p0 + 3,
			      "CACR read/write preserves CCR and returns virtual CACR in D0");
			{
				uint32_t d1v;
				p0 = v->n_priv;
				__asm__ volatile("moveq #0,%%d1\n\t.short 0x4e7a,0x1002\n\tmovel %%d1,%0"
						 : "=g"(d1v) :: "d1", "cc", "memory");
				check(unexpected_sigill == u0 && v->n_priv == p0 + 1 && d1v == 0x3111,
				      "MOVEC CACR,D1 emulated (reads $3111)");
			}
			__asm__ volatile("moveq #0,%%d0\n\t.short 0x4e7b,0x0801" ::: "d0", "cc", "memory");
			check(unexpected_sigill == u0 + 1, "MOVEC D0,VBR still declined (SIGILL)");
			expected_slow++;
			unexpected_sigill = u0;
			if (is040) {
				p0 = v->n_priv;
				__asm__ volatile(".short 0xf4f8\n\t.short 0xf4d8\n\t.short 0xf478" ::: "memory");
				check(unexpected_sigill == u0 && v->n_priv == p0 + 3,
				      "CPUSHA BC / CINVA BC / CPUSHA DC emulated (68040)");
			}
			macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, base_flags);
		}
	}

	fpuidle_tests(v);

	printf("TRAP #n from the guest code range\n");
	{
		long d0;
		pid_t pid = getpid();

		trap_nr = SYS_getpid;
		check(macos_prctl(PR_M68K_MACOS_TRAPS, (unsigned long)mac_code_end,
				  (unsigned long)mac_code_start) == -1 && errno == EINVAL,
		      "TRAPS rejects lo > hi");
		check(macos_prctl(PR_M68K_MACOS_TRAPS, (unsigned long)mac_code_start,
				  (unsigned long)mac_code_end) == 0, "PR_M68K_MACOS_TRAPS [mac_code_start, end)");
		vectors[32] = (uint32_t)trap_handler;
		vectors[37] = (uint32_t)trap_handler;
		trap_count = 0;
		d0 = do_trap0();
		check(trap_count == 1 && d0 == SYS_getpid, "TRAP #0 -> vbr[32], not a system call");
		check(last_fv == 0x0080 && last_pc == (uint32_t)after_trap0,
		      "frame format $0, vector offset $80, PC = next instruction");
		check(getpid() == pid, "system calls from host code still work");
		do_trap5();
		check(trap_count == 2 && last_fv == 0x0094, "TRAP #5 -> vbr[37]");
		check(v->n_trap >= 2, "kernel counter n_trap");
		vectors[32] = 0;
		expect_trap_sigill = 1;
		d0 = do_trap0();
		expect_trap_sigill = 0;
		check(trap_sigills == 1 && d0 == SYS_getpid,
		      "TRAP #0 with vbr[32] = 0: SIGILL, still no system call");
		expected_slow++;
		if (asm_mode) {
			unsigned long u0;
			int ok = macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
					     base_flags | M68K_MACOS_F_EMULOP) == 0;

			if (!ok) {
				printf("  (F_EMULOP refused: %s; kernel without 0071, skipped)\n", strerror(errno));
			} else {
				v->emulop_entry = (uint32_t)emulop_entry;
				v->n_emulop = 0;
				emulop_count = 0;
				do_emulop();
				check(emulop_count == 1 && emulop_pc == (uint32_t)do_emulop && v->n_emulop == 1,
				      "EMUL_OP $7123 -> emulop_entry, (sp) = its address");
				u0 = unexpected_sigill;
				fault_resume = (uint32_t)do_illegal + 2;	/* its rts */
				do_illegal();
				check(fault_sigills >= 1 && emulop_count == 1, "ILLEGAL ($4AFC): SIGILL as before");
				v->emulop_entry = 0;
				fault_resume = (uint32_t)after_emulop;
				do_emulop();
				check(emulop_count == 1 && fault_resume == 0, "emulop_entry = 0: SIGILL as before");
				v->emulop_entry = (uint32_t)emulop_entry;
				macos_prctl(PR_M68K_MACOS_TRAPS, 0, 0);
				fault_resume = (uint32_t)after_emulop;
				do_emulop();
				check(emulop_count == 1 && fault_resume == 0, "outside the TRAPS range: SIGILL as before");
				unexpected_sigill = u0;
				macos_prctl(PR_M68K_MACOS_TRAPS, (unsigned long)mac_code_start,
					    (unsigned long)mac_code_end);
				kflush_tests(v);
				macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, base_flags);
			}
		}
		check(macos_prctl(PR_M68K_MACOS_TRAPS, 0, 0) == 0, "TRAPS 0,0 turns it off");
		d0 = do_trap0();
		check(d0 == pid, "TRAP #0 is a system call again");
		expect_trap_sigill = 1;
		trap_sigills = 0;
		do_trap5();
		expect_trap_sigill = 0;
		check(trap_sigills == 1, "TRAP #5 outside a range: SIGILL as before");
	}

	printf("fallbacks to SIGILL\n");
	{
		uint32_t vbr = v->vbr;

		slow_mode = 1;
		slow_atraps = 0;
		v->vbr = 0x1000;		/* unmapped */
		__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
		v->vbr = vbr;
		check(slow_atraps == 1, "vector table unreadable: A-line raises SIGILL");
		vectors[10] = (uint32_t)aline_rts + 1;	/* odd handler */
		__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
		check(slow_atraps == 2, "odd handler address: A-line raises SIGILL");
		expected_slow += 2;
		vectors[10] = (uint32_t)aline_rts;
		slow_mode = 0;
		slow_atraps = 0;
	}

	printf("guest stack not writable\n");
	{
		uint8_t *pg = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		uint32_t a0 = v->n_slow;

		check(pg != MAP_FAILED, "read-only page for the guest stack");
		fault_sigills = 0;
		fault_resume = (uint32_t)push_sr_back;
		push_sr_on((uint32_t)pg + 2048);
		check(fault_sigills == 1 && v->n_slow == a0 + 1, "MOVE SR,-(SP): declined, SIGILL");
		vectors[10] = (uint32_t)aline_rts;
		fault_resume = (uint32_t)aline_back;
		aline_on((uint32_t)pg + 2048);
		check(fault_sigills == 2 && v->n_slow == a0 + 2, "A-line: declined, SIGILL");
		check(v->sr == 0x2000, "vSR untouched by the declined traps");
		expected_slow += 2;
		munmap(pg, 4096);
	}
	/* PT_SKIP_FAULTS: a 68020/030 kernel without patch 0235 oopses in
	 * mactrap on the first faulting store of these, so leave them out to
	 * get the rest (and the timings) from such a kernel */
	if (getenv("PT_SKIP_FAULTS"))
		printf("faults on each access of the trap path: skipped (PT_SKIP_FAULTS)\n");
	else
		fault_tests();

	printf("process semantics\n");
	{
		pid_t pid = fork();
		int st;

		if (pid == 0) {
			aline_count = 0;
			__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
			_exit(aline_count == 1 && !unexpected_sigill ? 0 : 1);
		}
		waitpid(pid, &st, 0);
		check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "fork child keeps the personality");
	}
	{
		unsigned long fl = base_flags;
		int st = -1;
		pid_t pid;

		vectors[10] = (uint32_t)aline_rts;
		slow_mode = 1;
		pid = clone(clone_vm_thread, thread_stack + sizeof thread_stack,
			    CLONE_VM | SIGCHLD, &fl);
		if (pid > 0)
			waitpid(pid, &st, 0);
		slow_mode = 0;
		if (!WIFEXITED(st) || WEXITSTATUS(st))
			printf("  CLONE_VM thread: status %#x\n", st);
		check(pid > 0 && WIFEXITED(st) && (WEXITSTATUS(st) & 3) == 0,
		      "CLONE_VM thread: no personality, A-line is SIGILL");
		check(pid > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0,
		      "CLONE_VM thread: its own block, parent's untouched");
	}
	step_tests();
	{
		unsigned long p = 0;
		long f = macos_prctl(PR_M68K_MACOS_GET, (unsigned long)&p, 0);
		check(f == (long)base_flags &&
		      p == (unsigned long)&macos_vcpu, "PR_M68K_MACOS_GET");
		check(macos_prctl(PR_M68K_MACOS_ENABLE, 2, M68K_MACOS_F_ALINE) == -1 &&
		      errno == EINVAL, "ENABLE rejects a misaligned block");
		check(macos_prctl(PR_M68K_MACOS_ENABLE, 0x100000, 0x100) == -1 &&
		      errno == EINVAL, "ENABLE rejects unknown flags");
	}
	{
		pid_t pid = fork();
		int st;

		if (pid == 0) {
			execl("/proc/self/exe", "personality_test", "--expect-off", (char *)NULL);
			_exit(2);
		}
		waitpid(pid, &st, 0);
		check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "exec clears the personality");
	}
}

int main(int argc, char **argv)
{
	long n = N;
	struct sigaction sa;
	long r;

	if (argc > 1 && !strcmp(argv[1], "--expect-off"))
		return macos_prctl(PR_M68K_MACOS_GET, 0, 0) == 0 ? 0 : 1;
	if (argc > 1 && !strcmp(argv[1], "--asm")) {
		/* the same checks on the kernel's assembly fast path (0070) */
		asm_mode = 1;
		base_flags |= M68K_MACOS_F_FASTASM;
		argv++;
		argc--;
	}
	if (argc > 1)
		n = atol(argv[1]);
	setvbuf(stdout, NULL, _IOLBF, 0);
	printf("personality_test: %s path\n", asm_mode ? "assembly (F_FASTASM)" : "C");

	{	/* SIGILL may come with the guest A7 on an unwritable page */
		static uint8_t ill_stack[16384] __attribute__((aligned(8)));
		stack_t ss;

		memset(&ss, 0, sizeof ss);
		ss.ss_sp = ill_stack;
		ss.ss_size = sizeof ill_stack;
		sigaltstack(&ss, NULL);
	}
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_sigill;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
	sigaction(SIGILL, &sa, NULL);
	sa.sa_sigaction = on_sigsegv;
	sigaction(SIGSEGV, &sa, NULL);

	/* 1. slow path baseline */
	slow_mode = 1;
	bench("== slow path (SIGILL), as trapbench ==", n, 0);
	slow_mode = 0;

	/* 2. opt in */
	macos_vcpu.sr = 0x2000;		/* supervisor, IPL 0 */
	macos_vcpu.vbr = (uint32_t)vectors;
	r = macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu, base_flags);
	if (r != 0 && asm_mode) {
		printf("prctl(PR_M68K_MACOS, F_FASTASM) failed: %s -- kernel without patch 0070, skipped\n",
		       strerror(errno));
		return 0;
	}
	if (r != 0) {
		printf("prctl(PR_M68K_MACOS) failed: %s -- kernel without the Mac personality patch\n",
		       strerror(errno));
		return 3;
	}

	/* 3. correctness */
	tests();
	check(unexpected_sigill == 0, "no trap fell back to SIGILL");
	printf("kernel counters: aline=%u priv=%u irq=%u trap=%u slow=%u (deliberate: %u) ipl0=%u\n",
	       macos_vcpu.n_aline, macos_vcpu.n_priv, macos_vcpu.n_irq, macos_vcpu.n_trap,
	       macos_vcpu.n_slow, expected_slow, macos_vcpu.n_ipl0);
	check(macos_vcpu.n_slow == expected_slow, "kernel counter n_slow = deliberate fallbacks only");
	/* the IPL-0 subset of the fast-path traps; some tests run at IPL 7 */
	check(macos_vcpu.n_ipl0 > 0 &&
	      macos_vcpu.n_ipl0 < macos_vcpu.n_aline + macos_vcpu.n_priv + macos_vcpu.n_trap +
				  macos_vcpu.n_emulop,
	      "kernel counter n_ipl0 counts only traps at IPL 0");

	/* 4. fast path timings (stats off, as in production) */
	macos_prctl(PR_M68K_MACOS_DISABLE, 0, 0);
	if (!(asm_mode && macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
		    (base_flags & ~M68K_MACOS_F_STATS) | M68K_MACOS_F_EMULOP) == 0 &&
	      macos_prctl(PR_M68K_MACOS_TRAPS, (unsigned long)mac_code_start,
			  (unsigned long)mac_code_end) == 0 && (emulop_bench = 1)))
		macos_prctl(PR_M68K_MACOS_ENABLE, (unsigned long)&macos_vcpu,
			    (base_flags & ~M68K_MACOS_F_STATS));
	macos_vcpu.emulop_entry = (uint32_t)emulop_entry;
	macos_vcpu.sr = 0x2000;
	macos_vcpu.pending = 0;
	bench("== fast path (PR_M68K_MACOS) ==", n, 1);
	if (getenv("PT_MINBATCH"))
		bench_min();
	printf("virtual SR now:    $%04x\n", get_sr());

	/* DISABLE puts SIGILL back */
	macos_prctl(PR_M68K_MACOS_DISABLE, 0, 0);
	slow_mode = 1;
	slow_atraps = 0;
	__asm__ volatile(".short 0xA9FF" ::: "cc", "memory");
	check(slow_atraps == 1, "DISABLE: A-line raises SIGILL again");

	printf("%s: %d failure(s)%s\n", failures ? "FAIL" : "PASS", failures,
	       asm_mode ? " (assembly path)" : "");
	if (!asm_mode && !getenv("PT_C_ONLY")) {
		/* then everything again on the assembly fast path */
		char nbuf[32];
		pid_t pid;
		int st;

		snprintf(nbuf, sizeof nbuf, "%ld", n);
		fflush(stdout);
		pid = fork();
		if (pid == 0) {
			execl("/proc/self/exe", "personality_test", "--asm", nbuf, (char *)NULL);
			_exit(2);
		}
		waitpid(pid, &st, 0);
		if (!WIFEXITED(st) || WEXITSTATUS(st) != 0)
			failures++;
		printf("%s: both paths\n", failures ? "FAIL" : "PASS");
	}
	return failures ? 1 : 0;
}
