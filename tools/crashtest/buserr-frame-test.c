// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * buserr-frame-test.c - does a SIGSEGV handler that moves the PC, as macbox
 * does for a Mac bus error (main_macbox.cpp mac_bus_error), get to the new
 * PC on this CPU? Runs on any m68k Linux, no Mac ROM or personality needed.
 *
 *   docker run --rm -v "$PWD":/src -w /src apple-linux-build \
 *     m68k-linux-gnu-gcc -m68030 -O2 -Wall -static \
 *     -o out/buserr-frame-test tools/crashtest/buserr-frame-test.c
 *
 * Each case reads or writes an unmapped address. The handler sets the PC
 * to a landing function and returns. "keep" leaves Linux's saved frame
 * format alone (macbox before the fix); "fix" passes it through
 * macbox_buserr_formatvec (buserr_frame.h). If the same access faults
 * again, the handler counts it, and after 5 faults it applies the fix so
 * that the test can go on. A real 68030 is expected to fault again with
 * "keep" (RTE from format $A/$B reruns the data cycle). An emulator that
 * restarts the instruction from the frame's PC, such as Snow or QEMU's 040,
 * lands after one fault either way. "fix" must land after one fault
 * everywhere: the program exits 1 if it does not.
 *
 * As /init (pid 1) it mounts devtmpfs, writes to /dev/console and then
 * waits forever, for a bare test root disk in Snow (docs/se30-boot.md).
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <ucontext.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include "../../macbox/basilisk/buserr_frame.h"

static const int format_slot = 216 / 4;		// as fpe_frame.h mac_format_slot
static int cpu_type = 4, fix;
static volatile int faults;
static volatile uint32_t first_fv, first_addr;
static sigjmp_buf back;

static void landing(void)
{
	siglongjmp(back, 1);
}

static void segv(int sig, siginfo_t *si, void *ctx)
{
	(void)sig;
	ucontext_t *uc = ctx;
	if (faults++ == 0) {
		first_fv = uc->__glibc_reserved1[format_slot];
		first_addr = (uint32_t)(uintptr_t)si->si_addr;
	}
	uc->uc_mcontext.gregs[R_PC] = (greg_t)(uintptr_t)landing;
	if (fix || faults >= 5)
		uc->__glibc_reserved1[format_slot] =
			macbox_buserr_formatvec(uc->__glibc_reserved1[format_slot], cpu_type);
}

static void read_long(void)
{
	uint32_t v;
	__asm__ volatile("move.l (%1),%0" : "=d"(v) : "a"(0xd0000000u) : "memory");
}

static void read_byte(void)
{
	uint32_t v = 0;
	__asm__ volatile("move.b (%1),%0" : "+d"(v) : "a"(0xd0000001u) : "memory");
}

static void write_long(void)
{
	__asm__ volatile("move.l %0,(%1)" : : "d"(0x12345678u), "a"(0xd0000000u) : "memory");
}

// a faulting read with a dependent instruction right after it
static void read_indirect(void)
{
	uint32_t v;
	__asm__ volatile("move.l (%1),%0\n\tadd.l #1,%0" : "=d"(v) : "a"(0xd0000004u) : "memory");
}

static int detect_cpu(void)
{
	char line[128];
	FILE *f = fopen("/proc/cpuinfo", "r");
	int cpu = 4;
	if (!f)
		return cpu;
	while (fgets(line, sizeof line, f))
		if (!strncmp(line, "CPU:", 4)) {
			if (strstr(line, "68020")) cpu = 2;
			else if (strstr(line, "68030")) cpu = 3;
			else if (strstr(line, "68060")) cpu = 6;
			break;
		}
	fclose(f);
	return cpu;
}

int main(void)
{
	if (getpid() == 1) {
		mkdir("/dev", 0755);
		mkdir("/proc", 0755);
		mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
		mount("proc", "/proc", "proc", 0, NULL);
		int fd = open("/dev/console", O_RDWR);
		if (fd >= 0) {
			dup2(fd, 0); dup2(fd, 1); dup2(fd, 2);
		}
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	cpu_type = detect_cpu();
	printf("buserr-frame-test: CPUType %d\n", cpu_type);

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = segv;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);

	static const struct { const char *name; void (*fn)(void); } cases[] = {
		{"read long", read_long}, {"read byte", read_byte},
		{"write long", write_long}, {"read then add", read_indirect},
	};
	int failures = 0;
	for (fix = 0; fix < 2; fix++)
		for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
			faults = 0;
			first_fv = first_addr = 0;
			int landed = sigsetjmp(back, 1);
			if (!landed)
				cases[i].fn();
			int bad = fix && (!landed || faults != 1);
			failures += bad;
			printf("buserr-frame-test: %-4s %-13s format/vector %04x addr %08x faults %d %s%s\n",
			       fix ? "fix" : "keep", cases[i].name, (unsigned)first_fv, (unsigned)first_addr,
			       faults, landed ? "landed" : "fell through",
			       bad ? " FAIL" : faults > 1 ? " (fault repeated)" : "");
		}
	printf("buserr-frame-test: %s, %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	if (getpid() == 1) {
		sync();
		for (;;)
			pause();
	}
	return failures != 0;
}
