// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * fb_map.h - how full-screen macbox maps and draws on /dev/fb0
 * (video_fbdev.cpp, and the Linux Terminal's question in sandbox_macbox.cpp).
 * Plain C for the host test (test_fb_map.c).
 *
 * fb_draw_bpp: the pixel size macbox draws with. 16 bpp with 5-bit green
 * is 15 (Mac Thousands). A screen that reports 24 bpp with rows of at least
 * four bytes a pixel is padded xRGB, Mac Millions: 32. macfb says 24 for
 * DAFB at Millions and for QEMU's -g ...x24, and desk treats it the same
 * way (desktop/src/server.c fb_init). A packed 24-bit screen (three bytes a
 * pixel) stays 24.
 *
 * fb_map_slack: map the frame buffer with spare memory right after it.
 * Mac OS writes past the end of the screen (the ROM's screen fill runs one
 * row over, and QuickDraw rounds blits up), and the kernel maps only the
 * frame buffer's own pages (vm_iomap_memory refuses a longer mapping).
 * Where the screen ends on a page boundary (QEMU q800 at 640x480x8: base
 * 0xf9001000, 1024-byte rows, 480 KB) nothing is left after it, and m68k
 * places mappings bottom-up, so the overrun lands in the next mapping.
 * Without a fixed address: reserve the frame buffer's length plus the spare
 * room as private anonymous memory, then map the frame buffer over its
 * start with MAP_FIXED. With a fixed address (a snapshot restore): map the
 * frame buffer there as before and add the spare room after it only if
 * that range is free. *slack_out is the spare room mapped (0 if none).
 */
#ifndef MACBOX_FB_MAP_H
#define MACBOX_FB_MAP_H

#include <stddef.h>
#include <stdint.h>
#include <sys/mman.h>

static inline int fb_draw_bpp(uint32_t bits_per_pixel, uint32_t green_length,
                              uint32_t line_length, uint32_t xres)
{
	if (bits_per_pixel == 16 && green_length == 5)
		return 15;
	if (bits_per_pixel == 24 && xres && line_length / 4 >= xres)
		return 32;
	return (int)bits_per_pixel;
}

static inline void *fb_map_slack(int fd, size_t len, size_t slack, void *fixed, size_t *slack_out)
{
	const int rw = PROT_READ | PROT_WRITE;
	*slack_out = 0;
	if (!fixed) {
		void *r = slack ? mmap(NULL, len + slack, rw, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0) : MAP_FAILED;
		if (r != MAP_FAILED) {
			void *p = mmap(r, len, rw, MAP_SHARED | MAP_FIXED, fd, 0);
			if (p == r) {
				*slack_out = slack;
				return p;
			}
			munmap(r, len + slack);
		}
		return mmap(NULL, len, rw, MAP_SHARED, fd, 0);	// no spare room
	}
	void *p = mmap(fixed, len, rw, MAP_SHARED | MAP_FIXED, fd, 0);
	if (p == MAP_FAILED || !slack)
		return p;
	void *want = (char *)p + len;
#ifdef MAP_FIXED_NOREPLACE
	void *t = mmap(want, slack, rw, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
#else
	void *t = mmap(want, slack, rw, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);	// a hint
#endif
	if (t == want)
		*slack_out = slack;
	else if (t != MAP_FAILED)
		munmap(t, slack);
	return p;
}

#endif
