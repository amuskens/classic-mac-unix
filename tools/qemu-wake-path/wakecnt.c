/*
 * wakecnt - the guest half of wakepath: a computing loop with and without
 * a waker that loops on poll(NULL, 0, T), in windows the wakepath plugin
 * counts (see README.md). The same shape as tools/speed/wake-probe.c's
 * reg load, made to be counted in QEMU, not timed.
 *
 * Copyright (C) 2026 Anders Muskens. GPL version 2 or later.
 *
 * usage: wakecnt [-n WAKES] [-t MS] [-k thread,proc,...] [-r ROUNDS] [-W KB] [-P PAGES]
 * -W and -P make the waker read KB from a 64 KB buffer, or one word in
 * each of PAGES pages, after each wake, as wake-probe's -W and -P do.
 * Each round runs: control, then each waker kind, then a control. A
 * control spins for as many loop iterations as the last waker arm took.
 * Windows: 1 control, 3 thread, 5 proc (plugin labels 0, 2, 4).
 *
 * Build: m68k-linux-gnu-gcc -m68040 -O2 -static -pthread -o wakecnt wakecnt.c
 */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/wait.h>

#define MARK(c) asm volatile(".short 0x2e3c,0x5741," #c : : : "d7", "memory")

static void spin(unsigned long n)
{
	asm volatile("1: subql #1,%0\n\tbnes 1b" : "+d"(n));
}

static volatile int *done;
static int wakes = 500, tms = 20, waker_kb, waker_pages;
static char waker_buf[65536] __attribute__((aligned(4096)));
static char *page_buf;
static volatile unsigned sink;

static void *waker(void *p)
{
	unsigned off = 0, sum = 0;
	for (int w = 1; w <= wakes; w++) {
		poll(NULL, 0, tms);
		if (waker_kb) {
			unsigned n = waker_kb * 1024, i;
			for (i = 0; i < n; i += 4)
				sum += *(volatile unsigned *)(waker_buf + ((off + i) & (sizeof waker_buf - 4)));
			off += n;
		}
		if (waker_pages) {
			unsigned at = (unsigned)(w * 16) & 4092;
			for (int pg = 0; pg < waker_pages; pg++)
				sum += *(volatile unsigned *)(page_buf + pg * 4096 + at);
		}
	}
	sink = sum;
	*done = 1;
	return NULL;
}

static double now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec * 1e-9;
}

#define CHUNK 5000

int main(int argc, char **argv)
{
	int rounds = 1, opt;
	const char *kinds = "thread,proc";
	while ((opt = getopt(argc, argv, "n:t:k:r:W:P:")) != -1) {
		if (opt == 'n') wakes = atoi(optarg);
		else if (opt == 't') tms = atoi(optarg);
		else if (opt == 'k') kinds = optarg;
		else if (opt == 'r') rounds = atoi(optarg);
		else if (opt == 'W') waker_kb = atoi(optarg);
		else if (opt == 'P') waker_pages = atoi(optarg);
	}
	memset(waker_buf, 2, sizeof waker_buf);
	if (waker_pages) {
		page_buf = mmap(NULL, waker_pages * 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		memset(page_buf, 3, waker_pages * 4096);
	}
	done = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	MARK(0);
	spin(2000000);
	unsigned long chunks = (unsigned long)wakes * tms * 15625 / 1000 / (2 * CHUNK / 1000);
	for (int r = 0; r < rounds; r++) {
		for (int arm = 0; arm < 4; arm++) {
			const char *kind = arm == 0 || arm == 3 ? "control" : arm == 1 ? "thread" : "proc";
			if (arm == 1 || arm == 2) {
				if (!strstr(kinds, kind))
					continue;
			}
			double t0 = now();
			unsigned long c = 0;
			if (arm == 0 || arm == 3) {
				MARK(1);
				for (c = 0; c < chunks; c++)
					spin(CHUNK);
				MARK(2);
			} else if (arm == 1) {
				pthread_t th;
				*done = 0;
				pthread_create(&th, NULL, waker, NULL);
				MARK(3);
				while (!*done) {
					spin(CHUNK);
					c++;
				}
				MARK(4);
				pthread_join(th, NULL);
			} else {
				*done = 0;
				pid_t p = fork();
				if (p == 0) {
					waker(NULL);
					_exit(0);
				}
				MARK(5);
				while (!*done) {
					spin(CHUNK);
					c++;
				}
				MARK(6);
				waitpid(p, NULL, 0);
			}
			if (arm == 1 || arm == 2)
				chunks = c;
			printf("round %d %s chunks %lu wakes %d T %d elapsed %.3f\n", r, kind, c,
			       arm == 1 || arm == 2 ? wakes : 0, tms, now() - t0);
			fflush(stdout);
		}
	}
	return 0;
}
