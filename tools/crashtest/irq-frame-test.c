// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * irq-frame-test.c - can a timer signal handler move the PC, as macbox's
 * SIG_IRQ handler does to enter the Mac's level-1 interrupt handler
 * (main_macbox.cpp sigirq_handler), whatever exception the signal arrives
 * on? Runs on any m68k Linux, no Mac ROM or personality needed.
 *
 *   docker run --rm -v "$PWD":/src -w /src apple-linux-build \
 *     m68k-linux-gnu-gcc -m68030 -O2 -Wall -static \
 *     -o out/irq-frame-test tools/crashtest/irq-frame-test.c
 *   irq-frame-test [ROUNDS]
 *
 * A 1 ms interval timer sends SIGALRM while the program touches fresh
 * anonymous pages, so many signals come back from a page fault. On a
 * 68020 or 68030 that is a bus error, and Linux saves its format $A or $B
 * frame for the return. The handler records the saved format and moves
 * the PC to a landing function:
 *
 *   keep  format 0, $A and $B (macbox before the fix)
 *   fix   only where macbox_frame_redirectable() (buserr_frame.h) allows
 *
 * A move that RTE ignores is counted as "lost": the touching loop finds the
 * handler's flag still set. A real 68030 is expected to lose the moves on
 * $A/$B with "keep"; that is the IIcx crash (macbox pushed the Mac's
 * interrupt frame, the PC move was lost, the next RTS popped the frame).
 * Snow and QEMU restart every frame at the PC and lose none. "fix" must
 * lose none anywhere: the program exits 1 if it does. Format $9 frames
 * (68882 mid-instruction) are only counted, never moved.
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/time.h>
#include "../../macbox/basilisk/buserr_frame.h"

static const int format_slot = 216 / 4;		// as fpe_frame.h mac_format_slot
enum { PAGES = 128, PAGE = 4096 };

static int fix;
static volatile int pending;			// a move the handler made, not yet landed
static volatile unsigned seen[16], moved[16], landed, lost;
static volatile unsigned page;			// progress of the touching loop
static volatile int in_loop;			// moves only into the loop, not mmap()
static sigjmp_buf back;

static void landing(void)
{
	pending = 0;
	landed++;
	siglongjmp(back, 1);
}

static void alarm_handler(int sig, siginfo_t *si, void *ctx)
{
	(void)sig; (void)si;
	ucontext_t *uc = ctx;
	uint32_t fv = uc->__glibc_reserved1[format_slot];
	unsigned format = (fv >> 12) & 15;
	seen[format]++;
	if (pending || !in_loop)	// still in the handler's previous move
		return;
	int move = fix ? macbox_frame_redirectable(fv) : (format == 0 || format == 0xa || format == 0xb);
	if (!move)
		return;
	moved[format]++;
	pending = 1;
	uc->uc_mcontext.gregs[R_PC] = (greg_t)(uintptr_t)landing;
}

static void touch_pages(unsigned rounds)
{
	for (unsigned r = 0; r < rounds; r++) {
		volatile char *p = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
		                        MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		if (p == MAP_FAILED) {
			perror("irq-frame-test: mmap");
			exit(2);
		}
		page = 0;
		sigsetjmp(back, 1);	// a landed move comes back here
		in_loop = 1;
		while (page < PAGES) {
			p[page * PAGE + (page & 63) * 4] = 1;	// first touch: a page fault
			if (pending) {	// the handler moved the PC; it did not land
				lost++;
				pending = 0;
			}
			page++;
		}
		in_loop = 0;
		munmap((void *)p, PAGES * PAGE);
	}
}

int main(int argc, char **argv)
{
	unsigned rounds = argc > 1 ? (unsigned)atoi(argv[1]) : 100;
	setvbuf(stdout, NULL, _IONBF, 0);

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = alarm_handler;
	sa.sa_flags = SA_SIGINFO | SA_RESTART;
	sigaction(SIGALRM, &sa, NULL);
	struct itimerval it = {{0, 1000}, {0, 1000}};
	setitimer(ITIMER_REAL, &it, NULL);

	int failures = 0;
	for (fix = 0; fix < 2; fix++) {
		memset((void *)seen, 0, sizeof seen);
		memset((void *)moved, 0, sizeof moved);
		landed = lost = 0;
		pending = 0;
		touch_pages(rounds);
		unsigned busy = seen[0xa] + seen[0xb] + seen[0x9];
		int bad = fix && lost;
		failures += bad;
		printf("irq-frame-test: %-4s %u page faults, signals on format 0 %u, $A %u, $B %u, $9 %u, "
		       "other %u; moved 0:%u $A:%u $B:%u other:%u, landed %u, lost %u%s\n",
		       fix ? "fix" : "keep", rounds * PAGES, seen[0], seen[0xa], seen[0xb], seen[0x9],
		       seen[1] + seen[2] + seen[3] + seen[4] + seen[7], moved[0], moved[0xa], moved[0xb],
		       moved[1] + moved[2] + moved[3] + moved[4] + moved[7],
		       landed, lost, bad ? " FAIL" : lost ? " (moves lost: this CPU continues $A/$B frames)" : "");
		if (!busy)
			printf("irq-frame-test: %-4s no signal arrived on a $A/$B/$9 frame: "
			       "this CPU restarts its faults (68040, QEMU, Snow), or try more rounds\n", fix ? "fix" : "keep");
	}
	printf("irq-frame-test: %s, %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
