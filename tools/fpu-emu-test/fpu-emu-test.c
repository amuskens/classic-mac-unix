/*
 * TEST ONLY: checks that the kernel FPU emulator (arch/m68k/math-emu)
 * emulates what it supports and sends SIGILL for what it does not
 * (patch 0111), instead of re-trapping for ever, and (patch 0213) for the
 * transcendental functions and reserved opmodes it does not compute,
 * instead of returning the argument unchanged.
 *
 * Runs as /init of a small initramfs under QEMU's q800 with the test
 * kernel (tools/fpu-emu-test/kernel, boot word "fpu_emu_test"); see
 * tools/fpu-emu-test/run.sh. QEMU's 68040 has an FPU, so the cases that
 * must go through the emulator put TRAP #13 in front of the instruction
 * (the test kernel hands the instruction after it to fpu_emu). The
 * "native" cases are opcodes QEMU itself rejects with a line F exception,
 * which reach fpu_emu through the real vector, as on a 68030 without FPU.
 *
 * Each case has a 2 s alarm: a kernel that loops on the instruction shows
 * as TIMEOUT. Output is one line per case, then "fpu-emu-test: done".
 */
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <ucontext.h>
#include <sys/reboot.h>

static sigjmp_buf env;
static volatile int got_sig, got_code;
static volatile unsigned long got_addr, got_pc, got_a0;

static void on_sig(int sig, siginfo_t *si, void *ucv)
{
	ucontext_t *uc = ucv;

	got_sig = sig;
	got_code = si->si_code;
	got_addr = (unsigned long)si->si_addr;
	got_pc = uc->uc_mcontext.gregs[16];	/* PC */
	got_a0 = uc->uc_mcontext.gregs[8];	/* %a0 */
	siglongjmp(env, 1);
}

/* Instructions expected to fault carry a global label (t_*), so the test
 * can check that si_addr and the signal frame's PC point at them. */
extern const char t_ftrapf[], t_fmovep[], t_fsave[], t_cpid7[];
extern const char t_fsin[], t_fetox[], t_flogn[], t_fsincos[], t_fres05[];

/* fmove.l #3,fp0; fadd.l #4,fp0; fmove.l fp0,d0, each through fpu_emu */
static long emu_fadd(void)
{
	long r;

	__asm__ volatile(
		"trap #13\n\tfmove.l #3,%%fp0\n\t"
		"trap #13\n\tfadd.l #4,%%fp0\n\t"
		"trap #13\n\tfmove.l %%fp0,%0\n\t"
		: "=d" (r) : : "memory");
	return r;
}

/* fmove.l #144,fp1; fsqrt.x fp1; fmove.l fp1,d0 through fpu_emu */
static long emu_fsqrt(void)
{
	long r;

	__asm__ volatile(
		"trap #13\n\tfmove.l #144,%%fp1\n\t"
		"trap #13\n\tfsqrt.x %%fp1\n\t"
		"trap #13\n\tfmove.l %%fp1,%0\n\t"
		: "=d" (r) : : "memory");
	return r;
}

/* The emulator keeps its own registers in the thread, apart from QEMU's
 * FPU: fp0 = 3 through fpu_emu, fp0 = 5 on the FPU, read back through
 * fpu_emu gives 3 only if the TRAP #13 instructions really were emulated */
static long emu_separate(void)
{
	long r;

	__asm__ volatile(
		"trap #13\n\tfmove.l #3,%%fp0\n\t"
		"fmove.l #5,%%fp0\n\t"
		"trap #13\n\tfmove.l %%fp0,%0\n\t"
		: "=d" (r) : : "memory");
	return r;
}

/* FTRAPF (never traps) through fpu_emu: the emulator leaves FTRAPcc out */
static long emu_ftrapf(void)
{
	__asm__ volatile(
		"trap #13\n"
		".globl t_ftrapf\nt_ftrapf:\t.word 0xf27c,0x0000\n\t"
		: : : "memory");
	return 0;
}

/* fmove.p fp0,(a0){#0}: packed decimal store, left out of the emulator */
static long emu_fmovep(void)
{
	char buf[16] __attribute__((aligned(4)));

	__asm__ volatile(
		"move.l %0,%%a0\n\t"
		"trap #13\n"
		".globl t_fmovep\nt_fmovep:\t.word 0xf210,0x6c00\n\t"
		: : "r" (buf) : "a0", "memory");
	return 0;
}

/* fsave -(sp) through fpu_emu: not a cpid 1 general instruction */
static long emu_fsave(void)
{
	__asm__ volatile(
		"trap #13\n"
		".globl t_fsave\nt_fsave:\t.word 0xf327\n\t"
		: : : "memory");
	return 0;
}

/* fsin.x fp0,fp0 through fpu_emu: not computed, SIGILL (was fp0 = fp0) */
static long emu_fsin(void)
{
	__asm__ volatile(
		"trap #13\n\tfmove.l #2,%%fp0\n\t"
		"trap #13\n"
		".globl t_fsin\nt_fsin:\t.word 0xf200,0x000e\n\t"
		: : : "memory");
	return 0;
}

/* fetox.l #1,fp0 through fpu_emu (an <ea> source, the immediate) */
static long emu_fetox(void)
{
	__asm__ volatile(
		"trap #13\n"
		".globl t_fetox\nt_fetox:\t.word 0xf23c,0x4010,0x0000,0x0001\n\t"
		: : : "memory");
	return 0;
}

/* flogn.x (a0)+,fp0 through fpu_emu: SIGILL with %a0 not yet advanced */
static char flogn_buf[12] __attribute__((aligned(4)));
static long emu_flogn(void)
{
	__asm__ volatile(
		"move.l %0,%%a0\n\t"
		"trap #13\n"
		".globl t_flogn\nt_flogn:\t.word 0xf218,0x4814\n\t"
		: : "r" (flogn_buf) : "a0", "memory");
	return 0;
}

/* fsincos.x fp0,fp2:fp1 through fpu_emu */
static long emu_fsincos(void)
{
	__asm__ volatile(
		"trap #13\n"
		".globl t_fsincos\nt_fsincos:\t.word 0xf200,0x00b2\n\t"
		: : : "memory");
	return 0;
}

/* reserved opmode 0x05 (fp0,fp0) through fpu_emu: was a silent fmove */
static long emu_fres05(void)
{
	__asm__ volatile(
		"trap #13\n"
		".globl t_fres05\nt_fres05:\t.word 0xf200,0x0005\n\t"
		: : : "memory");
	return 0;
}

/* fmovecr #0x32 (1.0),fp0 keeps a ROM offset in the opmode field (0x32
 * would be an FSINCOS): it must still be emulated */
static long emu_fmovecr(void)
{
	long r;

	__asm__ volatile(
		"trap #13\n\t.word 0xf200,0x5c32\n\t"
		"trap #13\n\tfmove.l %%fp0,%0\n\t"
		: "=d" (r) : : "memory");
	return r;
}

/* cpid 7 general instruction: QEMU raises line F, the real vector takes
 * it to fpu_emu as on a 68030 without FPU */
static long native_cpid7(void)
{
	__asm__ volatile(
		".globl t_cpid7\nt_cpid7:\t.word 0xfe00,0x0000\n\t"
		: : : "memory");
	return 0;
}

static const struct {
	const char *name;
	long (*fn)(void);
	long want;		/* result when no signal is expected */
	int want_sig, want_code;
	const char *insn;	/* instruction expected to fault */
	const char *a0;		/* %a0 expected in the signal frame */
} cases[] = {
	{ "emu fadd 3+4",         emu_fadd,     7,  0, 0, 0 },
	{ "emu fsqrt 144",        emu_fsqrt,    12, 0, 0, 0 },
	{ "emu regs apart from hw", emu_separate, 3, 0, 0, 0 },
	{ "emu ftrapf",           emu_ftrapf,   0, SIGILL, ILL_ILLOPC, t_ftrapf },
	{ "emu fmove.p",          emu_fmovep,   0, SIGILL, ILL_ILLOPC, t_fmovep },
	{ "emu fsave -(sp)",      emu_fsave,    0, SIGILL, ILL_PRVOPC, t_fsave },
	{ "native cpid 7 0xfe00", native_cpid7, 0, SIGILL, ILL_ILLOPC, t_cpid7 },
	{ "emu fsin fp0",         emu_fsin,     0, SIGILL, ILL_ILLOPC, t_fsin },
	{ "emu fetox #1",         emu_fetox,    0, SIGILL, ILL_ILLOPC, t_fetox },
	{ "emu flogn (a0)+",      emu_flogn,    0, SIGILL, ILL_ILLOPC, t_flogn, flogn_buf },
	{ "emu fsincos",          emu_fsincos,  0, SIGILL, ILL_ILLOPC, t_fsincos },
	{ "emu reserved 0x05",    emu_fres05,   0, SIGILL, ILL_ILLOPC, t_fres05 },
	{ "emu fmovecr 1.0",      emu_fmovecr,  1,  0, 0, 0 },
};

int main(void)
{
	struct sigaction sa;
	int i, fails = 0;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_sig;
	sa.sa_flags = SA_SIGINFO | SA_NODEFER;
	sigaction(SIGILL, &sa, NULL);
	sigaction(SIGALRM, &sa, NULL);
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGFPE, &sa, NULL);
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("fpu-emu-test: start\n");

	for (i = 0; i < (int)(sizeof(cases) / sizeof(cases[0])); i++) {
		static volatile long res;
		unsigned long at = (unsigned long)cases[i].insn;
		const char *verdict;

		got_sig = got_code = 0;
		got_addr = got_pc = got_a0 = 0;
		res = -1;
		alarm(2);
		if (!sigsetjmp(env, 1))
			res = cases[i].fn();
		alarm(0);

		if (got_sig == SIGALRM)
			verdict = "FAIL (TIMEOUT: no signal, still trapping)";
		else if (cases[i].want_sig == 0)
			verdict = !got_sig && res == cases[i].want ? "PASS" : "FAIL";
		else
			verdict = got_sig == cases[i].want_sig &&
				  got_code == cases[i].want_code &&
				  got_addr == at && got_pc == at &&
				  (!cases[i].a0 ||
				   got_a0 == (unsigned long)cases[i].a0) ? "PASS" : "FAIL";
		if (verdict[0] == 'F')
			fails++;
		printf("%-22s insn %08lx sig %2d code %d addr %08lx pc %08lx res %ld -> %s\n",
		       cases[i].name, at, got_sig, got_code, got_addr, got_pc, res, verdict);
	}
	printf("fpu-emu-test: %d failed\n", fails);
	printf("fpu-emu-test: done\n");
	sync();
	reboot(RB_POWER_OFF);
	return 0;
}
