/*
 * Run inside an m68k Linux test guest with the Mac personality.
 * m68k-linux-gnu-g++ -m68030 -O2 -Wall -static -o fpe-test tools/speed/fpe-frame-test.cpp
 *
 * Exercise the same frame builder as MacBox without loading a Mac ROM.
 * Register an alternate signal stack so Linux cannot overwrite guest state.
 */
#include "../../macbox/basilisk/fpe_frame.h"
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <unistd.h>

constexpr uint32_t base = 0x100000, top = base + 0x10000;
constexpr uint32_t ram = top + 0x1000, end = ram + 0x1000, handler = base + 0x300;
static unsigned failures, cases;
alignas(16) static unsigned char signal_stack[32768];

// Read longs as two words to check even but non-longword-aligned frames.
static uint16_t word(uint32_t p)
{
	return *(volatile uint16_t *)(uintptr_t)p;
}

static uint32_t longword(uint32_t p)
{
	return (uint32_t(word(p)) << 16) | word(p + 2);
}

static bool frame_matches(uint32_t sp, uint16_t sr, uint32_t pc,
                          uint16_t fv, uint32_t addr)
{
	return word(sp) == sr && longword(sp + 2) == pc &&
	       word(sp + 6) == fv && (!(fv >> 12) || longword(sp + 8) == addr);
}

struct Input {
	int code = FPE_INTDIV;
	uint32_t fv = 0x2014, addr = base + 4, extra = base + 4, pc = base + 6;
	uint32_t sp = top, target = handler;
	uint16_t sr = 0x2300;
};

static void check(const char *label, bool accept, Input in)
{
	ucontext_t uc = {}, expected;
	auto *g = uc.uc_mcontext.gregs;
	g[R_PC] = in.pc;
	g[R_A7] = in.sp;
	g[R_PS] = 0x801f;
	g[R_D1] = 0x7401;
	uc.__glibc_reserved1[54] = in.fv;
	uc.__glibc_reserved1[55] = in.extra;
	memcpy(&expected, &uc, sizeof uc);
	uint32_t frame_sp = in.sp - ((in.fv >> 12) ? 12 : 8);
	if (accept) {
		expected.uc_mcontext.gregs[R_PC] = in.target;
		expected.uc_mcontext.gregs[R_A7] = frame_sp;
	}
	memset((void *)(top - 32), 0x66, 64);
	uint16_t vector = 0xdead;
	bool accepted = macbox_arithmetic_frame(in.code, in.addr, &uc, end, ram,
	                                        in.sr, in.target, vector);
	bool good = accepted == accept && !memcmp(&uc, &expected, sizeof uc);
	if (accept) {
		good = good && vector == (in.fv & 0xfff) &&
		       frame_matches(frame_sp, in.sr | 0x1f, in.pc, in.fv, in.addr) &&
		       word(frame_sp - 2) == 0x6666 && word(in.sp) == 0x6666;
	} else {
		good = good && vector == 0xdead;
		for (unsigned p = top - 32; p < top + 32; p += 2)
			good = good && word(p) == 0x6666;
	}
	if (!good) {
		printf("FAIL %s\n", label);
		failures++;
	}
	cases++;
}

static void synthetic()
{
	check("divide", true, {});
	check("word aligned CHK", true, {.code = FPE_INTOVF, .fv = 0x2018, .sp = top - 2});
	check("TRAPV", true, {.code = FPE_INTOVF, .fv = 0x201c});
	const int fp[] = {FPE_FLTINV,FPE_FLTRES,FPE_FLTDIV,FPE_FLTUND,FPE_FLTINV,FPE_FLTOVF,FPE_FLTINV};
	for (unsigned i = 0; i < 7; ++i)
		check("floating point", true, {.code = fp[i], .fv = 0xc0 + i * 4, .addr = base + 6});
	check("wrong FP PC", false, {.code = FPE_FLTINV, .fv = 0xd0});
	check("wrong FP code", false, {.code = FPE_FLTDIV, .fv = 0xd0, .addr = base + 6});
	check("unknown format", false, {.code = FPE_FLTINV, .fv = 0x30d0, .addr = base + 6});
	check("floating divide", false, {.code = FPE_FLTDIV});
	check("floating overflow", false, {.code = FPE_FLTOVF, .fv = 0x2018});
	check("external signal", false, {.code = SI_USER});
	check("mismatched code", false, {.code = FPE_INTOVF});
	check("mismatched vector", false, {.fv = 0x2018});
	check("mismatched extra", false, {.extra = base + 2});
	check("short frame", false, {.fv = 0x14});
	check("odd PC", false, {.pc = base + 7});
	check("PC at end", false, {.addr = end - 2, .extra = end - 2, .pc = end});
	check("PC equal", false, {.pc = base + 4});
	check("PC behind", false, {.pc = base + 2});
	check("oversize instruction", false, {.pc = base + 28});
	check("odd fault", false, {.addr = base + 1, .extra = base + 1});
	check("low fault", false, {.addr = 0x60, .extra = 0x60, .pc = 0x62});
	check("host address", false, {.addr = 0x80000000, .extra = 0x80000000, .pc = 0x80000002});
	check("null vector", false, {.target = 0});
	check("odd handler", false, {.target = handler + 1});
	check("handler at end", false, {.target = end});
	check("low stack", false, {.sp = 0xffe});
	check("odd stack", false, {.sp = top - 1});
	check("stack in ROM", false, {.sp = ram + 2});
	check("virtual user", false, {.sr = 0});
	printf("Synthetic frames %u, failures %u\n", cases, failures);
}

// Save the Linux stack pointer on the guest stack, enter a short guest
// routine, and restore the host stack after it returns to us with RTS.
extern "C" int enter(uint32_t sp, uint32_t pc);
asm(".text\n"
    ".globl enter\n"
    "enter:\n"
    "movel %sp@(4),%a0\n"
    "movel %sp@(8),%a1\n"
    "movel %sp,%a0@-\n"
    "movel %a0,%sp\n"
    "jsr %a1@\n"
    "movel %sp@,%sp\n"
    "rts\n");

static volatile sig_atomic_t caught;
static void fpe(int, siginfo_t *si, void *raw)
{
	auto *uc = static_cast<ucontext_t *>(raw);
	auto *g = uc->uc_mcontext.gregs;
	uint32_t pc = g[R_PC], addr = (uint32_t)si->si_addr, sp = g[R_A7];
	uint16_t vector = 0, sr = 0x2000 | (g[R_PS] & 0x1f);
	if (caught || sp != top - 8 ||
	    !macbox_arithmetic_frame(si->si_code, addr, uc, end, ram, 0x2000,
	                             handler, vector))
		_exit(51);
	if ((uint32_t)g[R_A7] != sp - 12 || (uint32_t)g[R_PC] != handler ||
	    !frame_matches(sp - 12, sr, pc, 0x2000 | vector, addr) ||
	    pc != addr + 2 || addr != base + 4 + 8 * (vector - 0x14u))
		_exit(52);
	caught = vector;
}

int main()
{
	setvbuf(stdout, nullptr, _IOLBF, 0);
	void *p = mmap((void *)base, ram - base, PROT_READ | PROT_WRITE,
	               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (p != (void *)base) {
		perror("guest memory");
		return 2;
	}
	// Each guest routine faults on the third word. RTE must resume at
	// MOVEQ #42,D0 and then RTS with exactly the original stack pointer.
	const uint16_t code[][5] = {
		{0x7200, 0x7011, 0x80c1, 0x702a, 0x4e75}, // DIVU.W D1,D0
		{0x7200, 0x7001, 0x4181, 0x702a, 0x4e75}, // CHK.W D1,D0
		{0x707f, 0x5200, 0x4e76, 0x702a, 0x4e75}, // TRAPV after ADDQ.B
	};
	for (unsigned i = 0; i < 3; i++)
		memcpy((void *)(base + 32 * i), code[i], sizeof code[i]);
	*(uint16_t *)handler = 0x4e73; // RTE
	if (mprotect(p, 4096, PROT_READ | PROT_EXEC))
		return 3;
	__builtin___clear_cache((char *)base, (char *)(base + 4096));
	stack_t stack = {};
	stack.ss_sp = signal_stack;
	stack.ss_size = sizeof signal_stack;
	if (sigaltstack(&stack, nullptr))
		return 4;
	struct sigaction sa = {};
	sa.sa_sigaction = fpe;
	sa.sa_flags = SA_ONSTACK | SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGFPE, &sa, nullptr))
		return 5;

	synthetic();
	// First word contains supervisor SR and pending levels. Word 5
	// counts privileged instructions in the Mac personality ABI.
	alignas(4) static uint32_t cpu[16] = {0x20000000};
	constexpr int macos = 0x4d61634f, enable = 1, disable = 2;
	for (unsigned flags = 0x07; flags <= 0x17; flags += 0x10) {
		if (prctl(macos, enable, (unsigned long)cpu, flags, 0)) {
			perror("enable Mac personality");
			return 6;
		}
		for (unsigned i = 0; i < 3; i++) {
			caught = 0;
			uint32_t before = cpu[5];
			int result = enter(top, base + i * 32);
			printf("%s vector %02x, RTE count %u, result %d\n",
			       flags & 0x10 ? "assembly" : "C", (unsigned)caught,
			       cpu[5] - before, result);
			if (result != 42 || (unsigned)caught != 0x14 + 4 * i || cpu[5] != before + 1)
				failures++;
		}
		if (prctl(macos, disable, 0, 0, 0))
			return 7;
	}
	printf("%s, %u failures\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
