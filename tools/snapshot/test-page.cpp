// c++ -O2 -std=c++11 tools/snapshot/test-page.cpp -o /tmp/test-page && /tmp/test-page
#include "../../macbox/basilisk/snapshot_page.h"
#include <cassert>
#include <cstdio>

int main()
{
	uint64_t a = UINT64_MAX - 100, b = UINT64_MAX - 42, expected_a = a, expected_b = b;
	uint32_t page[1024] = {};
	for (unsigned i = 0; i < 4096; i++) {
		for (unsigned j = 0; j < 1024; j++) {
			uint32_t v = i % 4 == 1 && j == i/4 ? 1u << (j % 32) :
			             i % 4 == 3 ? (j + i) * 2654435761u : 0;
			page[j] = v;
			expected_a += v;
			expected_b += expected_a;
		}
		bool nonempty = snapshot_page(page, a, b);
		assert(nonempty == (i % 2 == 1));
		assert(a == expected_a && b == expected_b);
	}
	puts("4096 sparse, empty and dense pages match the original running sums");
}
