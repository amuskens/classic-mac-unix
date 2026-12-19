#ifndef MACBOX_SNAPSHOT_PAGE_H
#define MACBOX_SNAPSHOT_PAGE_H
#include <stdint.h>

// Advance the existing two running sums by exactly one 4 KiB page.
// Most of a freshly booted Mac's RAM is zero. Reject a nonempty page
// quickly, and avoid 1024 pairs of 64-bit additions on a 32-bit CPU
// for an empty one. The second sum still advances for each zero word.
static inline bool snapshot_page(const uint32_t *p, uint64_t &s1, uint64_t &s2)
{
	for (int i = 0; i < 1024; i += 8) {
		if (p[i] | p[i+1] | p[i+2] | p[i+3] | p[i+4] | p[i+5] | p[i+6] | p[i+7]) {
			for (int k = 0; k < 1024; k++) {
				s1 += p[k];
				s2 += s1;
			}
			return true;
		}
	}
	s2 += s1 << 10;
	return false;
}
#endif
