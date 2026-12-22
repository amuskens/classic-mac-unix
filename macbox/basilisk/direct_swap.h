/*
 *  direct_swap.h - put another mapping under a running Mac's screen
 *  (docs/desktop.md "Direct drawing"; video_desk.cpp).
 *
 *  The Mac keeps the address of its screen. Direct drawing replaces the
 *  pages under that address with the frame buffer, and later puts the
 *  window buffer (or the anonymous shadow screen) back, keeping the picture
 *  each time. The Mac thread does this between two instructions of Mac
 *  code (VideoInterrupt), so no drawing is lost.
 *
 *  The request state is shared by the input thread, which receives the
 *  server's messages, and the Mac thread, which applies them. A newer
 *  request replaces an older one that has not been applied yet.
 *
 *  Plain C, shared by macbox (C++) and the desktop's host tests
 *  (desktop/src/test_direct.c).
 *
 *  Part of macbox. GPL v2 or later.
 */
#ifndef DIRECT_SWAP_H
#define DIRECT_SWAP_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>

/* Replace LEN bytes (a multiple of the page size) at BASE, a page-aligned
 * part of an existing mapping, with FD at OFFSET (shared), or with
 * anonymous private memory if FD < 0. The COPY bytes from BASE + SKIP
 * (the screen) keep their contents. Returns 0, or -1 with the old mapping
 * and contents intact. TMP, if given, holds at least COPY bytes. */
static inline int direct_remap(uint8_t *base, size_t len, size_t skip, size_t copy, int fd, long offset,
			       uint8_t *tmp)
{
	if (!base || !len || ((uintptr_t)base | len) & 4095 || skip + copy > len)
		return -1;
	uint8_t *saved = tmp ? tmp : (uint8_t *)malloc(copy ? copy : 1);
	if (!saved)
		return -1;
	memcpy(saved, base + skip, copy);
	void *p = fd >= 0 ? mmap(base, len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, fd, offset)
	                  : mmap(base, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	int ok = p == (void *)base;
	/* A failed MAP_FIXED may already have dropped the old pages. The
	 * caller's fallback (the window buffer or anonymous memory) gets the
	 * picture back either way. */
	if (ok)
		memcpy(base + skip, saved, copy);
	if (!tmp)
		free(saved);
	return ok ? 0 : -1;
}

/* What the Mac thread should do next. */
enum { DIRECT_NONE, DIRECT_WANT_ON, DIRECT_WANT_OFF };

typedef struct {
	int want;		/* DIRECT_* */
	int fb_fd, ack_fd;	/* with DIRECT_WANT_ON: the server's descriptors */
	uint32_t bpp, stride, w, h, offset, serial;
} direct_request;

/* Record a request from the server. An ON that the Mac thread has not
 * applied yet is dropped by a later ON or OFF: its descriptors go to
 * *drop_fb and *drop_ack (to be closed by the caller; closing the ack
 * pipe tells the server that nothing is drawn directly). */
static inline void direct_post(direct_request *r, const direct_request *in, int *drop_fb, int *drop_ack)
{
	*drop_fb = *drop_ack = -1;
	if (r->want == DIRECT_WANT_ON) {
		*drop_fb = r->fb_fd;
		*drop_ack = r->ack_fd;
	}
	*r = *in;
	if (r->want != DIRECT_WANT_ON)
		r->fb_fd = r->ack_fd = -1;
}

/* The Mac thread takes the request: *out gets it, *r becomes empty. */
static inline int direct_take(direct_request *r, direct_request *out)
{
	*out = *r;
	r->want = DIRECT_NONE;
	r->fb_fd = r->ack_fd = -1;
	return out->want;
}

/* The client's current screen matches the frame buffer the server offers. */
static inline int direct_format_ok(const direct_request *q, uint32_t bpp, uint32_t stride,
				   uint32_t w, uint32_t h, const void *base)
{
	return q->bpp == bpp && q->stride == stride && q->w == w && q->h == h &&
	       q->offset < 4096 && ((uintptr_t)base & 4095) == q->offset && (bpp == 1 || bpp == 8);
}

#endif
