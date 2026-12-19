// Linux host test, from macbox/basilisk in apple-linux-build. -fpermissive
// is for the unused 32-bit guest pointer casts in cpu_emulation.h.
// B=../../third_party/basilisk/src
// g++ -ffunction-sections -fpermissive -O2 -DMACBOX -I. -I$B/Unix -I$B/include -I$B/native_cpu -I$B ../../tools/snapshot/test-overlay.cpp snapshot_format.cpp -Wl,--gc-sections,--wrap=pwrite64,--wrap=pread64 -o /tmp/test && /tmp/test
#include "disk_overlay.cpp"
#include <cassert>

static int reads, writes;
static bool fail_bitmap;
extern "C" ssize_t __real_pwrite64(int, const void *, size_t, off64_t);
extern "C" ssize_t __real_pread64(int, void *, size_t, off64_t);
extern "C" ssize_t __wrap_pwrite64(int fd, const void *buf, size_t n, off64_t off)
{
	writes++;
	if (fail_bitmap && off == 4096) { errno = EIO; return -1; }
	return __real_pwrite64(fd, buf, n, off);
}
extern "C" ssize_t __wrap_pread64(int fd, void *buf, size_t n, off64_t off)
{
	reads++;
	return __real_pread64(fd, buf, n, off);
}

static int scratch()
{
	char path[] = "/tmp/macbox-overlay-XXXXXX";
	int fd = mkstemp(path);
	assert(fd >= 0 && !unlink(path));
	return fd;
}

int main()
{
	disk_overlay d;
	d.index = -1;
	d.base_fd = scratch();
	d.delta_fd = scratch();
	d.base_start = 77;
	d.data_off = 8192;
	d.nblocks = 1025;
	d.sz = d.nblocks * BS;
	d.bitmap_len = (d.nblocks + 7)/8;
	d.bitmap = (uint8 *)calloc(d.bitmap_len, 1);
	std::vector<uint8> bytes(d.sz);
	for (unsigned i = 0; i < bytes.size(); ++i) bytes[i] = i * 31 + i / 123;
	assert(pwrite_full(d.base_fd, bytes.data(), bytes.size(), d.base_start));
	for (int n : {1,4095,4096,65536,65537,130000,300333,524800}) {
		base_ident id;
		reads = 0;
		assert(overlay_ident_fd(d.base_fd, d.base_start, n, id));
		int len = n < 65536 ? n : 65536;
		assert(id.crc_head == snapshot_crc32(0, bytes.data(), len));
		assert(id.crc_tail == snapshot_crc32(0, bytes.data()+n-len, len));
		uint32 crc = 0;
		if (n >= 4096) for (int i = 0; i < 32; ++i)
			crc = snapshot_crc32(crc, bytes.data()+(((n-4096)/31*i)&~511), 4096);
		assert(id.crc_sample == crc);
		if (n <= 65536) assert(reads == 1);
	}
	reads = writes = 0;
	uint8 v = 113;
	assert(d.write(&v, 13, 1) == 1 && reads == 1 && writes == 3);
	bytes[13] = v;
	for (int k = 0; k < 100; k++) assert(d.write(&v, 13, 1) == 1);
	assert(writes == 103);
	fail_bitmap = true;
	assert(d.write(&v, 1024, 1) == 0);
	fail_bitmap = false;
	assert(d.write(&v, 1024, 1) == 1);
	bytes[1024] = v;
	uint8 bits;
	assert(pread_full(d.delta_fd, &bits, 1, 4096) && bits == 0xa0);
	memset(bytes.data()+4096, 43, 130*BS);
	assert(d.write(bytes.data()+4096, 4096, 130*BS) == 130*BS);
	bytes.back() = v;
	assert(d.write(&v, d.sz-1, 1) == 1);
	d.layer_fd = scratch();
	reads = writes = 0;
	assert(d.copy_runs(d.delta_fd, d.layer_fd, d.bitmap));
	assert(reads == 6 && writes == 6);
	d.layer_bitmap = d.bitmap;
	d.bitmap = (uint8 *)calloc(d.bitmap_len, 1);
	std::vector<uint8> result(d.sz);
	assert(d.read(result.data(), 0, d.sz) == d.sz && result == bytes);
	puts("PASS: disk identity, partial writes, bitmap retry, repeated writes and sparse layer runs");
}
