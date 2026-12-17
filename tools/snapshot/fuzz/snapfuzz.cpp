/*
 *  snapfuzz.cpp - mutation fuzzer for the macbox snapshot parser
 *  (macbox/basilisk/snapshot_format.cpp, docs/snapshots.md section 10)
 *
 *  Built for the host with AddressSanitizer and UBSan (run.sh). Takes a
 *  real snapshot (from tools/snapshot/snaptest.py: OUT/finder.msnap) and:
 *    1. checks that it validates as it is (the validator's chunk layouts
 *       still match the device save code),
 *    2. mutates it N times and runs the same steps as a restore:
 *       header check, state CRC (a few percent of runs), chunk table,
 *       chunk validation with the FCB checks reading the RAM image.
 *  The state area is copied into a buffer of exactly its length (as macbox
 *  reads it), so any read past it is an ASan error. Most runs fix up the
 *  header CRC so the mutations reach the chunk parser.
 *
 *  usage: snapfuzz SNAPSHOT [iterations] [seed]
 */

#include "snapshot_format.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <map>
#include <string>

static uint64_t rng_state;
static uint32_t rnd(void)
{
	rng_state ^= rng_state << 13; rng_state ^= rng_state >> 7; rng_state ^= rng_state << 17;
	return (uint32_t)(rng_state >> 11);
}

static std::vector<uint8_t> file;		// pristine
static uint8_t *work;					// mutated copy, exactly file.size() bytes

struct file_mem : snap_mem {
	const uint8_t *ram; uint64_t len;
	uint16_t rd16(uint32_t a) {
		if (a > len || len - a < 2) { fprintf(stderr, "validator read RAM out of range at %08x\n", a); abort(); }
		return (uint16_t)(ram[a] << 8 | ram[a + 1]);
	}
	uint32_t rd32(uint32_t a) {
		if (a > len || len - a < 4) { fprintf(stderr, "validator read RAM out of range at %08x\n", a); abort(); }
		return (uint32_t)ram[a] << 24 | ram[a + 1] << 16 | ram[a + 2] << 8 | ram[a + 3];
	}
};

// One restore-like pass over buf (size n). Returns NULL if it would load.
static const char *check(const uint8_t *buf, uint64_t n, bool do_crc, std::vector<snap_chunk> *out = NULL)
{
	snap_header h;
	const char *e = snap_header_check(buf, n, h);
	if (e) return e;
	// macbox reads the state into its own buffer of state_len bytes
	uint8_t *state = (uint8_t *)malloc(h.state_len);
	memcpy(state, buf + h.state_off, h.state_len);
	if (do_crc && snapshot_crc32(0, state, h.state_len) != h.state_crc) { free(state); return "state CRC"; }
	std::vector<snap_chunk> chunks;
	e = snap_parse_chunks(state, (uint32_t)h.state_len, chunks);
	if (!e) {
		file_mem mem;
		mem.ram = buf + h.ram_off;
		mem.len = h.ram_len;
		e = snap_validate(h, state, chunks, &mem);
	}
	free(state);
	if (out) *out = chunks;
	return e;
}

static void fix_header_crc(uint8_t *buf)
{
	snap_header z;
	memcpy(&z, buf, sizeof z);
	z.crc = 0;
	uint32_t crc = snapshot_crc32(0, &z, sizeof z);
	crc = snap_sw32(crc);
	memcpy(buf + offsetof(snap_header, crc), &crc, 4);
}

static const uint32_t interesting[] = {0, 1, 2, 3, 4, 7, 8, 0x10, 0x20, 0x3f, 0x40, 0x7f, 0x80, 0xff, 0x100,
	0x3ff, 0x400, 0xfff, 0x1000, 0xffff, 0x10000, 0x7fffffff, 0x80000000, 0xfffffff8, 0xfffffffc, 0xfffffffe,
	0xffffffff, 0x10000000, 0xf0000000, 0xefff0000};

int main(int argc, char **argv)
{
	if (argc < 2) { fprintf(stderr, "usage: %s SNAPSHOT [iterations] [seed]\n", argv[0]); return 2; }
	long iters = argc > 2 ? atol(argv[2]) : 100000;
	rng_state = argc > 3 ? strtoull(argv[3], NULL, 0) : 0x9e3779b97f4a7c15ULL;
	FILE *f = fopen(argv[1], "rb");
	if (!f) { perror(argv[1]); return 1; }
	fseek(f, 0, SEEK_END);
	file.resize(ftell(f));
	fseek(f, 0, SEEK_SET);
	if (fread(&file[0], 1, file.size(), f) != file.size()) { perror("read"); return 1; }
	fclose(f);
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
	snap_swap = true;		// snapshots are m68k (big-endian)
#endif

	// 1. The real snapshot must validate
	std::vector<snap_chunk> chunks;
	const char *e = check(&file[0], file.size(), true, &chunks);
	if (e) { fprintf(stderr, "the real snapshot does not validate: %s\n", e); return 1; }
	snap_header h;
	snap_header_check(&file[0], file.size(), h);
	printf("seed ok: %zu bytes, state %llu bytes, %zu chunks:", file.size(), (unsigned long long)h.state_len, chunks.size());
	for (size_t i = 0; i < chunks.size(); i++) printf(" %.4s:%u", chunks[i].tag, chunks[i].len);
	printf("\n");

	// Positions worth hitting: chunk length fields, chunk starts, low-memory
	// FCB words in the RAM image, header fields
	std::vector<uint64_t> hot;
	for (size_t i = 0; i < chunks.size(); i++) {
		uint64_t at = h.state_off + chunks[i].off;
		hot.push_back(at - 4);			// length
		for (uint32_t k = 0; k < chunks[i].len && k < 64; k += 4) hot.push_back(at + k);
	}
	for (uint32_t k = 0; k < sizeof(snap_header); k += 4) hot.push_back(k);
	uint64_t ram = h.ram_off;
	hot.push_back(ram + 0x34e); hot.push_back(ram + 0x3f6);
	uint32_t fcbs = (uint32_t)file[ram + 0x34e] << 24 | file[ram + 0x34f] << 16 | file[ram + 0x350] << 8 | file[ram + 0x351];
	if (fcbs && fcbs < h.ram_size) hot.push_back(ram + fcbs);

	work = (uint8_t *)malloc(file.size());
	memcpy(work, &file[0], file.size());
	uint64_t state_end = h.state_off + h.state_len;
	std::map<std::string, long> results;
	long accepted = 0;
	for (long it = 0; it < iters; it++) {
		std::vector<uint64_t> touched;
		int nm = 1 + rnd() % 6;
		for (int m = 0; m < nm; m++) {
			uint64_t at;
			uint32_t kind = rnd() % 100;
			if (kind < 40) at = hot[rnd() % hot.size()];
			else if (kind < 85) {	// inside a chunk, near its start (past the pixels and scratch bytes)
				const snap_chunk &c = chunks[rnd() % chunks.size()];
				uint32_t span = c.len < 1024 ? c.len : 1024;
				at = h.state_off + c.off + (span ? rnd() % span : 0);
			} else if (kind < 95) at = rnd() % state_end;
			else at = ram + rnd() % 0x10000;		// RAM image (system heap: the FCB buffer)
			if (at + 4 > file.size()) continue;
			for (int k = 0; k < 4; k++) touched.push_back(at + k);
			uint32_t op = rnd() % 5;
			if (op == 0) work[at] ^= 1 << (rnd() % 8);
			else if (op == 1) work[at] = rnd();
			else if (op == 2) {		// a big-endian interesting value
				uint32_t v = interesting[rnd() % (sizeof interesting / sizeof interesting[0])];
				work[at] = v >> 24; work[at + 1] = v >> 16; work[at + 2] = v >> 8; work[at + 3] = v;
			} else if (op == 3) {	// small +/- delta on a 32-bit value
				uint32_t v = (uint32_t)work[at] << 24 | work[at + 1] << 16 | work[at + 2] << 8 | work[at + 3];
				v += (int32_t)(rnd() % 33) - 16;
				work[at] = v >> 24; work[at + 1] = v >> 16; work[at + 2] = v >> 8; work[at + 3] = v;
			} else {				// copy 4 bytes from elsewhere in the state
				uint64_t from = rnd() % (state_end - 4);
				memmove(work + at, work + from, 4);
			}
		}
		bool fix = rnd() % 100 < 95;
		if (fix) {
			fix_header_crc(work);
			for (uint32_t k = 0; k < sizeof(snap_header); k++) touched.push_back(k);
		}
		uint64_t n = file.size();
		if (rnd() % 50 == 0) n = rnd() % file.size();	// a truncated file
		bool do_crc = rnd() % 50 == 0;
		e = check(work, n, do_crc);
		if (!e) accepted++;
		results[e ? e : "(accepted)"]++;
		for (size_t k = 0; k < touched.size(); k++) work[touched[k]] = file[touched[k]];
		if ((it + 1) % 20000 == 0) { printf("%ld iterations\n", it + 1); fflush(stdout); }
	}
	printf("%ld iterations, %ld accepted (mutations in unchecked bytes such as pixels or names)\n", iters, accepted);
	for (std::map<std::string, long>::iterator i = results.begin(); i != results.end(); ++i)
		printf("  %7ld  %s\n", i->second, i->first.c_str());
	free(work);
	return 0;
}
