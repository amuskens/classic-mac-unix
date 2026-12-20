/* m68k native desktop server, optional shared-window tracking.
 * Keep patched kernel headers out of the host and cross builds. */
#ifndef DESK_DIRTY_H
#define DESK_DIRTY_H

#include <errno.h>
#include <stdint.h>
#if defined(__linux__) && defined(__m68k__)
#include <sys/prctl.h>
#ifndef PR_M68K_MACOS
#define PR_M68K_MACOS 0x4d61634f
#endif
#ifndef PR_M68K_MACOS_DIRTY
#define PR_M68K_MACOS_DIRTY 5
#endif
#endif

#define DESK_DIRTY_WORDS 64
#define DESK_DIRTY_SHIFT 12

/* buf points to the server's own read-only window mapping. Only the
 * writer's PTEs can reveal the PMMU's modified and used bits for its
 * writes. Reads and nonresident pages conservatively return hints too.
 * Use the socket peer PID.
 * On success the kernel fills ceil(pages/32) words, page i at bit i%32
 * of word i/32, and returns the number of pages requiring comparison.
 * On any error ignore the bits and poll the pixels as usual. */
static inline int desk_dirty_pages(int pid, const void *buf, unsigned long bytes,
				   uint32_t *bits)
{
#if defined(__linux__) && defined(__m68k__)
	if (pid <= 0 || !bytes || (bytes & ((1UL << DESK_DIRTY_SHIFT)-1)) ||
	    (bytes >> DESK_DIRTY_SHIFT) > 32*DESK_DIRTY_WORDS) {
		errno = EINVAL;
		return -1;
	}
	const uint32_t request[2] = {(uint32_t)pid, (uint32_t)bytes};
	return prctl(PR_M68K_MACOS, PR_M68K_MACOS_DIRTY, request, buf, bits);
#else
	(void)pid; (void)buf; (void)bytes; (void)bits;
	errno = ENOSYS;
	return -1;
#endif
}
#endif
