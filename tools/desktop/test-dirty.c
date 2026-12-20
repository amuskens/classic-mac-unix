/* QEMU / real m68k. Standalone privileged probe, never installed in rootfs.
 * Use a freshly sealed memfd and a separate process exactly as desk does.
 * No desk windows, pre-existing clients or user files are accessed. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../../desktop/src/deskdirty.h"

enum { PAGE = 4096, PAGES = 67, BYTES = PAGE * PAGES };
static uint32_t bits[DESK_DIRTY_WORDS];
static const uint8_t *window;
static pid_t child;
static int control;

static void send_char(int fd, char command)
{
	assert(write(fd, &command, 1) == 1);
}

static char receive(int fd)
{
	char command;
	assert(read(fd, &command, 1) == 1);
	return command;
}

static void step(char command)
{
	send_char(control, command);
	assert(receive(control) == command);
}

static void writer(int fd, int socket)
{
	volatile uint8_t *buf = NULL;
	uint8_t *alias = MAP_FAILED;
	unsigned int probe = 0;
	assert(setuid(501) == 0);
	for (;;) {
		char command = receive(socket);
		switch (command) {
		case 'm':
			buf = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			assert(buf != MAP_FAILED);
			break;
		case 'w':
			for (int i = 0; i < PAGES; i++) buf[i*PAGE] = i+1;
			break;
		case 'r':
			/* The server conservatively checks reads too. */
			(void)buf[7*PAGE];
			(void)buf[65*PAGE];
			break;
		case 'i':
			assert(probe < PAGES);
			(void)buf[probe++ * PAGE];
			break;
		case 's':
			/* Refill a clean translation with a read before writing.
			 * Cover both ends of a page and both bitmap boundaries. */
			buf[PAGE-1]++;
			buf[31*PAGE]++;
			buf[32*PAGE]++;
			buf[63*PAGE]++;
			buf[64*PAGE]++;
			buf[BYTES-1]++;
			break;
		case 'p':
			alias = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, 0);
			assert(alias != MAP_FAILED);
			alias[0] = 123;
			break;
		case 'a':
			alias = mmap(NULL, BYTES, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
			assert(alias != MAP_FAILED);
			break;
		case 'u':
			assert(munmap(alias, BYTES) == 0);
			break;
		case 'd':
			assert(madvise((void *)(buf + 7*PAGE), PAGE, MADV_DONTNEED) == 0);
			break;
		case 'q':
			_exit(0);
		default:
			abort();
		}
		send_char(socket, command);
	}
}

static void expect(int n, uint32_t a, uint32_t b, uint32_t c)
{
	bits[3] = 0x11223344;
	int got = desk_dirty_pages(child, window, BYTES, bits);
	if (got != n || bits[0] != a || bits[1] != b || bits[2] != c || bits[3] != 0x11223344) {
		fprintf(stderr, "expected %d (%08x %08x %08x), got %d (%08x %08x %08x) errno=%d\n",
			n, a,b,c, got, bits[0], bits[1], bits[2], errno);
		exit(1);
	}
}

int main(void)
{
	int pair[2], status;
	pid_t done;
	int fd = memfd_create("desk-dirty-test", MFD_ALLOW_SEALING | MFD_CLOEXEC);
	assert(fd >= 0 && ftruncate(fd, BYTES) == 0);
	window = mmap(NULL, BYTES, PROT_READ, MAP_SHARED, fd, 0);
	assert(window != MAP_FAILED);
	assert(socketpair(AF_UNIX, SOCK_SEQPACKET, 0, pair) == 0);
	child = fork();
	assert(child >= 0);
	if (!child) {
		close(pair[0]);
		writer(fd, pair[1]);
	}
	control = pair[0];
	close(pair[1]);
	assert(desk_dirty_pages(child, window, BYTES, bits) == -1 && errno == EINVAL);
	assert(fcntl(fd, F_ADD_SEALS, F_SEAL_SEAL | F_SEAL_GROW | F_SEAL_SHRINK) == 0);
	assert(desk_dirty_pages(child, window, BYTES, bits) == -1 && errno == ENOENT);
	assert(desk_dirty_pages(child, window, BYTES-PAGE, bits) == -1 && errno == EINVAL);
	step('p');
	assert(desk_dirty_pages(child, window, BYTES, bits) == -1 && errno == EINVAL);
	assert(!window[0]);
	step('u');
	step('m');
	step('w');
	expect(PAGES, UINT32_MAX, UINT32_MAX, 7);
	for (int i = 0; i < PAGES; i++) assert(window[i*PAGE] == i+1);
	expect(0,0,0,0);
	for (int i = 1; i <= 20; i++) {
		step('r');
		expect(2,1u<<7,0,2);
		assert(window[7*PAGE] == 8 && window[65*PAGE] == 66);
		expect(0,0,0,0);
		step('s');
		expect(6,0x80000001,0x80000001,5);
		assert(window[PAGE-1] == i && window[BYTES-1] == i);
		expect(0,0,0,0);
	}
	puts("PASS: direct writes, sparse read-modify-write, conservative reads and clean idle scans");
	/* Patch 0089 skips clean prefixes up to the PMD or mapping end.
	 * Put the only accessed PTE at every possible stop in turn. */
	for (unsigned int i = 0; i < PAGES; i++) {
		uint32_t expected[3] = { 0 };
		step('i');
		expected[i >> 5] = 1u << (i & 31);
		expect(1, expected[0], expected[1], expected[2]);
		expect(0, 0, 0, 0);
	}
	puts("PASS: every single-page position across a page-table boundary");
	step('d');
	expect(1,1u<<7,0,0);
	step('a');
	assert(desk_dirty_pages(child, window, BYTES, bits) == -1 && errno == EINVAL);
	step('u');
	assert(window[7*PAGE] == 8);
	puts("PASS: absent, unsealed, private, partial, nonresident and aliased mappings");
	send_char(control, 'q');
	do {
		int n = desk_dirty_pages(child, window, BYTES, bits);
		assert(n >= 0 || errno == EAGAIN || errno == ESRCH || errno == ENOENT);
		usleep(1000);
		done = waitpid(child, &status, WNOHANG);
	} while (!done);
	assert(done == child);
	assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	assert(desk_dirty_pages(child, window, BYTES, bits) == -1 && errno == ESRCH);
	assert(setuid(501) == 0);
	assert(desk_dirty_pages(getpid(), window, BYTES, bits) == -1 && errno == EPERM);
	puts("PASS: writer exit and privilege check");
	return 0;
}
