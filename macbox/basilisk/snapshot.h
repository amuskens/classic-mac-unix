/*
 *  snapshot.h - macbox snapshot/restore of a booted Mac (docs/snapshots.md)
 *
 *  Each emulated device saves its run-time state as one tagged chunk. The
 *  bytes are host-order raw values: a snapshot is bound to one macbox
 *  build, so there is no need for a portable encoding.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_SNAPSHOT_H
#define MACBOX_SNAPSHOT_H

#include <string.h>
#include <string>
#include <vector>

#include "disk_unix.h"

struct M68kRegisters;

// Output buffer for one chunk
struct SnapBuf {
	std::vector<uint8> v;
	void put(const void *p, size_t n) { const uint8 *b = (const uint8 *)p; v.insert(v.end(), b, b + n); }
	void u8(uint8 x) { put(&x, 1); }
	void u16(uint16 x) { put(&x, 2); }
	void u32(uint32 x) { put(&x, 4); }
	void u64(uint64 x) { put(&x, 8); }
	void str(const char *s) { uint32 n = s ? strlen(s) : 0; u32(n); put(s, n); }
};

// Input cursor over one chunk; any overrun sets bad and returns zeros
struct SnapReader {
	const uint8 *p, *e;
	bool bad;
	SnapReader() : p(NULL), e(NULL), bad(true) {}
	SnapReader(const uint8 *b, size_t n) : p(b), e(b + n), bad(false) {}
	bool get(void *d, size_t n) {
		if (bad || (size_t)(e - p) < n) { bad = true; memset(d, 0, n); return false; }
		memcpy(d, p, n); p += n; return true;
	}
	uint8 u8() { uint8 x; get(&x, 1); return x; }
	uint16 u16() { uint16 x; get(&x, 2); return x; }
	uint32 u32() { uint32 x; get(&x, 4); return x; }
	uint64 u64() { uint64 x; get(&x, 8); return x; }
	std::string str() {
		uint32 n = u32();
		if (bad || (size_t)(e - p) < n) { bad = true; return std::string(); }
		std::string s((const char *)p, n); p += n; return s;
	}
	bool done() const { return !bad && p == e; }
};

// Why a save function refused (shown in the log; NULL = ok)
extern const char *snapshot_refusal;

// Per-device save/restore (implemented next to each device's state).
// Save returns false (and sets snapshot_refusal) if the device is not at a
// state that can be saved; the snapshot is then retried at a later safe point.
bool DiskSnapshotSave(SnapBuf &b);		bool DiskSnapshotRestore(SnapReader &r);
bool SonySnapshotSave(SnapBuf &b);		bool SonySnapshotRestore(SnapReader &r);
bool CDROMSnapshotSave(SnapBuf &b);		bool CDROMSnapshotRestore(SnapReader &r);
bool TimerSnapshotSave(SnapBuf &b);		bool TimerSnapshotRestore(SnapReader &r);
bool ADBSnapshotSave(SnapBuf &b);		bool ADBSnapshotRestore(SnapReader &r);
bool VideoSnapshotSave(SnapBuf &b);		bool VideoSnapshotRestore(SnapReader &r);
bool ExtFSSnapshotSave(SnapBuf &b);		bool ExtFSSnapshotRestore(SnapReader &r);
bool AudioSnapshotSave(SnapBuf &b);		bool AudioSnapshotRestore(SnapReader &r);
bool EtherSnapshotSave(SnapBuf &b);		bool EtherSnapshotRestore(SnapReader &r);	// ether_unix.cpp
// video_fbdev.cpp: frame buffer geometry, address and pixels
bool ScreenSnapshotSave(SnapBuf &b);	bool ScreenSnapshotRestore(SnapReader &r);
bool ScreenSnapshotPPM(const char *path);

// snapshot_macbox.cpp, called from main_macbox.cpp (small marked hooks)
extern volatile int snapshot_emulop_depth;	// EMUL_OPs in progress
void snapshot_parse_args(int argc, char **argv);	// consumes its options (sets them NULL)
bool snapshot_early_init(void);		// after PrefsInit/SysInit, before RAM/scratch mmap and InitAll
void *snapshot_scratch_addr(void);	// fixed address for ScratchMem when restoring, else NULL
bool snapshot_restoring(void);
bool snapshot_restore_prepare(uint8 *scratch_base, uint32 scratch_size);	// after InitAll + prctl
void snapshot_resume(void);			// never returns
void snapshot_emulop_done(uint16 opcode, struct M68kRegisters *r);	// after every EMUL_OP

// video_fbdev.cpp hooks: where to map the screen (restore), headless mode
bool snapshot_headless(void);
bool snapshot_fb_fixed(uint32 &addr, uint32 &map_len, uint32 &x, uint32 &y, uint32 &bpp, uint32 &bytes_per_row);

// disk_overlay.cpp
extern disk_factory disk_overlay_factory;
void overlay_register(int index, const char *path, const char *delta, bool passthrough);
bool overlay_any(void);
bool overlay_all_passthrough(void);	// every disk writes its base (no delta yet)
bool overlay_sync_bases(void);		// fdatasync every base (before a snapshot)
bool overlay_switch_to_delta(const char *prefix, uint64 snap_id);	// passthrough -> delta (origin after snapshot)
bool overlay_check_base(int index, const SnapBuf *save, SnapReader *check);	// identity of disk index
void overlay_set_snapshot_id(uint64 id);
void overlay_info(const char *delta);	// --overlay-info

uint32 snapshot_crc32(uint32 crc, const void *p, size_t n);

#endif
