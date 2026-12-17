/*
 * nubuspt-probe - test the NuBus passthrough device (/dev/nubus-pt-<slot>)
 * from Linux, without macbox. docs/nubus-passthrough.md.
 *
 *   nubuspt-probe SLOT              map the slot at 0xFs000000 and check the
 *                                   card's declaration ROM (format block,
 *                                   CRC, board name)
 *   nubuspt-probe SLOT berr OFFSET  read slot base + OFFSET (hex) and report
 *                                   the SIGBUS a NuBus timeout gives
 *   nubuspt-probe SLOT vbl N        QEMU nubus-macfb test card only: enable
 *                                   its VBL interrupt and take N interrupts
 *                                   through read()/write() as macbox does
 *   nubuspt-probe SLOT hold SECS    QEMU test card only: enable VBL, take one
 *                                   interrupt and then neither clear the card
 *                                   nor unmask the slot for SECS seconds, so
 *                                   the card holds its /NMRQ line low (a Mac
 *                                   with interrupts off, or a driver that
 *                                   never acknowledges). Other slots must keep
 *                                   getting their interrupts meanwhile.
 *   nubuspt-probe SLOT vblon        QEMU test card only: turn its VBL
 *                                   interrupt on and leave it on, as Mac OS
 *                                   can leave a card before Linux boots
 *   nubuspt-probe SLOT pending      unmask without touching the card and
 *                                   wait 2 s for an interrupt: after vblon
 *                                   the line is already low, so no new edge
 *                                   comes and only the kernel's slot poll
 *                                   (patch 0051, via.c) can deliver it
 *
 * Built static for m68k by scripts/build-in-container.sh, like every macbox/<name>.c.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif
#define SLOT_SIZE 0x01000000u

static volatile uint8_t *base;
static sigjmp_buf jb;
static volatile void *fault_addr;

static void on_bus(int sig, siginfo_t *si, void *uc)
{
	fault_addr = si->si_addr;
	siglongjmp(jb, sig);
}

static uint32_t rd32(uint32_t off)
{
	return (uint32_t)base[off] << 24 | base[off + 1] << 16 | base[off + 2] << 8 | base[off + 3];
}

/* 24-bit signed offset in a directory entry, relative to the entry */
static uint32_t ent_target(uint32_t ent)
{
	int32_t off = (int32_t)(rd32(ent) << 8) >> 8;
	return ent + off;
}

static int find(uint32_t dir, int id, uint32_t *ent)
{
	for (int i = 0; i < 64; i++, dir += 4) {
		int rid = base[dir];
		if (rid == 0xff)
			return 0;
		if (rid == id) {
			*ent = dir;
			return 1;
		}
	}
	return 0;
}

static int check_rom(void)
{
	uint32_t top = SLOT_SIZE;
	int lanes = base[top - 1];
	printf("byte lanes %02x\n", lanes);
	if (lanes != 0x0f) {
		printf("only 4-lane ROMs are parsed by this tool\n");
		return 0;
	}
	uint32_t fb = top - 20;
	uint32_t pattern = rd32(top - 6), len = rd32(fb + 4), crc = rd32(fb + 8);
	printf("format block at %08x: length %u, CRC %08x, rev %u, format %u, test pattern %08x %s\n",
	       (unsigned)((uint32_t)(uintptr_t)base + fb), len, crc, base[fb + 12], base[fb + 13], pattern,
	       pattern == 0x5a932bc7 ? "(ok)" : "(BAD)");
	if (pattern != 0x5a932bc7 || len > SLOT_SIZE || len < 20)
		return 1;
	uint32_t sum = 0;
	for (uint32_t i = top - len; i < top; i++) {
		uint8_t b = (i >= fb + 8 && i < fb + 12) ? 0 : base[i];
		sum = (sum << 1 | sum >> 31) + b;
	}
	printf("CRC computed %08x %s\n", sum, sum == crc ? "(ok)" : "(MISMATCH)");
	uint32_t dir = ent_target(fb), ent, board, sub;
	if (find(dir, 1, &ent)) {
		board = ent_target(ent);
		if (find(board, 2, &sub))
			printf("board name: \"%s\"\n", (const char *)(base + ent_target(sub)));
	}
	for (uint32_t e = dir; base[e] != 0xff && e < top; e += 4) {
		if (base[e] < 0x80)
			continue;
		uint32_t r = ent_target(e);
		if (find(r, 1, &sub)) {
			uint32_t t = ent_target(sub);
			printf("sResource %02x: category %04x type %04x drSW %04x drHW %04x",
			       base[e], rd32(t) >> 16, rd32(t) & 0xffff, rd32(t + 4) >> 16, rd32(t + 4) & 0xffff);
			if (find(r, 2, &sub))
				printf(" \"%s\"", (const char *)(base + ent_target(sub)));
			printf("\n");
		}
	}
	return sum == crc ? 0 : 1;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s SLOT [berr OFFSET | vbl N | hold SECS | vblon | pending]\n", argv[0]);
		return 2;
	}
	int slot = (int)strtol(argv[1], NULL, 16);
	char dev[32];
	snprintf(dev, sizeof dev, "/dev/nubus-pt-%x", slot);
	int fd = open(dev, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "%s: %s\n", dev, strerror(errno));
		return 1;
	}
	uint32_t addr = 0xf0000000u | (uint32_t)slot << 24;
	void *m = mmap((void *)(uintptr_t)addr, SLOT_SIZE, PROT_READ | PROT_WRITE,
	               MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
	if (m == MAP_FAILED) {
		fprintf(stderr, "mmap at %08x: %s\n", addr, strerror(errno));
		return 1;
	}
	base = m;
	printf("%s mapped at %p\n", dev, m);

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = on_bus;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGBUS, &sa, NULL);
	sigaction(SIGSEGV, &sa, NULL);

	if (argc >= 4 && strcmp(argv[2], "berr") == 0) {
		uint32_t off = strtoul(argv[3], NULL, 16);
		int sig = sigsetjmp(jb, 1);
		if (sig == 0) {
			uint32_t v = *(volatile uint32_t *)(base + off);
			printf("read %08x at %08x: no bus error\n", v, addr + off);
			return 1;
		}
		printf("read at %08x: %s, si_addr %p\n", addr + off, sig == SIGBUS ? "SIGBUS" : "SIGSEGV", fault_addr);
		return sig == SIGBUS ? 0 : 1;
	}
	if (argc >= 4 && strcmp(argv[2], "vbl") == 0) {
		int n = atoi(argv[3]);
		volatile uint32_t *regs = (volatile uint32_t *)(base + 0x800000);
		uint32_t one = 1, c = 0;
		struct timespec t0, t1;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		regs[0x10c / 4] = 0;			/* DAFB_INTR_CLEAR first: see driver.c set_irq */
		regs[0x104 / 4] = 4;			/* DAFB_INTR_MASK: VBL on */
		if (write(fd, &one, 4) != 4)		/* the slot starts masked */
			perror("write");
		int got = 0;
		for (int i = 0; i < n; i++, got++) {
			struct pollfd p = { fd, POLLIN, 0 };
			if (poll(&p, 1, 2000) != 1) {
				printf("no slot interrupt within 2 s (after %d)\n", i);
				break;
			}
			if (read(fd, &c, 4) != 4) {
				perror("read");
				break;
			}
			regs[0x10c / 4] = 0;		/* DAFB_INTR_CLEAR: what the Mac driver's handler does */
			if (write(fd, &one, 4) != 4)	/* unmask the slot */
				perror("write");
		}
		regs[0x104 / 4] = 0;			/* VBL off */
		clock_gettime(CLOCK_MONOTONIC, &t1);
		double dt = (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9;
		printf("%d slot interrupts in %.2f s (%.1f/s), kernel count %u\n", got, dt, got / dt, c);
		return got == n ? 0 : 1;
	}
	if (argc >= 3 && strcmp(argv[2], "vblon") == 0) {
		volatile uint32_t *regs = (volatile uint32_t *)(base + 0x800000);
		regs[0x10c / 4] = 0;
		regs[0x104 / 4] = 4;
		printf("slot %X: VBL interrupt on, not acknowledged\n", slot);
		return 0;
	}
	if (argc >= 3 && strcmp(argv[2], "pending") == 0) {
		volatile uint32_t *regs = (volatile uint32_t *)(base + 0x800000);
		uint32_t one = 1, c = 0;
		if (write(fd, &one, 4) != 4)
			perror("write");
		struct pollfd p = { fd, POLLIN, 0 };
		int got = poll(&p, 1, 2000) == 1 && read(fd, &c, 4) == 4;
		regs[0x10c / 4] = 0;
		regs[0x104 / 4] = 0;
		if (write(fd, &one, 4) != 4)
			perror("write");
		printf("pending: %s (kernel count %u)\n",
		       got ? "interrupt delivered after unmask" : "NO interrupt within 2 s of unmask", c);
		return got ? 0 : 1;
	}
	if (argc >= 4 && strcmp(argv[2], "hold") == 0) {
		int secs = atoi(argv[3]);
		volatile uint32_t *regs = (volatile uint32_t *)(base + 0x800000);
		uint32_t one = 1, c = 0;
		regs[0x10c / 4] = 0;
		regs[0x104 / 4] = 4;
		if (write(fd, &one, 4) != 4)
			perror("write");
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, 2000) != 1 || read(fd, &c, 4) != 4) {
			printf("hold: no slot interrupt within 2 s\n");
			regs[0x104 / 4] = 0;
			return 1;
		}
		printf("hold: slot %X interrupted (kernel count %u); holding its line for %d s\n", slot, c, secs);
		fflush(stdout);
		sleep(secs);
		/* Nothing new may arrive while the slot is masked */
		int quiet = poll(&p, 1, 0) == 0;
		regs[0x10c / 4] = 0;
		regs[0x104 / 4] = 0;
		if (write(fd, &one, 4) != 4)
			perror("write");
		printf("hold: released slot %X; %s\n", slot,
		       quiet ? "no interrupt delivered while masked (ok)" : "INTERRUPT DELIVERED WHILE MASKED");
		return quiet ? 0 : 1;
	}
	return check_rom();
}
