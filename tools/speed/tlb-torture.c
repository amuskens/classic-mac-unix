// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * ATC flush torture for patch 0099 (68040 ranged TLB flush): every change
 * to a mapping must be seen at once, whether the kernel flushed one page
 * or the whole ATC.  Loops for N seconds (default 10) over:
 *  - mprotect(PROT_NONE) on 1..40 pages of a touched region: every page
 *    in the range must fault (SIGSEGV), every page outside must not;
 *  - munmap + mmap of the same range: fresh zero pages, not the old data;
 *  - mremap of a few pages to a new place and back.
 * Ranges straddle the 32-page default threshold on both sides.
 * Runs anywhere (host as a sanity check; m68k under QEMU or a Quadra).
 * usage: tlb-torture [SECONDS]
 */
#define _GNU_SOURCE
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static sigjmp_buf jb;
static volatile int faults;
static void on_segv(int sig) { faults++; siglongjmp(jb, 1); }

static int probe(volatile uint32_t *p)	/* 1 if the read faults */
{
	if (sigsetjmp(jb, 1))
		return 1;
	(void)*p;
	return 0;
}

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(int argc, char **argv)
{
	const long pg = sysconf(_SC_PAGESIZE);
	const int npages = 80;
	double end = now() + (argc > 1 ? atof(argv[1]) : 10);
	unsigned long rounds = 0, bad = 0;
	struct sigaction sa;
	uint8_t *base, *spare;

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_segv;
	sa.sa_flags = SA_NODEFER;
	sigaction(SIGSEGV, &sa, NULL);
	sigaction(SIGBUS, &sa, NULL);
	base = mmap(NULL, npages * pg, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (base == MAP_FAILED) { perror("mmap"); return 2; }
	spare = mmap(NULL, 8 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (spare == MAP_FAILED) { perror("mmap"); return 2; }
	srand(4711);
	while (now() < end) {
		int first = rand() % (npages - 41), n = 1 + rand() % 40, i;

		/* touch everything so the ATC holds the translations */
		for (i = 0; i < npages; i++)
			*(volatile uint32_t *)(base + i * pg) = (uint32_t)(rounds * 131 + i);
		mprotect(base + first * pg, n * pg, PROT_NONE);
		for (i = 0; i < npages; i++) {
			int f = probe((volatile uint32_t *)(base + i * pg));
			int want = i >= first && i < first + n;
			if (f != want) {
				if (bad++ < 10)
					printf("round %lu: page %d of [%d,+%d) %s\n", rounds, i, first, n,
					       f ? "faulted, should not" : "readable after PROT_NONE");
			}
		}
		mprotect(base + first * pg, n * pg, PROT_READ | PROT_WRITE);

		/* munmap + mmap: the old contents must be gone */
		if (munmap(base + first * pg, n * pg) ||
		    mmap(base + first * pg, n * pg, PROT_READ | PROT_WRITE,
			 MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) != base + first * pg) {
			perror("remap"); return 2;
		}
		for (i = first; i < first + n; i++)
			if (*(volatile uint32_t *)(base + i * pg) != 0) {
				if (bad++ < 10)
					printf("round %lu: page %d kept old data after munmap+mmap\n", rounds, i);
			}

		/* mremap a few pages away (to a reserved spare range) and back */
		if (n <= 8) {
			uint8_t *to = mremap(base + first * pg, n * pg, n * pg,
					     MREMAP_MAYMOVE | MREMAP_FIXED, spare);
			if (to == spare) {
				*(volatile uint32_t *)to = 0xfeed0000u + n;
				if (!probe((volatile uint32_t *)(base + first * pg))) {
					if (bad++ < 10)
						printf("round %lu: old place still readable after mremap\n", rounds);
				}
				if (mremap(to, n * pg, n * pg, MREMAP_MAYMOVE | MREMAP_FIXED, base + first * pg)
				    == MAP_FAILED) { perror("mremap back"); return 2; }
				/* the spare range is a hole now: reserve it again */
				if (mmap(spare, 8 * pg, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
					 -1, 0) != spare) { perror("spare"); return 2; }
				if (*(volatile uint32_t *)(base + first * pg) != 0xfeed0000u + n && bad++ < 10)
					printf("round %lu: data lost in mremap\n", rounds);
			}
		}
		rounds++;
	}
	printf("tlb-torture: %lu rounds, %d faults taken, %lu errors: %s\n", rounds, faults, bad,
	       bad ? "FAILED" : "passed");
	return bad != 0;
}
