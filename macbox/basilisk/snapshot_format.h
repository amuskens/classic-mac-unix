/*
 *  snapshot_format.h - macbox snapshot file format and its validating
 *  parser (docs/snapshots.md, sections 1 and 10)
 *
 *  This part has no Basilisk II dependencies, so the same code is built for
 *  the host and fuzzed there (tools/snapshot/fuzz). A snapshot is executable
 *  code (its RAM image runs as the Mac), so it is only loaded from trusted
 *  files (snapshot_macbox.cpp); the parser still treats every value as
 *  hostile: lengths are compared with lengths, never pointers with pointers,
 *  and every count, offset and index a device restore uses on host memory is
 *  checked here before any device sees it.
 *
 *  The bytes are host-order raw values (a snapshot is bound to one macbox
 *  build). A host-built fuzzer reading m68k snapshots sets snap_swap.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_SNAPSHOT_FORMAT_H
#define MACBOX_SNAPSHOT_FORMAT_H

#include <stdint.h>
#include <string.h>
#include <string>
#include <vector>

extern bool snap_swap;		// values are foreign-endian (host-built fuzzer only)

static inline uint16_t snap_sw16(uint16_t x) { return snap_swap ? (uint16_t)((x >> 8) | (x << 8)) : x; }
static inline uint32_t snap_sw32(uint32_t x) { return snap_swap ? __builtin_bswap32(x) : x; }
static inline uint64_t snap_sw64(uint64_t x) { return snap_swap ? __builtin_bswap64(x) : x; }

// Output buffer for one chunk
struct SnapBuf {
	std::vector<uint8_t> v;
	void put(const void *p, size_t n) { const uint8_t *b = (const uint8_t *)p; v.insert(v.end(), b, b + n); }
	void u8(uint8_t x) { put(&x, 1); }
	void u16(uint16_t x) { put(&x, 2); }
	void u32(uint32_t x) { put(&x, 4); }
	void u64(uint64_t x) { put(&x, 8); }
	void str(const char *s) { uint32_t n = s ? strlen(s) : 0; u32(n); put(s, n); }
};

// Input cursor over one chunk; any overrun sets bad and returns zeros
struct SnapReader {
	const uint8_t *p;
	size_t left;
	bool bad;
	SnapReader() : p(NULL), left(0), bad(true) {}
	SnapReader(const uint8_t *b, size_t n) : p(b), left(n), bad(false) {}
	bool get(void *d, size_t n) {
		if (bad || left < n) { bad = true; memset(d, 0, n); return false; }
		memcpy(d, p, n); p += n; left -= n; return true;
	}
	bool skip(size_t n) {
		if (bad || left < n) { bad = true; return false; }
		p += n; left -= n; return true;
	}
	uint8_t u8() { uint8_t x; get(&x, 1); return x; }
	uint16_t u16() { uint16_t x; get(&x, 2); return snap_sw16(x); }
	uint32_t u32() { uint32_t x; get(&x, 4); return snap_sw32(x); }
	uint64_t u64() { uint64_t x; get(&x, 8); return snap_sw64(x); }
	bool flag() { uint8_t x = u8(); if (x > 1) bad = true; return x != 0; }	// a saved bool: 0 or 1
	std::string str() {
		uint32_t n = u32();
		if (bad || left < n) { bad = true; return std::string(); }
		std::string s((const char *)p, n); p += n; left -= n; return s;
	}
	bool done() const { return !bad && left == 0; }
};

static const char SNAP_MAGIC[8] = {'M','B','X','S','N','A','P','2'};
static const uint32_t SNAP_VERSION = 2;
static const uint32_t SNAP_STATE_OFF = 4096;
static const uint32_t SNAP_STATE_MAX = 16 << 20;	// state area cap (screen pixels dominate)
static const uint32_t SNAP_ROM_AREA = 0x100000;		// main_macbox.cpp ROM_MAX_SIZE
static const uint32_t SNAP_RAM_MAX = 1024u << 20;	// RAM size cap (sanity)
static const uint32_t SNAP_SCRATCH_SIZE = 0x10000;	// main_macbox.cpp SCRATCH_MEM_SIZE
static const uint32_t SNAP_FPU_STATE = 8 * 12 + 3 * 4;
static const uint32_t SNAP_XPRAM_SIZE = 256;
static const uint32_t SNAP_REGS_SIZE = 70;			// struct M68kRegisters

// Field order keeps every member naturally aligned, so the layout is the
// same for m68k gcc (2-byte alignment of int) and the host compilers.
struct snap_header {
	char magic[8];
	uint32_t version, header_size;
	uint64_t snap_id;
	uint64_t created;			// Unix time
	uint64_t state_off, state_len;
	uint64_t ram_off, ram_len;
	uint32_t state_crc;
	uint32_t pad0;
	uint64_t ram_sum;			// Fletcher-style sum over the RAM image's 32-bit words
	uint32_t rom_size, rom_checksum, rom_crc64k;
	uint8_t build_id[20];
	uint32_t cpu_type, ram_size;
	uint32_t pages_nonzero;
	char app[32];				// front application at the snapshot (CurApName)
	uint32_t crc;
};

// Identity of a disk base or a floppy image
struct base_ident {
	uint64_t size;			// usable size (after any image header)
	uint64_t mtime_ns;		// regular files only, else 0
	uint32_t crc_head;		// first 64 KB
	uint32_t crc_tail;		// last 64 KB
	uint32_t crc_sample;	// 32 blocks of 4 KB spread evenly over the disk
	uint32_t is_file;
};

uint32_t snapshot_crc32(uint32_t crc, const void *p, size_t n);

// Decode and check the header (raw bytes of the file's first
// sizeof(snap_header) bytes) against the file size. NULL = ok, else why not.
const char *snap_header_check(const uint8_t *raw, uint64_t file_size, snap_header &h);

// Chunk table of the state area: offsets into it, never pointers
struct snap_chunk { char tag[4]; uint32_t off, len; };
const char *snap_parse_chunks(const uint8_t *state, uint32_t state_len, std::vector<snap_chunk> &out);

// Mac memory reader for the checks that look into the RAM image (ExtFS FCBs)
struct snap_mem {
	virtual uint16_t rd16(uint32_t a) = 0;
	virtual uint32_t rd32(uint32_t a) = 0;
	virtual ~snap_mem() {}
};

// Every chunk's content: sizes, counts, indices, names, addresses.
// mem may be NULL (the FCB offsets are then checked later, by the restore).
const char *snap_validate(const snap_header &h, const uint8_t *state, const std::vector<snap_chunk> &chunks, snap_mem *mem);

// ExtFS: is off the offset of an FCB in the FCB buffer? (also used by extfs.cpp)
bool snap_fcb_offset_ok(uint32_t off, uint32_t ram_size, snap_mem &mem);

// Screen geometry from a SCRN chunk (validated)
struct snap_screen { uint32_t addr, map_len, x, y, bpp, bpr; };
// A safe ExtFS item name: not empty, no '/', not "." or "..", no NUL
bool snap_name_ok(const std::string &s);

#endif
