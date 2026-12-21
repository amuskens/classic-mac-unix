/*
 *  snapshot.h - macbox snapshot/restore of a booted Mac (docs/snapshots.md)
 *
 *  Each emulated device saves its run-time state as one tagged chunk. The
 *  bytes are host-order raw values: a snapshot is bound to one macbox
 *  build, so there is no need for a portable encoding. The chunk layouts
 *  are mirrored by the validator in snapshot_format.cpp, which checks a
 *  snapshot completely before any device restore runs.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#ifndef MACBOX_SNAPSHOT_H
#define MACBOX_SNAPSHOT_H

#include "disk_unix.h"

struct M68kRegisters;

#include "snapshot_format.h"		// SnapBuf, SnapReader, file format, validation

// Why a save function refused (shown in the log; NULL = ok)
extern const char *snapshot_refusal;
// Set with snapshot_refusal: waiting will not help, give this snapshot up
extern bool snapshot_refusal_final;
bool snapshot_preparing_app(void);

// Per-device save/restore (implemented next to each device's state).
// Save returns false (and sets snapshot_refusal) if the device is not at a
// state that can be saved; the snapshot is then retried at a later safe point
// (unless snapshot_refusal_final is set as well).
bool DiskSnapshotSave(SnapBuf &b);		bool DiskSnapshotRestore(SnapReader &r);
bool SonySnapshotSave(SnapBuf &b);		bool SonySnapshotRestore(SnapReader &r);
bool CDROMSnapshotSave(SnapBuf &b);		bool CDROMSnapshotRestore(SnapReader &r);
bool TimerSnapshotSave(SnapBuf &b);		bool TimerSnapshotRestore(SnapReader &r);
bool ADBSnapshotSave(SnapBuf &b);		bool ADBSnapshotRestore(SnapReader &r);
bool VideoSnapshotSave(SnapBuf &b);		bool VideoSnapshotRestore(SnapReader &r);
bool ExtFSSnapshotSave(SnapBuf &b);		bool ExtFSSnapshotRestore(SnapReader &r);
bool ExtFSSnapshotReopen(void);		// after the privilege drop: reopen the saved open forks
bool AudioSnapshotSave(SnapBuf &b);		bool AudioSnapshotRestore(SnapReader &r);
bool EtherSnapshotSave(SnapBuf &b);		bool EtherSnapshotRestore(SnapReader &r);	// ether_unix.cpp
// video_fbdev.cpp: frame buffer geometry, address and pixels
bool ScreenSnapshotSave(SnapBuf &b);	bool ScreenSnapshotRestore(SnapReader &r);
bool ScreenSnapshotPPM(int fd);		// fd: a new file in the snapshot directory

// snapshot_macbox.cpp, called from main_macbox.cpp (small marked hooks)
extern volatile int snapshot_emulop_depth;	// EMUL_OPs in progress
void snapshot_parse_args(int argc, char **argv);	// consumes its options (sets them NULL)
void snapshot_clone_instance(void);	// right after PrefsInit: a clone's own instance name
bool snapshot_early_init(void);		// after PrefsInit/SysInit, before RAM/scratch mmap and InitAll
void *snapshot_scratch_addr(void);	// fixed address for ScratchMem when restoring, else NULL
bool snapshot_restoring(void);
bool snapshot_restoring_in_place(void);
bool snapshot_restore_prepare(uint8 *scratch_base, uint32 scratch_size);	// after InitAll + prctl
void snapshot_resume(void);			// never returns
void snapshot_emulop_done(uint16 opcode, struct M68kRegisters *r);	// after a top-level idle EMUL_OP

// video_fbdev.cpp hooks: where to map the screen (restore), headless mode
bool snapshot_headless(void);
bool snapshot_fb_fixed(uint32 &addr, uint32 &map_len, uint32 &x, uint32 &y, uint32 &bpp, uint32 &bytes_per_row);

// disk_overlay.cpp
extern disk_factory disk_overlay_factory;
void overlay_register(int index, const char *path, const char *delta, bool passthrough);
bool overlay_preopen_deltas(void);	// open the registered deltas before the sandbox
bool overlay_any(void);
bool overlay_all_passthrough(void);	// every disk writes its base (no delta yet)
bool overlay_seed_install(void);
bool overlay_sync_bases(void);		// fdatasync every base (before a snapshot)
bool overlay_switch_to_delta(const char *prefix, uint64 snap_id);	// passthrough -> delta (origin after snapshot)
bool overlay_all_layerable(void);	// every disk on a cold boot's delta (it becomes the snapshot's layer)
bool overlay_write_layer(int index, int fd, uint64 snap_id, uint32 *blocks);
void overlay_set_layer(int index, int fd);	// a clone's layer (before the disk opens)
bool overlay_check_base(int index, const SnapBuf *save, SnapReader *check);	// identity of disk index
void overlay_set_snapshot_id(uint64 id, bool in_place);
bool overlay_stamp_deltas(uint64 snap_id);	// --snapshot-in-place: the deltas are the snapshot's disks
bool snapshot_in_place(void);		// --snapshot-in-place or --restore-in-place
void overlay_info(const char *delta);	// --overlay-info
int overlay_copy(const char *src, const char *dst);	// --overlay-copy: exit status
bool overlay_ident_fd(int fd, loff_t start, loff_t size, base_ident &id);	// identity of a medium

// snapshot_macbox.cpp: files on behalf of the user macbox runs as
// (docs/snapshots.md section 10)
bool snapshot_trusted_dir(const char *dir, std::string &why, std::string *real = NULL);
// Open (and create, 0600) a private read-write file: O_NOFOLLOW, in a
// trusted directory, a regular file with one link owned by the user.
// create_new: O_EXCL. Returns the fd, or -1 with why set.
int snapshot_open_private(const char *path, bool create_new, std::string &why);

// appmac_macbox.cpp (docs/app-macs.md)
const char *appmac_name(void);		// the startupapp pref, or NULL
bool appmac_in_front(void);		// CurApName is the startup application
void appmac_idle(void);			// at each top-level idle point

#endif
