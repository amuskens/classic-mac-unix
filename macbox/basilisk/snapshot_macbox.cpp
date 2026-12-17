/*
 *  snapshot_macbox.cpp - snapshot a booted Mac and start clones from it
 *  (docs/snapshots.md)
 *
 *  Save: at the idle safe point (after the SynchIdleTime EMUL_OP, task level,
 *  no host code active above it) write Mac RAM + ROM, the CPU registers the
 *  EMUL_OP trampoline saved on the Mac stack, and every device's run-time
 *  state to one file.
 *
 *  Restore: macbox initialises as for a cold boot (same prefs), maps the RAM
 *  image MAP_PRIVATE over address 0 (clones share unmodified pages), puts the
 *  devices' state back and returns into Mac code through the trampoline's
 *  own epilogue (snapshot_asm.S).
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/auxv.h>
#include <elf.h>
#include <link.h>
#include <string>
#include <vector>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "xpram.h"
#include "timer.h"
#include "emul_op.h"
#include "macos_util.h"
#include "serial.h"
#include "snapshot.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

// main_macbox.cpp. The vCPU block's layout is the kernel ABI
// (struct m68k_macos_vcpu, arch/m68k/include/uapi/asm/macos.h); only the
// first four fields are used here.
struct vcpu_head { uint16 sr, pending; uint32 vbr, alt_sp; };
extern "C" volatile vcpu_head macbox_vcpu;
extern uint32 InterruptFlags;
extern uint8 *ScratchMem;
extern int CPUType;
extern std::string xpram_name;		// xpram_unix.cpp
extern tm_time_t host_clock;		// timer_unix.cpp: Microseconds() base
extern SERDPort *the_serd_port[2];	// serial.cpp
extern int macbox_mac_resets;		// emul_op.cpp
extern "C" void macbox_resume(M68kRegisters *r, const uint8 *fpu) __attribute__((noreturn));	// snapshot_asm.S
extern "C" void macbox_fpu_save(uint8 *fpu);
// .LinuxPTY driver (pty_macbox.cpp, Linux Terminal branch), if linked in
bool PtySnapshotSave(SnapBuf &b) __attribute__((weak));
bool PtySnapshotRestore(SnapReader &r) __attribute__((weak));

const char *snapshot_refusal;
volatile int snapshot_emulop_depth;		// EMUL_OPs active (main_macbox.cpp)

static const uint32 SCRATCH_SIZE = 0x10000;	// main_macbox.cpp SCRATCH_MEM_SIZE
static const uint32 ROM_AREA = 0x100000;	// main_macbox.cpp ROM_MAX_SIZE
static const uint32 FPU_STATE = 8 * 12 + 3 * 4;

static const char SNAP_MAGIC[8] = {'M','B','X','S','N','A','P','1'};
static const uint32 SNAP_VERSION = 1;

struct snap_header {
	char magic[8];
	uint32 version, header_size;
	uint64 snap_id;
	uint64 created;			// Unix time
	uint64 state_off, state_len;
	uint64 ram_off, ram_len;
	uint32 state_crc;
	uint32 pad0;
	uint64 ram_sum;			// Fletcher-style sum over the RAM image's 32-bit words
	uint32 rom_size, rom_checksum, rom_crc64k;
	uint8 build_id[20];
	uint32 cpu_type, ram_size;
	uint32 pages_nonzero;
	char app[32];			// front application at the snapshot (CurApName)
	uint32 crc;
};


/*
 *  Small helpers
 */

uint32 snapshot_crc32(uint32 crc, const void *p, size_t n)
{
	static uint32 table[256];
	if (!table[1])
		for (uint32 i = 0; i < 256; i++) {
			uint32 c = i;
			for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
			table[i] = c;
		}
	const uint8 *b = (const uint8 *)p;
	crc = ~crc;
	while (n--) crc = table[(crc ^ *b++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

static double mono_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

// Process start (static constructor runs before main)
static double t_start = mono_now();

static bool write_full(int fd, const void *buf, size_t len, loff_t off)
{
	const uint8 *p = (const uint8 *)buf;
	while (len) {
		ssize_t n = pwrite64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			fprintf(stderr, "macbox: snapshot: write of %u bytes from %p at file offset %llu: %s\n",
			        (unsigned)len, p, (unsigned long long)off, n < 0 ? strerror(errno) : "short write");
			return false;
		}
		p += n; len -= n; off += n;
	}
	return true;
}

// Mac memory to the file. The kernel may refuse a user buffer at or near
// address 0 (EFAULT) even though it is mapped; then copy through a host
// buffer.
static bool write_mac(int fd, uint32 addr, size_t len, loff_t off)
{
	static bool bounce;
	static uint8 *buf;
	if (!bounce) {
		ssize_t n;
		do n = pwrite64(fd, (const void *)addr, len, off); while (n < 0 && errno == EINTR);
		if (n == (ssize_t)len) return true;
		if (n >= 0 || errno != EFAULT)
			return write_full(fd, (const uint8 *)addr + (n > 0 ? n : 0), len - (n > 0 ? n : 0), off + (n > 0 ? n : 0));
		printf("macbox: snapshot: direct write of Mac memory at %08x refused (EFAULT), copying through a buffer\n", addr);
		bounce = true;
	}
	if (!buf) buf = new uint8[256 * 1024];
	while (len) {
		size_t c = len < 256 * 1024 ? len : 256 * 1024;
		memcpy(buf, (const void *)addr, c);
		if (!write_full(fd, buf, c, off)) return false;
		addr += c; len -= c; off += c;
	}
	return true;
}

static bool read_full(int fd, void *buf, size_t len, loff_t off)
{
	uint8 *p = (uint8 *)buf;
	while (len) {
		ssize_t n = pread64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n; len -= n; off += n;
	}
	return true;
}

// GNU build ID of this executable (the snapshot is bound to one build)
static void get_build_id(uint8 id[20])
{
	memset(id, 0, 20);
	const ElfW(Phdr) *ph = (const ElfW(Phdr) *)getauxval(AT_PHDR);
	unsigned long n = getauxval(AT_PHNUM);
	for (unsigned long i = 0; ph && i < n; i++) {
		if (ph[i].p_type != PT_NOTE) continue;
		const uint8 *p = (const uint8 *)ph[i].p_vaddr, *e = p + ph[i].p_memsz;
		while (p + 12 <= e) {
			const ElfW(Nhdr) *nh = (const ElfW(Nhdr) *)p;
			const uint8 *name = p + 12, *desc = name + ((nh->n_namesz + 3) & ~3);
			if (nh->n_type == NT_GNU_BUILD_ID && nh->n_namesz == 4 && !memcmp(name, "GNU", 4)) {
				memcpy(id, desc, nh->n_descsz < 20 ? nh->n_descsz : 20);
				return;
			}
			p = desc + ((nh->n_descsz + 3) & ~3);
		}
	}
}

// ROM identity: size, Apple's checksum (first long) and CRC32 of the first 64 KB
static bool rom_ident(uint32 &size, uint32 &cks, uint32 &crc)
{
	const char *path = PrefsFindString("rom");
	int fd = open(path ? path : "ROM", O_RDONLY);
	if (fd < 0) return false;
	struct stat st;
	fstat(fd, &st);
	size = st.st_size;
	uint8 *buf = (uint8 *)malloc(65536);
	bool ok = buf && read_full(fd, buf, 65536, 0);
	close(fd);
	if (ok) {
		cks = (buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3];
		crc = snapshot_crc32(0, buf, 65536);
	}
	free(buf);
	return ok;
}

// Prefs that shape the emulated machine: must be the same at restore
static std::string prefs_binding(void)
{
	std::string s;
	char line[600];
	static const char *strs[] = {"rom", "extfs", "ether", "seriala", "serialb", NULL};
	static const char *ints[] = {"modelid", "cpu", "bootdrive", "bootdriver", NULL};
	static const char *bools[] = {"fpu", "nocdrom", "nosound", "udptunnel", "idlewait", NULL};
	for (int i = 0; strs[i]; i++) {
		const char *v = PrefsFindString(strs[i]);
		snprintf(line, sizeof line, "%s=%s\n", strs[i], v ? v : "(none)");
		s += line;
	}
	for (int i = 0; ints[i]; i++) {
		snprintf(line, sizeof line, "%s=%d\n", ints[i], (int)PrefsFindInt32(ints[i]));
		s += line;
	}
	for (int i = 0; bools[i]; i++) {
		snprintf(line, sizeof line, "%s=%d\n", bools[i], PrefsFindBool(bools[i]));
		s += line;
	}
	const char *d;
	for (int i = 0; (d = PrefsFindString("disk", i)) != NULL; i++) {
		snprintf(line, sizeof line, "disk%d=%s\n", i, d);
		s += line;
	}
	return s;
}

static std::string cur_app_name(void)
{
	uint8 len = ReadMacInt8(0x910);	// CurApName (Pascal string)
	if (len > 31) len = 31;
	return std::string((const char *)Mac2HostAddr(0x911), len);
}


/*
 *  Options
 */

static const char *opt_save, *opt_ctl, *opt_restore, *opt_overlay;
static bool opt_exit, opt_headless, opt_verify;
static enum { WHEN_FINDER, WHEN_IDLE, WHEN_CTL } opt_when = WHEN_FINDER;
static double opt_when_secs = 5;

void snapshot_parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!argv[i]) continue;
		const char *a = argv[i];
		bool has = i + 1 < argc && argv[i + 1];
		const char **val = NULL;
		if (!strcmp(a, "--snapshot-save")) val = &opt_save;
		else if (!strcmp(a, "--snapshot-ctl")) val = &opt_ctl;
		else if (!strcmp(a, "--restore")) val = &opt_restore;
		else if (!strcmp(a, "--overlay")) val = &opt_overlay;
		else if (!strcmp(a, "--snapshot-when") && has) {
			const char *w = argv[i + 1];
			if (!strncmp(w, "finder", 6)) opt_when = WHEN_FINDER;
			else if (!strncmp(w, "idle", 4)) opt_when = WHEN_IDLE;
			else if (!strcmp(w, "ctl")) opt_when = WHEN_CTL;
			else { fprintf(stderr, "macbox: --snapshot-when finder:SECS|idle:SECS|ctl\n"); exit(2); }
			const char *c = strchr(w, ':');
			if (c) opt_when_secs = atof(c + 1);
			argv[i] = argv[i + 1] = NULL;
			i++;
			continue;
		} else if (!strcmp(a, "--snapshot-exit")) { opt_exit = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--headless")) { opt_headless = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--restore-verify")) { opt_verify = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--overlay-info") && has) { overlay_info(argv[i + 1]); exit(0); }
		if (val) {
			if (!has) { fprintf(stderr, "macbox: %s needs an argument\n", a); exit(2); }
			*val = argv[i + 1];
			argv[i] = argv[i + 1] = NULL;
			i++;
		}
	}
}

bool snapshot_headless(void) { return opt_headless; }
bool snapshot_restoring(void) { return opt_restore != NULL; }


/*
 *  Restore, phase A (before RAM/scratch/screen are mapped and InitAll)
 */

static int snap_fd = -1;
static snap_header snap_hdr;
static uint8 *snap_state;		// state area (anonymous mmap, low)
struct chunk_ref { char tag[4]; const uint8 *p; uint32 n; };
static std::vector<chunk_ref> chunks;
static uint32 fb_addr, fb_len, fb_x, fb_y, fb_bpp, fb_bpr;
static uint32 scratch_addr;
static int ctl_fd = -1;

static bool find_chunk(const char *tag, SnapReader &r)
{
	for (size_t i = 0; i < chunks.size(); i++)
		if (!memcmp(chunks[i].tag, tag, 4)) { r = SnapReader(chunks[i].p, chunks[i].n); return true; }
	r = SnapReader();
	return false;
}

bool snapshot_fb_fixed(uint32 &addr, uint32 &len, uint32 &x, uint32 &y, uint32 &bpp, uint32 &bpr)
{
	if (!opt_restore) return false;
	addr = fb_addr; len = fb_len; x = fb_x; y = fb_y; bpp = fb_bpp; bpr = fb_bpr;
	return true;
}

void *snapshot_scratch_addr(void) { return opt_restore ? (void *)scratch_addr : NULL; }

static bool reserve(uint32 addr, uint32 len, const char *what)
{
	void *p = mmap((void *)addr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (p == (void *)addr) return true;
	if (p != MAP_FAILED) munmap(p, len);	// old kernel: hint not honoured
	fprintf(stderr, "macbox: restore: cannot reserve %s at 0x%08x (%u KB): %s\n", what, addr, len >> 10,
	        p == MAP_FAILED ? strerror(errno) : "address taken");
	FILE *f = fopen("/proc/self/maps", "r");	// what is in the way
	char line[256];
	while (f && fgets(line, sizeof line, f)) {
		unsigned long lo, hi;
		if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < addr + len && hi > addr)
			fprintf(stderr, "  in the way: %s", line);
	}
	if (f) fclose(f);
	return false;
}

static bool load_snapshot(void)
{
	snap_fd = open(opt_restore, O_RDONLY);
	if (snap_fd < 0) { fprintf(stderr, "macbox: restore: %s: %s\n", opt_restore, strerror(errno)); return false; }
	snap_header &h = snap_hdr;
	if (!read_full(snap_fd, &h, sizeof h, 0) || memcmp(h.magic, SNAP_MAGIC, 8)) {
		fprintf(stderr, "macbox: restore: %s is not a macbox snapshot\n", opt_restore);
		return false;
	}
	uint32 crc = h.crc;
	h.crc = 0;
	if (h.version != SNAP_VERSION || h.header_size != sizeof h || crc != snapshot_crc32(0, &h, sizeof h)) {
		fprintf(stderr, "macbox: restore: %s: header version %u or checksum wrong\n", opt_restore, h.version);
		return false;
	}
	h.crc = crc;
	// The state holds the screen pixels (hundreds of KB): a malloc that size
	// is an mmap in the top-down area, where the origin had its frame
	// buffer. Put it low (above Mac RAM) so the frame buffer and scratch
	// addresses can still be reserved.
	void *sp = mmap((void *)0x40000000, h.state_len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	snap_state = sp == MAP_FAILED ? NULL : (uint8 *)sp;
	if (!snap_state || !read_full(snap_fd, snap_state, h.state_len, h.state_off) ||
	    snapshot_crc32(0, snap_state, h.state_len) != h.state_crc) {
		fprintf(stderr, "macbox: restore: %s: device state damaged (CRC)\n", opt_restore);
		return false;
	}
	for (const uint8 *p = snap_state; p + 8 <= snap_state + h.state_len; ) {
		chunk_ref c;
		memcpy(c.tag, p, 4);
		memcpy(&c.n, p + 4, 4);
		c.p = p + 8;
		if (c.p + c.n > snap_state + h.state_len) break;
		chunks.push_back(c);
		p = c.p + ((c.n + 3) & ~3);
	}
	// Bindings that can be checked before init
	uint8 id[20];
	get_build_id(id);
	if (memcmp(id, h.build_id, 20)) {
		fprintf(stderr, "macbox: restore: snapshot was taken by another macbox build\n");
		return false;
	}
	uint32 rs = 0, rc = 0, r64 = 0;
	if (!rom_ident(rs, rc, r64) || rs != h.rom_size || rc != h.rom_checksum || r64 != h.rom_crc64k) {
		fprintf(stderr, "macbox: restore: ROM differs from the snapshot's (size %u/%u, checksum %08x/%08x)\n",
		        rs, h.rom_size, rc, h.rom_checksum);
		return false;
	}
	SnapReader r;
	if (!find_chunk("BIND", r)) return false;
	std::string want = r.str(), have = prefs_binding();
	if (want != have) {
		fprintf(stderr, "macbox: restore: prefs differ from the snapshot's.\n  snapshot:\n%s  now:\n%s", want.c_str(), have.c_str());
		return false;
	}
	if (!find_chunk("SCRN", r)) return false;
	fb_addr = r.u32(); fb_len = r.u32(); fb_x = r.u32(); fb_y = r.u32(); fb_bpp = r.u32(); fb_bpr = r.u32();
	if (!find_chunk("SCRA", r)) return false;
	scratch_addr = r.u32();
	return !r.bad;
}

static bool open_ctl(void)
{
	struct stat st;
	if (stat(opt_ctl, &st) < 0 && mkfifo(opt_ctl, 0600) < 0) {
		fprintf(stderr, "macbox: cannot create control FIFO %s: %s\n", opt_ctl, strerror(errno));
		return false;
	}
	ctl_fd = open(opt_ctl, O_RDWR | O_NONBLOCK);
	if (ctl_fd < 0) { fprintf(stderr, "macbox: cannot open %s: %s\n", opt_ctl, strerror(errno)); return false; }
	printf("macbox: control FIFO %s\n", opt_ctl);
	return true;
}

bool snapshot_early_init(void)
{
	if (opt_ctl && !open_ctl())
		return false;
	if (opt_save && (opt_overlay || opt_restore)) {
		fprintf(stderr, "macbox: --snapshot-save writes the base disks until the snapshot; it cannot be combined with --overlay or --restore\n");
		return false;
	}
	if (opt_restore) {
		if (!opt_overlay) {
			fprintf(stderr, "macbox: --restore needs --overlay DELTA (the snapshot's disks are frozen)\n");
			return false;
		}
		if (!load_snapshot())
			return false;
		// Reserve the screen and scratch addresses before anything else can
		// land there; VideoInit and main map over these reservations.
		if (!reserve(fb_addr & ~4095, fb_len, "the screen") || !reserve(scratch_addr, SCRATCH_SIZE, "ScratchMem"))
			return false;
		overlay_set_snapshot_id(snap_hdr.snap_id);
		// Each clone keeps its PRAM next to its delta
		xpram_name = std::string(opt_overlay) + ".xpram";
	}
	// Disks: the overlay layer claims them when needed. Without any of
	// these options nothing is registered and the disk path is unchanged.
	bool passthrough = !opt_restore && !opt_overlay && (opt_save || opt_ctl);
	if (opt_restore || opt_overlay || passthrough) {
		const char *d;
		for (int i = 0; (d = PrefsFindString("disk", i)) != NULL; i++) {
			if (*d == '*') d++;
			char delta[1024];
			if (i == 0) snprintf(delta, sizeof delta, "%s", opt_overlay ? opt_overlay : "");
			else snprintf(delta, sizeof delta, "%s.%d", opt_overlay ? opt_overlay : "", i);
			overlay_register(i, d, delta, passthrough);
		}
	}
	return true;
}


/*
 *  Save
 */

struct out_chunk { char tag[4]; SnapBuf b; };

static bool save_all(std::vector<out_chunk> &out, M68kRegisters *r, uint16 saved_sr)
{
	struct { const char *tag; bool (*fn)(SnapBuf &); } devs[] = {
		{"DISK", DiskSnapshotSave}, {"SONY", SonySnapshotSave}, {"CDRM", CDROMSnapshotSave},
		{"TIME", TimerSnapshotSave}, {"ADB ", ADBSnapshotSave}, {"VIDE", VideoSnapshotSave},
		{"SCRN", ScreenSnapshotSave}, {"ETHR", EtherSnapshotSave}, {"EXTF", ExtFSSnapshotSave},
		{"AUDI", AudioSnapshotSave},
	};
	out.resize(0);
	out.reserve(20);
	#define ADD(t) do { out.push_back(out_chunk()); memcpy(out.back().tag, t, 4); } while (0)

	ADD("CPU ");
	SnapBuf &cpu = out.back().b;
	cpu.u32((uint32)r);
	cpu.u16(saved_sr);
	cpu.u32(macbox_vcpu.vbr); cpu.u32(macbox_vcpu.alt_sp);
	uint8 fpu[FPU_STATE];
	macbox_fpu_save(fpu);
	cpu.put(fpu, sizeof fpu);
	cpu.put(r, 70);		// the register block itself (also in RAM; for the log)

	ADD("BIND");
	out.back().b.str(prefs_binding().c_str());

	ADD("XPRM");
	out.back().b.put(XPRAM, XPRAM_SIZE);

	ADD("SCRA");
	uint8 *sbase = ScratchMem - SCRATCH_SIZE / 2;
	out.back().b.u32((uint32)sbase);
	out.back().b.put(sbase, SCRATCH_SIZE);

	for (size_t i = 0; i < sizeof devs / sizeof devs[0]; i++) {
		ADD(devs[i].tag);
		if (!devs[i].fn(out.back().b))
			return false;
	}
	if (PtySnapshotSave) {
		ADD("PTY ");
		if (!PtySnapshotSave(out.back().b))
			return false;
	}

	ADD("SERD");
	for (int i = 0; i < 2; i++) {
		SERDPort *p = the_serd_port[i];
		if (p && p->is_open && (p->read_pending || p->write_pending)) {	// flags are uninitialised until open
			snapshot_refusal = "a serial port read or write is pending";
			return false;
		}
		SnapBuf &b = out.back().b;
		b.u8(p != NULL);
		if (!p) continue;
		b.u8(p->is_open); b.u8(p->cum_errors); b.u8(p->read_done); b.u8(p->write_done);
		b.u32(p->input_dt); b.u32(p->output_dt);
	}

	ADD("UPTM");
	uint32 hi, lo;
	Microseconds(hi, lo);
	out.back().b.u64(((uint64)hi << 32) | lo);

	ADD("DSKB");
	int n = 0;
	while (PrefsFindString("disk", n)) n++;
	out.back().b.u32(n);
	for (int i = 0; i < n; i++)
		if (!overlay_check_base(i, &out.back().b, NULL))
			return false;
	#undef ADD
	return true;
}

// Write the snapshot file: header, state chunks, RAM image (zero pages as holes)
static bool write_snapshot(const char *path, std::vector<out_chunk> &chunks_out, uint64 snap_id)
{
	double t0 = mono_now();
	std::string tmp = std::string(path) + ".tmp";
	int fd = open(tmp.c_str(), O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) { fprintf(stderr, "macbox: snapshot: %s: %s\n", tmp.c_str(), strerror(errno)); return false; }

	snap_header h;
	memset(&h, 0, sizeof h);
	memcpy(h.magic, SNAP_MAGIC, 8);
	h.version = SNAP_VERSION;
	h.header_size = sizeof h;
	h.snap_id = snap_id;
	h.created = time(NULL);
	h.state_off = 4096;

	// State area
	SnapBuf st;
	for (size_t i = 0; i < chunks_out.size(); i++) {
		uint32 n = chunks_out[i].b.v.size();
		st.put(chunks_out[i].tag, 4);
		st.u32(n);
		if (n) st.put(&chunks_out[i].b.v[0], n);
		static const uint8 zero[4] = {0};
		st.put(zero, ((n + 3) & ~3) - n);
	}
	h.state_len = st.v.size();
	h.state_crc = snapshot_crc32(0, &st.v[0], st.v.size());
	h.ram_off = (h.state_off + h.state_len + 4095) & ~(uint64)4095;
	h.ram_len = RAMSize + ROM_AREA;
	bool ok = write_full(fd, &st.v[0], st.v.size(), h.state_off);

	// RAM + ROM area: skip zero pages, batch runs of non-zero pages
	uint64 s1 = 0, s2 = 0;
	uint32 nonzero = 0, run_start = 0, run_len = 0;
	for (uint32 a = 0; ok && a < h.ram_len; a += 4096) {
		const uint32 *w = (const uint32 *)a;
		uint32 any = 0;
		for (int k = 0; k < 1024; k++) {
			uint32 v = w[k];
			any |= v;
			s1 += v; s2 += s1;
		}
		if (any) {
			nonzero++;
			if (run_len && run_start + run_len == a && run_len < 256 * 1024)
				run_len += 4096;
			else {
				if (run_len) ok = write_mac(fd, run_start, run_len, h.ram_off + run_start);
				run_start = a; run_len = 4096;
			}
		}
	}
	if (ok && run_len) ok = write_mac(fd, run_start, run_len, h.ram_off + run_start);
	ok = ok && ftruncate64(fd, h.ram_off + h.ram_len) == 0;
	h.ram_sum = s1 ^ (s2 << 32) ^ (s2 >> 32);
	h.rom_size = 0;
	rom_ident(h.rom_size, h.rom_checksum, h.rom_crc64k);
	get_build_id(h.build_id);
	h.cpu_type = CPUType;
	h.ram_size = RAMSize;
	h.pages_nonzero = nonzero;
	std::string app = cur_app_name();
	strncpy(h.app, app.c_str(), sizeof h.app - 1);
	h.crc = 0;
	h.crc = snapshot_crc32(0, &h, sizeof h);
	ok = ok && write_full(fd, &h, sizeof h, 0) && fsync(fd) == 0;
	close(fd);
	if (!ok || rename(tmp.c_str(), path) < 0) {
		fprintf(stderr, "macbox: snapshot: writing %s failed: %s\n", path, strerror(errno));
		unlink(tmp.c_str());
		return false;
	}
	printf("macbox: snapshot %016llx written to %s in %.2f s: RAM+ROM %u KB (%u KB non-zero), state %u bytes, front app \"%s\"\n",
	       (unsigned long long)snap_id, path, mono_now() - t0, (unsigned)(h.ram_len >> 10), nonzero * 4,
	       (unsigned)h.state_len, h.app);
	return true;
}

static uint64 new_snap_id(void)
{
	uint64 id = 0;
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) { read(fd, &id, sizeof id); close(fd); }
	if (!id) id = ((uint64)time(NULL) << 32) ^ getpid() ^ (uint64)(mono_now() * 1e6);
	return id;
}

static bool take_snapshot(M68kRegisters *r, const char *path, bool exit_after)
{
	snapshot_refusal = NULL;
	uint16 saved_sr = ReadMacInt16((uint32)r - 2);	// EmulOpTrampoline's saved virtual SR
	if (saved_sr & 0x0700) { snapshot_refusal = "interrupts masked at the idle point"; return false; }
	if (!HasMacStarted()) { snapshot_refusal = "Mac OS has not started"; return false; }
	if ((uint32)r >= RAMSize) { snapshot_refusal = "registers not on the Mac stack"; return false; }
	if (!overlay_all_passthrough()) {
		snapshot_refusal = "the disks are on a copy-on-write delta (snapshot of a clone, or a second snapshot): not supported";
		return false;
	}
	double t0 = mono_now();
	std::vector<out_chunk> out;
	if (!save_all(out, r, saved_sr))
		return false;
	if (!overlay_sync_bases()) { snapshot_refusal = "disk sync failed"; return false; }
	uint64 id = new_snap_id();
	if (!write_snapshot(path, out, id)) { snapshot_refusal = "write failed"; return false; }
	printf("macbox: snapshot taken %.3f s after start (save %.2f s), registers at %08x, pc %08x, sr %04x\n",
	       t0 - t_start, mono_now() - t0, (unsigned)(uint32)r, (unsigned)ReadMacInt32((uint32)r + 66), saved_sr);
	if (exit_after) {
		printf("macbox: exiting after the snapshot (--snapshot-exit)\n");
		QuitEmulator();
	}
	// Keep running, but the base disks are frozen now: continue on a delta
	std::string od = std::string(path) + ".origin.delta";
	if (!overlay_switch_to_delta(od.c_str(), id)) {
		fprintf(stderr, "macbox: cannot switch to %s after the snapshot; exiting to keep the base frozen\n", od.c_str());
		QuitEmulator();
	}
	return true;
}


/*
 *  The idle safe point (every SynchIdleTime EMUL_OP)
 */

static bool restored, restored_logged, finder_logged;
static double finder_since;
static std::string pending_path;
static bool pending_exit, auto_done;
static const char *last_refusal;

static void ctl_poll(M68kRegisters *r)
{
	static char buf[1024];
	static int have;
	ssize_t n = read(ctl_fd, buf + have, sizeof buf - 1 - have);
	if (n <= 0) return;
	have += n;
	buf[have] = 0;
	char *nl;
	while ((nl = strchr(buf, '\n')) != NULL) {
		*nl = 0;
		char cmd[32] = "", arg[900] = "";
		sscanf(buf, "%31s %899s", cmd, arg);
		if (!strcmp(cmd, "snapshot") || !strcmp(cmd, "snapshot-exit")) {
			if (*arg) { pending_path = arg; pending_exit = !strcmp(cmd, "snapshot-exit"); }
			printf("macbox: control: %s %s\n", cmd, arg);
		} else if (!strcmp(cmd, "screenshot") && *arg) {
			printf("macbox: control: screenshot %s: %s\n", arg, ScreenSnapshotPPM(arg) ? "ok" : "failed");
		} else if (!strcmp(cmd, "quit")) {
			printf("macbox: control: quit\n");
			QuitEmulator();
		} else if (*cmd)
			printf("macbox: control: unknown command \"%s\"\n", cmd);
		have -= nl + 1 - buf;
		memmove(buf, nl + 1, have + 1);
	}
	if (have >= (int)sizeof buf - 1) have = 0;
}

void snapshot_emulop_done(uint16 opcode, M68kRegisters *r)
{
	if (opcode != M68K_EMUL_OP_IDLE_TIME || snapshot_emulop_depth != 0)
		return;
	double now = mono_now();
	static uint32 idle_points;
	static double last_status;
	idle_points++;
	if (opt_save && !auto_done && now - last_status >= 10) {
		last_status = now;
		printf("macbox: snapshot: waiting at %.1f s: %u idle points, front app \"%s\", sr %04x\n",
		       now - t_start, idle_points, cur_app_name().c_str(), ReadMacInt16((uint32)r - 2));
	}
	if (restored && !restored_logged) {
		restored_logged = true;
		printf("macbox: restore: first idle point %.3f s after start, front app \"%s\"\n",
		       now - t_start, cur_app_name().c_str());
	}
	if (!finder_logged && cur_app_name() == "Finder") {
		finder_logged = true;
		finder_since = now;
		printf("macbox: Finder idle %.3f s after start%s\n", now - t_start, restored ? " (restored)" : "");
	}
	if (ctl_fd >= 0)
		ctl_poll(r);
	if (opt_save && !auto_done && pending_path.empty()) {
		bool go = false;
		if (opt_when == WHEN_FINDER)
			go = finder_logged && cur_app_name() == "Finder" && now - finder_since >= opt_when_secs;
		else if (opt_when == WHEN_IDLE)
			go = now - t_start >= opt_when_secs;
		if (go) { pending_path = opt_save; pending_exit = opt_exit; auto_done = true; }
	}
	if (!pending_path.empty()) {
		std::string path = pending_path;
		if (take_snapshot(r, path.c_str(), pending_exit)) {
			pending_path.clear();
			last_refusal = NULL;
		} else if (snapshot_refusal && !strcmp(snapshot_refusal, "write failed")) {
			// An I/O error does not go away by waiting: give up on this request
			printf("macbox: snapshot to %s FAILED (see above); continuing without it\n", path.c_str());
			pending_path.clear();
			last_refusal = NULL;
		} else if (snapshot_refusal != last_refusal) {
			last_refusal = snapshot_refusal;
			printf("macbox: snapshot postponed: %s\n", snapshot_refusal ? snapshot_refusal : "?");
		}
	}
}


/*
 *  Restore, phase B (after InitAll and the personality prctl, before the
 *  tick thread) and resume
 */

static M68kRegisters *resume_regs;
static uint16 resume_sr;
static uint8 resume_fpu[FPU_STATE];

bool snapshot_restore_prepare(uint8 *scratch_base, uint32 scratch_size)
{
	double t0 = mono_now();
	snap_header &h = snap_hdr;
	if (h.ram_size != RAMSize || h.ram_len != RAMSize + ROM_AREA) {
		fprintf(stderr, "macbox: restore: snapshot RAM is %u MB, this instance has %u MB (ramsize)\n",
		        h.ram_size >> 20, (unsigned)RAMSize >> 20);
		return false;
	}
	if ((int)h.cpu_type != CPUType) {
		fprintf(stderr, "macbox: restore: snapshot was taken on a 680%u0, this is a 680%d0\n", h.cpu_type, CPUType);
		return false;
	}
	if ((uint32)scratch_base != scratch_addr || scratch_size != SCRATCH_SIZE) {
		fprintf(stderr, "macbox: restore: ScratchMem not at the snapshot's address\n");
		return false;
	}
	SnapReader r;
	if (!find_chunk("DSKB", r)) return false;
	uint32 nd = r.u32();
	for (uint32 i = 0; i < nd; i++)
		if (!overlay_check_base(i, NULL, &r))
			return false;

	// Mac RAM + ROM: private file mapping over the anonymous one
	void *m = mmap((void *)0, h.ram_len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, snap_fd, h.ram_off);
	if (m != (void *)0) { fprintf(stderr, "macbox: restore: cannot map the RAM image: %s\n", strerror(errno)); return false; }
	double t_map = mono_now();
	if (opt_verify) {
		uint64 s1 = 0, s2 = 0;
		for (uint32 a = 0; a < h.ram_len; a += 4)
			{ s1 += *(const uint32 *)a; s2 += s1; }
		if ((s1 ^ (s2 << 32) ^ (s2 >> 32)) != h.ram_sum) {
			fprintf(stderr, "macbox: restore: RAM image checksum wrong\n");
			return false;
		}
		printf("macbox: restore: RAM image checksum ok\n");
	}

	// Devices
	if (!find_chunk("SCRA", r)) return false;
	r.u32();
	r.get(scratch_base, SCRATCH_SIZE);
	if (!find_chunk("XPRM", r)) return false;
	r.get(XPRAM, XPRAM_SIZE);
	struct { const char *tag; bool (*fn)(SnapReader &); } devs[] = {
		{"DISK", DiskSnapshotRestore}, {"SONY", SonySnapshotRestore}, {"CDRM", CDROMSnapshotRestore},
		{"TIME", TimerSnapshotRestore}, {"ADB ", ADBSnapshotRestore}, {"VIDE", VideoSnapshotRestore},
		{"SCRN", ScreenSnapshotRestore}, {"ETHR", EtherSnapshotRestore}, {"EXTF", ExtFSSnapshotRestore},
		{"AUDI", AudioSnapshotRestore},
	};
	for (size_t i = 0; i < sizeof devs / sizeof devs[0]; i++) {
		if (!find_chunk(devs[i].tag, r) || !devs[i].fn(r)) {
			fprintf(stderr, "macbox: restore: device state \"%.4s\" does not fit this instance\n", devs[i].tag);
			return false;
		}
	}
	if (find_chunk("PTY ", r)) {
		if (!PtySnapshotRestore || !PtySnapshotRestore(r)) {
			fprintf(stderr, "macbox: restore: snapshot has .LinuxPTY state this build cannot restore\n");
			return false;
		}
	}
	if (!find_chunk("SERD", r)) return false;
	for (int i = 0; i < 2; i++) {
		SERDPort *p = the_serd_port[i];
		if (!r.u8()) continue;
		bool open = r.u8(); uint8 ce = r.u8(); bool rd = r.u8(), wd = r.u8();
		uint32 idt = r.u32(), odt = r.u32();
		if (!p) continue;
		p->is_open = open; p->cum_errors = ce; p->read_done = rd; p->write_done = wd;
		p->read_pending = p->write_pending = false;
		p->input_dt = idt; p->output_dt = odt;
	}

	// Clocks: Microseconds() continues from the snapshot's uptime, Time is now
	if (!find_chunk("UPTM", r)) return false;
	uint64 up = r.u64();
	uint32 hi, lo;
	Microseconds(hi, lo);		// initialises host_clock
	tm_time_t now;
	timer_current_time(now);
	int64 base = (int64)now.tv_sec * 1000000000LL + now.tv_nsec - (int64)up * 1000;
	host_clock.tv_sec = base / 1000000000LL;
	host_clock.tv_nsec = base % 1000000000LL;
	WriteMacInt32(0x20c, TimerDateTime());

	// CPU
	if (!find_chunk("CPU ", r)) return false;
	resume_regs = (M68kRegisters *)r.u32();
	resume_sr = r.u16();
	macbox_vcpu.vbr = r.u32();
	macbox_vcpu.alt_sp = r.u32();
	r.get(resume_fpu, sizeof resume_fpu);
	if (r.bad || (uint32)resume_regs >= RAMSize || ReadMacInt16((uint32)resume_regs - 2) != resume_sr) {
		fprintf(stderr, "macbox: restore: saved registers not found on the Mac stack\n");
		return false;
	}
	restored = true;
	double t1 = mono_now();
	printf("macbox: restore: snapshot %016llx (front app \"%s\", %u KB non-zero RAM): init %.3f s, map %.3f s, devices %.3f s; resuming at pc %08x\n",
	       (unsigned long long)h.snap_id, h.app, h.pages_nonzero * 4, t0 - t_start, t_map - t0, t1 - t_map,
	       (unsigned)ReadMacInt32((uint32)resume_regs + 66));
	FlushCodeCache(NULL, 0);
	return true;
}

void snapshot_resume(void)
{
	macbox_mac_resets = 1;			// the boot reset happened before the snapshot: a Restart ends macbox
	macbox_vcpu.sr = resume_sr;		// = EmulatedSR
	macbox_vcpu.pending = InterruptFlags ? 1 << 1 : 0;
	printf("macbox: restore: resumed %.3f s after start\n", mono_now() - t_start);
	macbox_resume(resume_regs, resume_fpu);
}
