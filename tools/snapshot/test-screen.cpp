// c++ -O2 -std=c++11 tools/snapshot/test-screen.cpp -o /tmp/test-screen && /tmp/test-screen
#include "../../macbox/basilisk/snapshot_screen.h"
#include "../../macbox/basilisk/background.h"
#include <cassert>
#include <cstdio>
#include <random>

bool snap_swap;

static size_t test_screen(const std::vector<uint8_t> &src, unsigned stride, unsigned height)
{
	SnapBuf b;
	b.u32(0x44444444);
	snapshot_screen_save(b, src.data(), stride, height);
	SnapReader input(b.v.data(), b.v.size());
	assert(input.u32() == 0x44444444);
	const uint32_t len = input.u32();
	assert((len & ~SNAP_ROWS) == src.size());
	bool rows = len & SNAP_ROWS;
	assert(input.left <= src.size());
	SnapReader check = input;
	assert(snapshot_screen_read(check, NULL, stride, height, rows));
	std::vector<uint8_t> dst(src.size()+2, 0x7f);
	assert(snapshot_screen_read(input, &dst[1], stride, height, rows));
	assert(!memcmp(&dst[1], src.data(), src.size()));
	assert(dst.front() == 0x7f && dst.back() == 0x7f);
	for (int i = 0; i < 2; i++) {
		b.v.push_back(1);
		SnapReader broken(b.v.data()+8, b.v.size()-8-(i ? 2 : 0));
		assert(!snapshot_screen_read(broken, NULL, stride, height, rows));
		b.v.pop_back();
	}
	if (rows) {
		b.v[8] = 1; // First row cannot be a back-reference.
		SnapReader bad(b.v.data()+8, b.v.size()-8);
		assert(!snapshot_screen_read(bad, NULL, stride, height, true));
	}
	return b.v.size()-8;
}

int main()
{
	std::mt19937 gen(1);
	for (int i = 0; i < 500; i++) {
		unsigned stride = 1 + gen()%513, height = 1 + gen()%131;
		std::vector<uint8_t> src(stride*height);
		unsigned period = 1u << (gen()%5);
		for (unsigned j = 0; j < src.size(); j++)
			src[j] = j < stride*period || i % 4 == 0 ? (uint8_t)gen() : src[j-stride*period];
		test_screen(src, stride, height);
	}
	for (unsigned bpp : {8,16,32}) {
		unsigned stride = 640*bpp/8;
		std::vector<uint8_t> src(stride*480);
		for (unsigned j = 0; j < stride*16; j++) src[j] = (uint8_t)gen();
		for (unsigned j = stride*16; j < src.size(); j++) src[j] = src[j-stride*16];
		assert(test_screen(src, stride, 480) == 16*stride+480);
	}
	BackgroundIdle idle = {};
	for (unsigned n = 1; n < 12; n++) assert(!idle.ready(true, 0, 0, n));
	assert(idle.ready(true, 0, 0, 12));
	assert(!idle.ready(true, 0, 1, 13)); // input
	for (unsigned n = 0; n < 32; n++) assert(!idle.ready(true, n+1, 1, 14+n));
	for (unsigned n = 0; n < 12; n++) idle.ready(true, 32, 1, 46+n);
	assert(idle.ready(true, 32, 1, 58)); // ignored event still queued
	assert(!idle.ready(true, 32, 1, 90)); // no recent idle visits
	assert(!idle.ready(false, 32, 1, 91));
	puts("Snapshot screens and background idle policy passed.");
}
