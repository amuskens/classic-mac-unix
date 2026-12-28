// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test of fb_map.h. make -C macbox/basilisk host-test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "fb_map.h"

static int failures;

static void expect(const char *what, long got, long want)
{
	printf("%-58s %ld %s\n", what, got, got == want ? "ok" : "FAIL");
	if (got != want) failures++;
}

/* a file standing in for /dev/fb0: len bytes of 0x5a */
static int fake_fb(size_t len)
{
	char path[] = "/tmp/test_fb_map.XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) { perror("mkstemp"); exit(2); }
	unlink(path);
	unsigned char *buf = malloc(len);
	memset(buf, 0x5a, len);
	if (write(fd, buf, len) != (ssize_t)len) { perror("write"); exit(2); }
	free(buf);
	return fd;
}

int main(void)
{
	/* the pixel size macbox draws with, at each depth macfb reports */
	expect("1 bpp", fb_draw_bpp(1, 0, 80, 640), 1);
	expect("2 bpp", fb_draw_bpp(2, 0, 160, 640), 2);
	expect("4 bpp", fb_draw_bpp(4, 0, 320, 640), 4);
	expect("8 bpp", fb_draw_bpp(8, 0, 1024, 640), 8);
	expect("16 bpp, 5-bit green (Thousands)", fb_draw_bpp(16, 5, 1280, 640), 15);
	expect("16 bpp, 6-bit green", fb_draw_bpp(16, 6, 1280, 640), 16);
	expect("24 bpp, 4-byte pixels (DAFB, QEMU x24) -> 32", fb_draw_bpp(24, 8, 2560, 640), 32);
	expect("24 bpp, padded rows of 4-byte pixels -> 32", fb_draw_bpp(24, 8, 4096, 832), 32);
	expect("24 bpp, packed 3-byte pixels stays 24", fb_draw_bpp(24, 8, 1920, 640), 24);
	expect("24 bpp, xres 0 stays 24", fb_draw_bpp(24, 8, 2560, 0), 24);
	expect("32 bpp", fb_draw_bpp(32, 8, 2560, 640), 32);

	const size_t page = (size_t)sysconf(_SC_PAGESIZE);
	const size_t len = 480 * 1024, slack = 64 * 1024;	/* QEMU q800 640x480x8 */

	/* no fixed address: spare room after the frame buffer, writable,
	 * private (the frame buffer file past its end is not touched) */
	{
		int fd = fake_fb(len);
		size_t got = 1;
		unsigned char *p = fb_map_slack(fd, len, slack, NULL, &got);
		expect("free placement: mapped", p != MAP_FAILED, 1);
		expect("free placement: spare room", (long)got, (long)slack);
		expect("free placement: frame buffer contents", p[0] == 0x5a && p[len - 1] == 0x5a, 1);
		p[len - 1] = 0x11;
		memset(p + len, 0xee, slack);		/* would fault without the spare room */
		expect("free placement: spare room holds writes", p[len] == 0xee && p[len + slack - 1] == 0xee, 1);
		unsigned char c = 0;
		expect("frame buffer write reached the file", pread(fd, &c, 1, len - 1) == 1 && c == 0x11, 1);
		expect("file is not extended by the spare room", (long)lseek(fd, 0, SEEK_END), (long)len);
		void *next = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		expect("a later mapping is outside the spare room",
		       (unsigned char *)next >= p + len + slack || (unsigned char *)next + page <= p, 1);
		munmap(next, page);
		munmap(p, len + got);
		close(fd);
	}
	/* no spare room asked for: as before */
	{
		int fd = fake_fb(len);
		size_t got = 1;
		void *p = fb_map_slack(fd, len, 0, NULL, &got);
		expect("slack 0: mapped, no spare room", p != MAP_FAILED && got == 0, 1);
		munmap(p, len);
		close(fd);
	}
	/* fixed address (snapshot restore), range after it free */
	{
		int fd = fake_fb(len);
		unsigned char *hole = mmap(NULL, len + 2 * slack, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		munmap(hole, len + 2 * slack);
		size_t got = 1;
		unsigned char *p = fb_map_slack(fd, len, slack, hole, &got);
		expect("fixed, free after: at the address", p == hole, 1);
		expect("fixed, free after: spare room", (long)got, (long)slack);
		memset(p + len, 0xee, slack);
		munmap(p, len + got);
		close(fd);
	}
	/* fixed address, something already after it: left alone, no spare room */
	{
		int fd = fake_fb(len);
		unsigned char *hole = mmap(NULL, len + slack, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		munmap(hole, len + slack);
		unsigned char *occupant = mmap(hole + len, page, PROT_READ | PROT_WRITE,
		                               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		occupant[0] = 0x77;
		size_t got = 1;
		unsigned char *p = fb_map_slack(fd, len, slack, hole, &got);
		expect("fixed, occupied after: at the address", p == hole, 1);
		expect("fixed, occupied after: no spare room", (long)got, 0);
		expect("fixed, occupied after: occupant kept", occupant[0], 0x77);
		munmap(occupant, page);
		munmap(p, len);
		close(fd);
	}
	printf("%s: %d failure(s)\n", failures ? "FAIL" : "PASS", failures);
	return failures != 0;
}
