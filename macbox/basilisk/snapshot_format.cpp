/*
 *  snapshot_format.cpp - validating parser for macbox snapshot files
 *  (docs/snapshots.md, section 10). No Basilisk II dependencies: the host
 *  fuzzer (tools/snapshot/fuzz) links this file as it is.
 *
 *  The chunk layouts below mirror the device save functions (the *Save
 *  functions in snapshot_macbox.cpp, video_fbdev.cpp and the "macbox
 *  snapshot" sections appended to the third_party/basilisk device files).
 *  A change to a layout must be made in both places; the fuzzer's first
 *  step checks that a real snapshot still validates, and restore refuses a
 *  snapshot whose chunks do not validate exactly (every byte consumed).
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "snapshot_format.h"
#include "snapshot_screen.h"

#include <map>

bool snap_swap;

uint32_t snapshot_crc32(uint32_t crc, const void *p, size_t n)
{
	static uint32_t table[256];
	if (!table[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	const uint8_t *b = (const uint8_t *)p;
	crc = ~crc;
	while (n--) crc = table[(crc ^ *b++) & 0xff] ^ (crc >> 8);
	return ~crc;
}


/*
 *  Header
 */

const char *snap_header_check(const uint8_t *raw, uint64_t file_size, snap_header &h)
{
	if (file_size < sizeof h)
		return "file too short for a header";
	memcpy(&h, raw, sizeof h);
	if (memcmp(h.magic, SNAP_MAGIC, 8))
		return "not a macbox snapshot (or an older format)";
	// CRC over the raw bytes with the crc field zero
	snap_header z;
	memcpy(&z, raw, sizeof z);
	z.crc = 0;
	uint32_t crc = snapshot_crc32(0, &z, sizeof z);
	h.version = snap_sw32(h.version); h.header_size = snap_sw32(h.header_size);
	h.snap_id = snap_sw64(h.snap_id); h.created = snap_sw64(h.created);
	h.state_off = snap_sw64(h.state_off); h.state_len = snap_sw64(h.state_len);
	h.ram_off = snap_sw64(h.ram_off); h.ram_len = snap_sw64(h.ram_len);
	h.state_crc = snap_sw32(h.state_crc); h.ram_sum = snap_sw64(h.ram_sum);
	h.rom_size = snap_sw32(h.rom_size); h.rom_checksum = snap_sw32(h.rom_checksum);
	h.rom_crc64k = snap_sw32(h.rom_crc64k);
	h.cpu_type = snap_sw32(h.cpu_type); h.ram_size = snap_sw32(h.ram_size);
	h.pages_nonzero = snap_sw32(h.pages_nonzero); h.crc = snap_sw32(h.crc);
	h.app[sizeof h.app - 1] = 0;
	if (h.version != SNAP_VERSION || h.header_size != sizeof h)
		return "wrong header version";
	if (crc != h.crc)
		return "header checksum wrong";
	// Sizes and offsets: compare lengths with what is left, never sums that
	// could wrap
	if (h.state_off != SNAP_STATE_OFF)
		return "state area offset wrong";
	if (h.state_len < 8 || h.state_len > SNAP_STATE_MAX || h.state_len > file_size - h.state_off)
		return "state area size wrong";
	if (h.ram_size == 0 || h.ram_size > SNAP_RAM_MAX || (h.ram_size & 0xfffff))
		return "RAM size wrong";
	if (h.ram_len != (uint64_t)h.ram_size + SNAP_ROM_AREA)
		return "RAM image size wrong";
	if (h.ram_off & 4095)
		return "RAM image not page aligned";
	if (h.ram_off < h.state_off + h.state_len)
		return "RAM image overlaps the state area";
	if (h.ram_off > file_size || h.ram_len > file_size - h.ram_off)
		return "file shorter than its RAM image";
	if (h.pages_nonzero > h.ram_len / 4096)
		return "page count wrong";
	return NULL;
}


/*
 *  Chunk table
 */

const char *snap_parse_chunks(const uint8_t *state, uint32_t state_len, std::vector<snap_chunk> &out)
{
	out.clear();
	uint32_t off = 0;
	while (state_len - off >= 8) {
		snap_chunk c;
		memcpy(c.tag, state + off, 4);
		uint32_t n;
		memcpy(&n, state + off + 4, 4);
		n = snap_sw32(n);
		off += 8;
		if (n > state_len - off)
			return "chunk longer than the state area";
		c.off = off;
		c.len = n;
		for (size_t i = 0; i < out.size(); i++)
			if (!memcmp(out[i].tag, c.tag, 4))
				return "duplicate chunk";
		if (out.size() >= 64)
			return "too many chunks";
		out.push_back(c);
		uint32_t pad = (4 - (n & 3)) & 3;
		if (pad > state_len - off - n)
			return "chunk padding past the end";
		off += n + pad;
	}
	if (off != state_len)
		return "trailing bytes after the last chunk";
	return NULL;
}


/*
 *  Chunk contents
 */

static bool find(const uint8_t *state, const std::vector<snap_chunk> &c, const char *tag, SnapReader &r)
{
	for (size_t i = 0; i < c.size(); i++)
		if (!memcmp(c[i].tag, tag, 4)) { r = SnapReader(state + c[i].off, c[i].len); return true; }
	r = SnapReader();
	return false;
}

bool snap_name_ok(const std::string &s)
{
	if (s.empty() || s.size() > 255 || s == "." || s == "..")
		return false;
	for (size_t i = 0; i < s.size(); i++)
		if (s[i] == '/' || s[i] == 0)
			return false;
	return true;
}

bool snap_fcb_offset_ok(uint32_t off, uint32_t ram_size, snap_mem &mem)
{
	uint32_t fcbs = mem.rd32(0x34e);	// FCBSPtr
	if (fcbs < 0x400 || fcbs >= ram_size || (fcbs & 1))
		return false;
	if (ram_size - fcbs < 2)
		return false;
	uint32_t total = mem.rd16(fcbs);	// buffer length, including this word
	uint32_t len = mem.rd16(0x3f6);		// FSFCBLen
	if (len < 0x40 || len == 0xffff || total > ram_size - fcbs)
		return false;
	return off >= 2 && off < total && (off - 2) % len == 0 && len <= total - off;
}

static const char *check_extfs(SnapReader &r, uint32_t ram_size, snap_mem *mem)
{
	bool ready = r.u8() != 0;
	if (!ready)
		return r.done() ? NULL : "EXTF: bad";
	r.u32(); r.u32();
	uint32_t next_cnid = r.u32();
	uint32_t n = r.u32();
	if (r.bad || n < 2 || n > 65536)
		return "EXTF: item count";
	struct info { uint32_t depth, pathlen; };
	std::map<uint32_t, info> items;
	for (uint32_t i = 0; i < n; i++) {
		uint32_t id = r.u32(), parent = r.u32();
		std::string name = r.str();
		r.skip(32);					// guest (Mac) name, NUL-terminated by the restore
		if (r.bad)
			return "EXTF: short item";
		if (i == 0) {				// ROOT_PARENT_ID
			if (id != 1 || parent != 0) return "EXTF: first item is not the root's parent";
			items[id] = info{0, 0};
			continue;
		}
		if (i == 1) {				// ROOT_ID (its name is the volume name, not a path)
			if (id != 2 || parent != 1) return "EXTF: second item is not the root";
			items[id] = info{0, 0};
			continue;
		}
		if (id < 3 || id >= next_cnid || items.count(id))
			return "EXTF: item id";
		if (!snap_name_ok(name))
			return "EXTF: item name";
		// The parent must come earlier in the list (so the tree has no
		// cycles) and must not be the root's parent
		std::map<uint32_t, info>::iterator p = items.find(parent);
		if (p == items.end() || parent == 1)
			return "EXTF: item parent";
		info in = { p->second.depth + 1, p->second.pathlen + 1 + (uint32_t)name.size() };
		if (in.depth > 128 || in.pathlen > 512)
			return "EXTF: path too deep or too long";
		items[id] = in;
	}
	uint32_t nopen = r.u32();
	if (r.bad || nopen > 1024)
		return "EXTF: open fork count";
	std::map<uint32_t, bool> offs;
	for (uint32_t i = 0; i < nopen; i++) {
		uint32_t off = r.u32(), id = r.u32();
		r.u8();
		int32_t mode = (int32_t)r.u32();
		if (r.bad)
			return "EXTF: short open fork";
		if (mode != -1 && mode != 0 && mode != 1 && mode != 2)	// -1 or O_RDONLY/O_WRONLY/O_RDWR
			return "EXTF: open fork mode";
		if (id < 3 || !items.count(id))
			return "EXTF: open fork file";
		if (off < 2 || off > 0xffff || offs.count(off))
			return "EXTF: open fork FCB";
		offs[off] = true;
		if (mem && !snap_fcb_offset_ok(off, ram_size, *mem))
			return "EXTF: open fork FCB outside the FCB buffer";
	}
	return r.done() ? NULL : "EXTF: size";
}

static const char *check_screen(SnapReader &r, uint32_t ram_len)
{
	uint32_t addr = r.u32(), map_len = r.u32();
	uint32_t x = r.u32(), y = r.u32(), bpp = r.u32(), bpr = r.u32(), len = r.u32();
	if (r.bad)
		return "SCRN: short";
	if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 15 && bpp != 16 && bpp != 32)
		return "SCRN: depth";
	if (x == 0 || y == 0 || x > 4096 || y > 4096 || bpr > 16384)
		return "SCRN: size";
	uint32_t bits = bpp == 15 ? 16 : bpp;
	if (bpr < (x * bits + 7) / 8)
		return "SCRN: row length";
	bool rows = len & SNAP_ROWS;
	len &= ~SNAP_ROWS;
	if (len != bpr * y)						// at most 16384 * 4096: no overflow
		return "SCRN: pixel count";
	uint32_t need = ((addr & 4095) + len + 4095) & ~4095u;
	if ((map_len & 4095) || map_len < need || map_len > (64u << 20))
		return "SCRN: mapping length";
	uint32_t base = addr & ~4095u;
	if (base < ram_len || base > 0xf0000000u || map_len > 0xf0000000u - base)	// above Mac RAM+ROM, below the m68k task size
		return "SCRN: address";
	if (!snapshot_screen_read(r, NULL, bpr, y, rows))
		return "SCRN: pixels";
	return NULL;
}

const char *snap_validate(const snap_header &h, const uint8_t *state, const std::vector<snap_chunk> &c, snap_mem *mem)
{
	static const char *required[] = {"CPU ", "IRQF", "BIND", "XPRM", "SCRA", "DISK", "SONY", "CDRM", "TIME", "ADB ",
		"VIDE", "SCRN", "ETHR", "EXTF", "AUDI", "SERD", "UPTM", "DSKB", "FLPB",
		"PTY ", "RTB ", "PVSR", NULL};
	SnapReader r;
	for (int i = 0; required[i]; i++)
		if (!find(state, c, required[i], r))
			return "a required chunk is missing";

	// CPU: the register block must be on the Mac stack, in RAM
	find(state, c, "CPU ", r);
	uint32_t regs = r.u32();
	r.u16(); r.u32(); r.u32();
	r.skip(SNAP_FPU_STATE);
	r.skip(SNAP_REGS_SIZE);
	if (!r.done()) return "CPU: size";
	if (regs < 0x1000 || (regs & 1) || regs > h.ram_size - SNAP_REGS_SIZE)
		return "CPU: register block address";

	find(state, c, "IRQF", r);
	r.u32();
	if (!r.done()) return "IRQF: size";

	find(state, c, "BIND", r);
	r.str();
	if (!r.done()) return "BIND: size";

	find(state, c, "XPRM", r);
	if (!r.skip(SNAP_XPRAM_SIZE) || !r.done()) return "XPRM: size";

	find(state, c, "SCRA", r);
	uint32_t sa = r.u32();
	if (!r.skip(SNAP_SCRATCH_SIZE) || !r.done()) return "SCRA: size";
	if ((sa & 4095) || sa < h.ram_len || sa > 0xf0000000u || SNAP_SCRATCH_SIZE > 0xf0000000u - sa)
		return "SCRA: address";

	find(state, c, "DISK", r);
	r.u8();
	uint32_t n = r.u32();
	if (r.bad || n > 64) return "DISK: count";
	for (uint32_t i = 0; i < n; i++) { r.u32(); r.u64(); r.u32(); r.u8(); r.u8(); r.u32(); }
	if (!r.done()) return "DISK: size";

	find(state, c, "SONY", r);
	r.u8();
	n = r.u32();
	if (r.bad || n > 16) return "SONY: count";
	for (uint32_t i = 0; i < n; i++) { r.u32(); r.u8(); r.u8(); r.u32(); }
	if (!r.done()) return "SONY: size";

	find(state, c, "CDRM", r);
	r.u8();
	n = r.u32();
	if (r.bad || n > 16) return "CDRM: count";
	for (uint32_t i = 0; i < n; i++) {
		r.u32(); r.u32(); r.u32(); r.u64(); r.u8(); r.u8();
		r.skip(804 + 3 + 3 + 3);
		r.u8(); r.u8(); r.u8(); r.u8();
		r.u32(); r.u8(); r.u8(); r.u16();
	}
	if (!r.done()) return "CDRM: size";

	find(state, c, "TIME", r);
	n = r.u32();
	if (r.bad || n > 4096) return "TIME: count";
	for (uint32_t i = 0; i < n; i++) {
		r.u32();
		// Relative to the save time; an idle task's wakeup can be long past
		// (about -1.8e18 ns for a zero wakeup on the realtime clock). The
		// restore adds the current time: keep that sum far from overflow.
		int64_t rel = (int64_t)r.u64();
		if (rel < -(int64_t)1e18 || rel > (int64_t)1e18) return "TIME: wakeup time";	// the saver clamps to this
	}
	if (!r.done()) return "TIME: size";

	find(state, c, "ADB ", r);
	r.u32(); r.u32(); r.u32(); r.u32();
	for (int i = 0; i < 6; i++) r.flag();	// mouse_button[3], old_mouse_button[3]: raw bools, 0 or 1
	r.u8();										// relative_mouse
	r.skip(16 + 16);							// key_states, key_buffer
	uint32_t krd = r.u32(), kwr = r.u32();
	r.skip(32);									// button_buffer
	uint32_t brd = r.u32(), bwr = r.u32();
	r.skip(2 + 2 + 2);
	r.u8();
	if (!r.done()) return "ADB: size";
	if (krd >= 16 || kwr >= 16 || brd >= 32 || bwr >= 32) return "ADB: buffer index";

	find(state, c, "VIDE", r);
	n = r.u32();
	if (r.bad || n == 0 || n > 4) return "VIDE: count";
	for (uint32_t i = 0; i < n; i++) {
		r.u8();
		if (r.u32() > 256) return "VIDE: mode index";
		r.u32();
		r.skip(256 * 3);
		r.u8(); r.u8(); r.u8();
		r.u32(); r.u32(); r.u16(); r.u32(); r.u16(); r.u32(); r.u32();
		r.skip(6 * 2);
	}
	if (!r.done()) return "VIDE: size";

	find(state, c, "SCRN", r);
	const char *e = check_screen(r, h.ram_len);
	if (e) return e;

	find(state, c, "ETHR", r);
	r.u32();
	n = r.u32();
	if (r.bad || n > 1024) return "ETHR: count";
	for (uint32_t i = 0; i < n; i++) { r.u16(); r.u32(); }
	if (!r.done()) return "ETHR: size";

	find(state, c, "EXTF", r);
	if ((e = check_extfs(r, h.ram_size, mem)) != NULL) return e;

	find(state, c, "AUDI", r);
	r.u32(); r.u32(); r.u8(); r.skip(5 * 4);
	uint32_t audio_unit = r.u32(), driver = r.u32();
	bool registered = r.flag();
	r.u32(); r.u32(); r.flag(); r.flag();
	if (!r.done()) return "AUDI: size";
	if (audio_unit == UINT32_MAX ? registered :
	    (audio_unit < 48 || audio_unit > 32767 || driver < 256 || driver > h.ram_size - 94))
		return "AUDI: input driver";

	find(state, c, "SERD", r);
	for (int i = 0; i < 2; i++)
		if (r.u8()) { r.u8(); r.u8(); r.u8(); r.u8(); r.u32(); r.u32(); }
	if (!r.done()) return "SERD: size";

	find(state, c, "UPTM", r);
	uint64_t up = r.u64();
	if (!r.done()) return "UPTM: size";
	if (up > 1000000ULL * 86400 * 365 * 10) return "UPTM: uptime over 10 years";

	find(state, c, "DSKB", r);
	n = r.u32();
	if (r.bad || n > 64) return "DSKB: count";
	for (uint32_t i = 0; i < n; i++) {
		if (r.u8() > 3) return "DSKB: kind";	// 0 no overlay, 1 overlay, 2 with a layer, 3 in place
		r.str(); r.skip(sizeof(base_ident));
	}
	if (!r.done()) return "DSKB: size";

	find(state, c, "FLPB", r);
	n = r.u32();
	if (r.bad || n > 16) return "FLPB: count";
	for (uint32_t i = 0; i < n; i++) { r.str(); r.u8(); r.skip(sizeof(base_ident)); }
	if (!r.done()) return "FLPB: size";

	// .LinuxPTY (pty_macbox.cpp): the driver's unit (-1: not installed);
	// a snapshot is only taken with no session open
	find(state, c, "PTY ", r);
	int32_t unit = (int32_t)r.u32();
	if (!r.done()) return "PTY: size";
	if (unit < -1 || unit >= 4096) return "PTY: unit";

	// Remote Toolbox (rtb_macbox.cpp): unit, next request id, agent registered
	find(state, c, "RTB ", r);
	unit = (int32_t)r.u32();
	uint32_t iid = r.u32();
	r.flag();
	if (!r.done()) return "RTB: size";
	if (unit < -1 || unit >= 4096) return "RTB: unit";
	if (iid == 0) return "RTB: request id";

	// Paravirtual SR trampolines (pvsr_macbox.cpp): at ROM + 1 MB, 64 KB area
	find(state, c, "PVSR", r);
	uint32_t act = r.u32(), pbase = r.u32(), used = r.u32();
	r.u32();
	if (!r.done()) return "PVSR: size";
	if (act > 1) return "PVSR: flag";
	if (act ? (pbase != h.ram_len || used == 0 || used > 0x10000) : (pbase || used))
		return "PVSR: trampoline area";

	return NULL;
}
