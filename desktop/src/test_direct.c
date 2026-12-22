/* Host test of macbox's direct drawing helpers (macbox/basilisk/direct_swap.h,
 * docs/desktop.md "Direct drawing"): request merging between the input
 * thread and the Mac thread, the format check, and swapping the pages under
 * a screen without losing its picture.
 *
 * GPL v2 or later. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../macbox/basilisk/direct_swap.h"

static int checks, failures;
#define CHECK(c, ...) do { checks++; if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static int temp_file(size_t len, int fill)
{
	char path[] = "/tmp/test_direct.XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) return -1;
	unlink(path);
	uint8_t *b = malloc(len);
	memset(b, fill, len);
	if (write(fd, b, len) != (ssize_t)len) { free(b); close(fd); return -1; }
	free(b);
	return fd;
}

int main(void)
{
	/* Requests: a newer one replaces an unapplied one; an ON's
	 * descriptors are handed back to be closed. */
	direct_request r = { DIRECT_NONE, -1, -1 }, in, out;
	int fb, ack;
	memset(&in, 0, sizeof in);
	in.want = DIRECT_WANT_ON; in.fb_fd = 10; in.ack_fd = 11; in.bpp = 8;
	direct_post(&r, &in, &fb, &ack);
	CHECK(fb < 0 && ack < 0 && r.want == DIRECT_WANT_ON && r.fb_fd == 10, "first ON is kept");
	in.want = DIRECT_WANT_OFF; in.fb_fd = 12; in.ack_fd = 13;
	direct_post(&r, &in, &fb, &ack);
	CHECK(fb == 10 && ack == 11, "an OFF drops the unapplied ON's descriptors");
	CHECK(r.want == DIRECT_WANT_OFF && r.fb_fd < 0 && r.ack_fd < 0, "an OFF carries no descriptors");
	CHECK(direct_take(&r, &out) == DIRECT_WANT_OFF && r.want == DIRECT_NONE, "the Mac thread takes the OFF");
	CHECK(direct_take(&r, &out) == DIRECT_NONE, "nothing left after taking");

	/* Format: exact bpp, stride, size and page alignment. */
	direct_request q = { DIRECT_WANT_ON, 3, 4, 8, 1024, 640, 480, 0, 1 };
	void *page = (void *)(uintptr_t)0x10000;
	CHECK(direct_format_ok(&q, 8, 1024, 640, 480, page), "matching 8-bit screen");
	CHECK(!direct_format_ok(&q, 8, 640, 640, 480, page), "another stride");
	CHECK(!direct_format_ok(&q, 4, 1024, 640, 480, page), "another depth");
	CHECK(!direct_format_ok(&q, 8, 1024, 640, 480, (void *)(uintptr_t)0x10010), "unaligned screen");
	q.offset = 0xe00;
	CHECK(!direct_format_ok(&q, 8, 1024, 640, 480, page), "frame buffer inside its page, screen at the page start");
	q.offset = 0; q.bpp = 1; q.stride = 64; q.w = 512; q.h = 342;
	CHECK(direct_format_ok(&q, 1, 64, 512, 342, page), "1-bit screen");
	q.offset = 0x40;		/* the SE/30's frame buffer starts 0x40 into its page */
	CHECK(!direct_format_ok(&q, 1, 64, 512, 342, page), "SE/30: a screen at the page start does not match");
	CHECK(direct_format_ok(&q, 1, 64, 512, 342, (void *)(uintptr_t)0x10040), "SE/30: a screen 0x40 into its page matches");
	q.offset = 0x1040;
	CHECK(!direct_format_ok(&q, 1, 64, 512, 342, (void *)(uintptr_t)0x10040), "an offset past the first page is refused");

	/* Swapping: the screen keeps its picture across file -> other file ->
	 * anonymous memory, and the rest of the mapping is untouched. */
	const size_t len = 3 * 4096, whole = 5 * 4096, copy = 2 * 4096 + 100;
	int win = temp_file(whole, 0x11), fbf = temp_file(len, 0x22);
	CHECK(win >= 0 && fbf >= 0, "temporary files");
	uint8_t *base = mmap(NULL, whole, PROT_READ | PROT_WRITE, MAP_SHARED, win, 0);
	CHECK(base != MAP_FAILED, "window mapping");
	for (size_t i = 0; i < copy; i++) base[i] = (uint8_t)(i * 7);
	base[4 * 4096] = 0x55;
	uint8_t *tmp = malloc(copy);
	CHECK(direct_remap(base, len, 0, copy, fbf, 0, tmp) == 0, "frame buffer mapped under the screen");
	int same = 1;
	for (size_t i = 0; i < copy; i++) same &= base[i] == (uint8_t)(i * 7);
	CHECK(same, "the picture moved to the frame buffer");
	uint8_t probe;
	CHECK(pread(fbf, &probe, 1, 5) == 1 && probe == (uint8_t)35, "the frame buffer holds it");
	CHECK(base[4 * 4096] == 0x55, "the rest of the window is untouched");
	base[0] = 0x99;			/* the Mac draws directly */
	CHECK(pread(win, &probe, 1, 0) == 1 && probe == 0, "drawing reaches the frame buffer only");
	CHECK(direct_remap(base, whole, 0, copy, win, 0, tmp) == 0 && base[0] == 0x99 &&
	      pread(win, &probe, 1, 0) == 1 && probe == 0x99, "back in the window with the latest picture");
	CHECK(direct_remap(base, len, 0, copy, -1, 0, NULL) == 0 && base[0] == 0x99 && base[copy-1] == (uint8_t)((copy-1)*7),
	      "anonymous memory (a shadow screen) keeps the picture too");
	CHECK(direct_remap(base + 1, len, 0, copy, -1, 0, NULL) < 0, "unaligned base refused");
	CHECK(direct_remap(base, len, 4096, len - 4095, -1, 0, NULL) < 0, "a screen past the mapping is refused");
	/* A screen 0x40 into its page (SE/30): those bytes move, no others. */
	for (size_t i = 0; i < copy; i++) base[0x40 + i] = (uint8_t)(i * 3);
	base[0x3f] = 0xaa;
	CHECK(direct_remap(base, len, 0x40, copy, fbf, 0, tmp) == 0, "frame buffer mapped under a screen inside its page");
	same = 1;
	for (size_t i = 0; i < copy; i++) same &= base[0x40 + i] == (uint8_t)(i * 3);
	CHECK(same && pread(fbf, &probe, 1, 0x40 + 5) == 1 && probe == 15, "the picture lands 0x40 into the frame buffer");
	CHECK(base[0x3f] != 0xaa, "the bytes before the screen are the frame buffer's");
	CHECK(direct_remap(base, len, 0x40, copy, -1, 0, tmp) == 0 && base[0x40 + 5] == 15, "and back to anonymous memory");
	munmap(base, whole);
	free(tmp);
	close(win);
	close(fbf);
	printf("test_direct: %d checks, %d failures\n", checks, failures);
	return failures != 0;
}
