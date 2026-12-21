# Snapshots: boot a Mac once, start clones from it

See [Clean System 7.5.3 disks](system753.md) for the Apple installer, disk profiles and QEMU checks.

Goal: boot System 7 to the Finder once, freeze that state, and start new
macboxes from it in about a second instead of a full boot. Clones share the
memory pages they have not changed, and each clone has its own disk.

Status and measurements: section 9. CLI: section 8. Security and trust:
section 10.

## 1. What a snapshot is

A snapshot is one file (`*.msnap`) plus the disk image(s) it was taken
with, which are frozen from then on:

```
offset 0       header (4 KB): magic "MBXSNAP2", version, sizes, offsets,
               snapshot id, bindings (ROM, macbox build, CPU, RAM size,
               prefs digest), CRC32 of the state area, header CRC32
offset 4096    state area: tagged chunks (tag, length, bytes) written by
               each emulated device, padded to 4 KB
ram_offset     Mac RAM + ROM area, exactly as mapped at address 0
               (RAMSize + 1 MB), zero pages left as holes
```

The RAM image is the last part of the file and starts on a page boundary,
so a clone maps it with `mmap(0, ..., MAP_PRIVATE | MAP_FIXED, fd,
ram_offset)`. Pages are read on demand and stay shared (page cache) between
all clones until a clone writes to one; then that clone gets a private copy
(copy-on-write). The ROM area is included because Basilisk patches the ROM
copy at boot and Mac OS writes some state there.

Disks: the snapshot records each disk's identity (path, size, mtime for a
file, CRC32 of the first and the last 64 KB and of 32 blocks of 4 KB spread
over the disk; section 5 on what this does not catch). From then on that disk is
the *base*. Every instance started from the snapshot gets a copy-on-write
overlay: reads come from the base unless the block was written by this
instance, writes go to the instance's own sparse delta file (section 5).
Restore refuses to run without an overlay, and refuses a base that no longer
matches the recorded identity.

## 2. Safe point

The snapshot is taken only at one place: right after the `EMUL_OP_IDLE_TIME`
EMUL_OP returns, i.e. in Basilisk's `SynchIdleTime()` patch
(`rsrc_patches.cpp` patch_idle_time, `emul_op.cpp`). The Process Manager
calls SynchIdleTime from `WaitNextEvent` when the front application has no
events. Additional conditions, all checked:

| condition | why |
|---|---|
| no other EMUL_OP is active (nesting depth 0 after this one) | no host C frames of macbox live on the Mac stack above the saved registers; nothing calls Mac code from host code |
| the SR before the EMUL_OP had IPL 0 | task level, not inside an interrupt handler, Deferred Task or Time Manager task; a fresh interrupt can be taken right after the resume |
| `HasMacStarted()` (WLSC at $CFC) | the Mac finished booting |
| every open ExtFS fork has a known CNID | open ExtFS files are Linux file descriptors kept in the FCB (`fcbCatPos`). The Finder keeps the volume's `Desktop` file open all the time, so these are saved as (FCB, CNID, fork, access mode) and reopened at restore |
| no hot-plugged disk pending, no CD-ROM medium (the empty placeholder drive is fine), no active audio stream, no open serial port reading/writing, no UDP tunnel, no open `.LinuxPTY` session (terminal branch) | these devices keep host state that is not saved (section 4) |
| the Mac is at the screen's own depth, not at a lower one chosen in Monitors | at a lower depth QuickDraw draws into MacBox's shadow screen and holds its address ([desktop.md](desktop.md#lower-screen-depths)). With `--snapshot-exit` the snapshot does not wait for Monitors: in a desktop window MacBox sets the depth back, elsewhere the Mac goes on without the snapshot |
| for the automatic trigger: `CurApName` ($910) is "Finder" | "at the Finder" |

Why here and not at an arbitrary instruction:
- Disk, ExtFS, serial and video I/O in Basilisk are synchronous EMUL_OPs. At
  the idle point none is in progress, so the host side is quiescent and the
  RAM image needs no in-flight request state.
- The CPU state is complete and simple: the SIGILL handler pushed
  D0-D7/A0-A7/SR/PC on the Mac stack (`M68kRegisters`, 70 bytes) and
  `EmulOpTrampoline` pushed the virtual SR word below it. Both are in Mac
  RAM, so they are in the RAM image. Restoring them is exactly the
  trampoline's own epilogue (`snapshot_asm.S` `macbox_resume`).
- The Mac is idle; taking the snapshot costs the user nothing.
- Interrupts are masked (virtual IPL 7) for the whole save, as in any
  EMUL_OP. The 60 Hz thread keeps running; it only sets flags and writes
  `Time` ($20C), which restore overwrites anyway.

FPU registers: host code between the Mac code and the safe point is
ordinary C, so FP0-FP7/FPCR/FPSR/FPIAR are saved with FMOVEM at the safe
point and loaded just before the resume. (At the Finder's idle loop they hold
nothing of value; the Process Manager saves an application's FPU state
itself on a context switch.)

Triggers: `--snapshot-save FILE --snapshot-when finder:SECS` (the first
Finder idle point at least SECS seconds after the Finder first went idle),
or a control FIFO (`--snapshot-ctl FIFO`; commands `snapshot NAME`,
`snapshot-exit NAME`, `screenshot NAME`, `quit`; NAME is a file in the
snapshot directory, section 10). SIGUSR1 (virtual IRQ) and
SIGUSR2 (sampler) are taken, and a FIFO needs no thread: it is opened
`O_RDWR | O_NONBLOCK` and read once per idle point (one syscall per idle
EMUL_OP, which sleeps 10 ms anyway).

## 3. Kernel personality (patches/kernel/0001)

With the fast path on, the kernel keeps per-thread only the *pointer* to
the vCPU block and the flags (`thread_struct.macos_vcpu`, `.macos_flags`)
plus the TRAP range. All virtual CPU state lives in the user-space block
`macbox_vcpu`: virtual SR (also `EmulatedSR`), `pending`, `vbr`, `alt_sp`
and the counters. So:
- save: `sr` comes from the trampoline's saved word (the value before the
  EMUL_OP masked interrupts), `alt_sp` and `vbr` from the block. The kernel
  holds nothing else that the snapshot needs. `pending` is not saved: it
  mirrors `InterruptFlags`, which are saved (`IRQF`) and ORed back into
  the clone's before the resume.
- restore: macbox's normal start-up calls `prctl(PR_M68K_MACOS, ENABLE,
  &macbox_vcpu, flags)` and `PR_M68K_MACOS_TRAPS(0, ROM end)` *before* the
  restore code runs; the restore then fills `sr`, `vbr`, `alt_sp`. The
  counters restart at 0 (they are per process).
- the EMUL_OP that marks the safe point is always delivered as SIGILL (the
  kernel never handles `$71xx`), so the safe point is the same with and
  without the fast path, and a snapshot taken with the fast path can be
  restored without it (`nomacpers`) and the other way round.

This branch includes the personality (it is a fast-forward of the
integration branch `worktree-wf_1288fd86-654-1` at `eab8de9`), and the
tests ran with it on.

## 4. What is saved besides RAM

Restore runs macbox's normal initialisation (`InitAll()`: ROM load and
patch, disk/ether/video/ADB/ExtFS init) with the same prefs, so every
host-side object exists as on a cold boot and everything derived from the
ROM and prefs (patch offsets, slot ROM, drive list order) is identical. It
then maps the RAM image over address 0 and restores the state that Mac OS
created at run time:

| chunk | source | contents |
|---|---|---|
| `CPU ` | snapshot_macbox.cpp | address of the saved register block, saved virtual SR, vCPU `vbr`/`alt_sp`, FPU registers |
| `XPRM` | xpram.cpp | the 256-byte XPRAM |
| `SCRA` | main_macbox.cpp ScratchMem | address and contents of the 64 KB scratch area (fake hardware registers; the ROM's hardware base globals and the nil handle point here) |
| `VIDE` | video.cpp `monitor_desc` | slot id, mode, palette, gamma table address, interrupt/luminance flags, slot parameter block address, frame buffer address |
| `SCRN` | video_fbdev.cpp | frame buffer (or desktop window buffer) geometry, host address and the pixels |
| `DISK`, `SONY`, `CDRM` | disk.cpp, sony.cpp, cdrom.cpp | per drive: drive number, DrvSts address, partition start/size, flags; `acc_run_called`. CDROMInit always adds an empty placeholder drive; its numbers are saved, a drive with a medium is refused |
| `TIME` | timer.cpp | Time Manager tasks (TMTask address) with their wakeup time *relative to now*; the Microseconds() uptime |
| `ADB ` | adb.cpp | mouse position/buttons, key matrix, key and button queues, ADB registers, relative mode |
| `ETHR` | ether.cpp, ether_unix.cpp | `ether_data` (Mac driver globals) and the attached protocol handlers (type -> Mac handler address) |
| `EXTF` | extfs.cpp | ExtFS globals address, drive number, next CNID and the CNID table (id, parent, host name, Mac name); open forks (FCB offset, CNID, data/resource, O_RDONLY/O_WRONLY/O_RDWR). Restore reopens each host file and writes the new descriptor into the clone's FCB, at the resume (after the accounts work's privilege drop, so as the user) |
| `SERD` | serial.cpp | per port: open, error and done flags, Deferred Task addresses (the pending flags are only meaningful once a port is open) |
| `UPTM` | snapshot_macbox.cpp | Microseconds() uptime at the snapshot |
| `DSKB` | disk_overlay.cpp | identity of each base disk (size, mtime, CRC of the first and last 64 KB and of 32 sampled 4 KB blocks) |
| `FLPB` | snapshot_macbox.cpp | identity of each floppy image (path, present, same identity as a disk); a writable floppy is refused at the snapshot |
| `IRQF` | snapshot_macbox.cpp | `InterruptFlags` at the safe point; ORed back before the resume so a pending one-shot source (ADB, Ethernet, Time Manager) is not lost |
| `PTY ` | pty_macbox.cpp | the `.LinuxPTY` driver's unit; the snapshot waits while any Linux Terminal session is open (a session is a Linux process and pty a clone cannot have). A clone starts with an empty session table |
| `RTB ` | rtb_macbox.cpp | Remote Toolbox: the `.LinuxToolbox` driver's unit, the next request id, whether the Mac agent had registered. The snapshot waits while a request is queued, delivered to the agent or being cancelled, or a client waits for an answer. The clone's clipboard bookkeeping starts afresh |
| `PVSR` | pvsr_macbox.cpp | paravirtual SR trampolines (docs/performance-030.md): active, area base (ROM + 1 MB), bytes used, CRC32 of the code. The area is outside the RAM+ROM image, but the image's ROM holds JMPs into it and Mac stacks may hold return PCs in it: a snapshot taken with the patches is only restored into an instance whose area is identical (`MACBOX_PVSR` on, same build, ROM and RAM size); one taken without them has an unpatched ROM image and runs with or without them |
| `AUDI` | audio.cpp and audio_macbox.cpp | Sound Manager globals, mixer state, input driver registration and guest volume. Excludes samples, host devices and microphone permission. |
| `BIND` | snapshot_macbox.cpp | prefs that must match, disk identities |

Not saved, by design:
- TCP/UDP connections in slirp: a clone starts a fresh slirp. MacTCP keeps
  its address (10.0.2.15) and ARP entries; open connections time out or get
  reset. DHCP is not redone (slirp accepts the Mac's address as is).
- Linux file descriptors: disks are reopened (by prefs order), input devices
  and the frame buffer are reopened.
- SCSI Manager state (scsi_dummy: bus free at the safe point), clipboard
  (clip_dummy).

Time:
- `Time` ($20C, seconds since 1904) is set to the host's current local time
  at restore; the 1 Hz tick keeps it up to date as on a cold boot.
- `Ticks` continues from the snapshot value, like a machine that was asleep.
- `Microseconds()` counts from the snapshot's uptime (`host_clock` is moved
  back), so it never goes backwards for Mac code.
- Time Manager wakeups are rebased: a task due 50 ms after the snapshot is
  due 50 ms after the restore.

Screen: the frame buffer is outside Mac RAM (an mmap of /dev/fb0), so its
pixels are saved and written back, and the palette is loaded into the
frame buffer's colour map. No Mac-side redraw is needed. The frame buffer
must be mapped at the same address (QuickDraw's `screenBits.baseAddr`, the
GDevice pixmap and `ScrnBase` hold it), so restore reserves that address
range very early and VideoInit maps the frame buffer there. The geometry
(xres, yres, depth, bytes per row) must match the snapshot. A `--headless`
instance maps anonymous memory at that address instead (no frame buffer, no
input devices); its screen can be dumped with the FIFO's `screenshot`
command.

A Mac in a window of the native desktop (`MACBOX_DESKTOP`, docs/desktop.md)
draws into the window's buffer, a shared mapping that the desktop gives it.
The desktop buffer goes into `SCRN` with its row padding intact. When
smaller, a row encoding uses bit 31 of the byte count as a flag. Each
row starts with a byte of zero followed by the raw row, or a distance of
1–16 rows to copy from earlier output. The parser checks references,
dimensions and exact input length before restoring any device. The
decoder writes straight into the new window. This reduces the amount of
temporary memory and disk I/O needed for patterned or blank screens.
Uncompressed snapshots still use the original pixel layout.

A clone asks the desktop
for a window of the snapshot's size and maps its buffer at the snapshot's
address (`DeskVideoInit`, video_desk.cpp; reserved early as above). The
palette comes back through `VIDE`, which sends it to the desktop. The prefs
binding records where the screen is (`display=`: desktop window, headless,
none or frame buffer), so a snapshot taken on another kind of screen is
refused; the mouse mode (absolute in a window) differs between them.

## 5. Copy-on-write disk overlay (disk_overlay.cpp)

A `disk_generic` (Basilisk's pluggable disk interface, `disk_unix.h`)
registered first in `sys_unix.cpp`'s factory list. It only claims paths
that were registered with `--overlay`/`--snapshot-*`; every other open, and
every open without these options, takes the unchanged path.

Delta file (one per disk per instance):

```
0      header 512 bytes: magic "MBXDELT1", version 2, block size (512),
       block count, data offset, base identity, snapshot id, header CRC32
4096   bitmap, 1 bit per 512-byte block (1 = block is in this delta),
       padded to 4 KB
data   data area: disk byte N is at data + N (sparse file: only written
       blocks take space)
```

- read: runs of blocks are read from the delta or the base.
- write: data goes to the delta, then the bitmap bytes; a write that does
  not cover whole blocks first copies the partial blocks up from the base.
- The bitmap is kept in memory and written through. 512-byte granularity
  needs no copy-up for Mac OS (all its I/O is in whole blocks).
- The base is opened read-only when a delta is active.
- Passthrough mode (no delta yet) is used by the instance that takes a
  snapshot: it writes the base directly until the snapshot, then switches
  to its own delta (`FILE.origin.delta`) so the base stays frozen.

Layer (app Macs, [app-macs.md](app-macs.md)): `--snapshot-save` with
`--overlay` cold-boots on a delta instead of writing the base. At the
snapshot each disk's delta is written to `FILE.layer` (`FILE.layer.N` for
disk N), a read-only file in the same format, and the origin goes on on its
delta. Clones read their own delta, then the layer, then the base; DSKB
records which disks need a layer, and a clone refuses a missing layer or
one of another snapshot or base.

In place (private Macs, [app-macs.md](app-macs.md#private-mac-snapshots)):
`--snapshot-in-place` with `--overlay` and `--snapshot-exit` writes no
layer. The cold boot's delta stays the snapshot's disk: at the snapshot
macbox syncs each delta and writes the snapshot's id into its header (the
`snapshot id` field) before the snapshot file exists, then exits. DSKB
records kind 3 for such a disk. `--restore-in-place FILE --overlay DELTA`
resumes on that same delta, which must still carry the id. The first
write after the restore clears the id, and so does any other macbox that
opens the delta, so a snapshot never resumes on a disk that changed after
it. A user who edits the delta file directly can defeat this check, but
the result runs only in that user's own sandbox. The restored Mac keeps the instance and the PRAM
file of the installation, not a clone's. `--overlay-copy SRC DST` copies a
delta to a new file, only its used blocks (BusyBox `cp` would fill in the
holes of the sparse file), without the snapshot's id.

The same layer gives persistent copy-on-write disks without snapshots:
`--overlay DELTA` on a cold boot keeps the base untouched and reuses DELTA
across runs (its header must match the base).

Locks: each delta is held with `flock(LOCK_EX)` by the one instance that
writes it, so a second macbox given the same `--overlay` fails at start
("in use by another macbox"). A clone holds its base `LOCK_SH`; an origin in
passthrough mode holds it `LOCK_EX` until its snapshot, then `LOCK_SH`. A
macbox started without snapshot options takes no lock, so it can still
open a frozen base read-write; do not do that.

Base identity: size, mtime (image files), CRC32 of the first and last
64 KB, and one CRC32 over 32 blocks of 4 KB at evenly spaced offsets
(256 KB read in all: 0.29 s of the 2.1 s restore in QEMU, read once per
clone). A change to a block device
base that touches none of those blocks is not detected. A full hash would
detect everything but is far too slow for every clone start: reading and
hashing the whole 224 MB test disk (busybox `md5sum /dev/sda`) took 302.8 s
of guest time in QEMU (out/snap17, `FULLHASH` line), against about 2 s for
a whole restore; a 16 MHz 68030 would be slower still. Image files are also protected
by their mtime; for block devices, keep the base read-only.

## 6. Bindings and checks

Refused at restore, with a message naming the difference:
- a file or directory the user cannot trust (section 10);
- header magic/version/CRC, state CRC, and anything the validator rejects
  (section 10);
- ROM: size, checksum (first long) and CRC32 of the first 64 KB of the ROM file;
- macbox build: the GNU build-id note of the running binary (found through
  `getauxval(AT_PHDR)`), so any rebuild invalidates old snapshots;
- CPU type (from /proc/cpuinfo: an 040 snapshot has 040 code paths and
  CPUFlag) and RAM size;
- whether the Mac was told it has an FPU (`fpu_type`, from the host's
  `/proc/cpuinfo` or `MACBOX_FPU`, `docs/duo-230.md` "FPU");
- prefs that shape the machine: rom, ramsize, modelid, cpu, fpu, disk
  list, extfs, ether, nocdrom, nosound, seriala/b, udptunnel, bootdrive,
  bootdriver, idlewait; the floppy list through `FLPB` (paths and images,
  after SonyInit has added its default `/dev/fd0`);
- disk base and floppy image identities; the disks' partition (start and
  size, as the Mac's DiskOpen found it) must lie on the medium; a
  read-only medium is never made writable by a snapshot;
- frame buffer geometry, and the kind of screen (`display=` in the prefs
  binding);
- no overlay given, or an overlay delta that already holds data.

The RAM image's checksum (a 64-bit word sum written at save time) is
checked only with `--restore-verify`, because reading the whole image would
defeat demand paging and cost seconds on a 68030.

## 7. Memory

At startup the read-only, root-owned `/etc/macbox/ROM` can be mapped
privately from the filesystem. Only pages touched by ROM patches or
guest writes become private. A restore replaces that mapping with the
snapshot's exact patched ROM along with Mac RAM. Writable ROMs or files
that fail the sharing checks use the anonymous copy. Administrators
should replace installed ROMs atomically while all Macs are stopped.
Set `MACBOX_SHARE_ROM=0` to force the anonymous copy.

- Clones map the snapshot file `MAP_PRIVATE`: Mac pages never written by a
  clone are the page-cache pages of the snapshot file, shared by all clones.
- On a tmpfs/initramfs root the snapshot file itself lives in RAM; the
  first clone costs only the pages it dirties.
- The snapshot file holes (zero pages of the free Mac heap) cost nothing
  on disk. On tmpfs a read fault on a hole allocates a page in the file,
  so the file grows by the zero pages the clones have touched (about
  300 KB in the tests).
- The test kernel has no `/proc/PID/smaps` (`CONFIG_PROC_PAGE_MONITOR` is
  off to save memory), so the numbers in section 9 come from
  `/proc/PID/status`: pages of the snapshot file mapped by a clone show as
  `RssShmem` (the file is on the initramfs, i.e. shmem) and are the same
  physical pages in every clone; `RssAnon` is the clone's private memory
  (copied Mac pages, macbox heap, scratch, slirp).

## 8. Command line

```
macbox [--config PREFS] [prefs options]
  --snapshot-dir DIR        the snapshot directory (default: the directory of
                            --snapshot-save, else of --snapshot-ctl)
  --snapshot-save FILE      take a snapshot to FILE in the snapshot directory (see --snapshot-when)
  --snapshot-when WHEN      finder:SECS (default finder:5), app:SECS (the startupapp
                            is front and idle), idle:SECS, or ctl (FIFO only)
  --snapshot-exit           exit after the snapshot (default: keep running on FILE.origin.delta)
  --snapshot-ctl FIFO       control FIFO (created 0600 if missing): "snapshot NAME",
                            "snapshot-exit NAME", "screenshot NAME.ppm", "quit";
                            NAME is a file in the snapshot directory
  --restore FILE            start from a snapshot (needs --overlay)
  --restore-install FILE    an installer's first start: seed the empty --overlay
                            delta from the snapshot's layer
  --snapshot-in-place       with --overlay and --snapshot-exit: no layer; the delta
                            stays the snapshot's disk (marked with its id)
  --restore-in-place FILE   resume on the --overlay delta that FILE was taken on
  --restore-verify          also check the RAM image checksum
  --overlay DELTA           copy-on-write overlay for the disk(s): disk 0 uses
                            DELTA, disk N uses DELTA.N; created if missing
  --headless                no frame buffer or input devices; screen in memory
  --overlay-info DELTA      print a delta's header and block count, then exit
  --overlay-copy SRC DST    copy a delta (used blocks only) to a new file, then exit
```

A restored instance uses `DELTA.xpram` for its XPRAM file, so clones do not
overwrite each other's (or the origin's) PRAM.

Typical use (as root or, with the accounts work, as the user):

```
mkdir -m 700 ~/.macbox/snapshots ~/.macbox/deltas
macbox --snapshot-save ~/.macbox/snapshots/finder.msnap --snapshot-exit
macbox --restore ~/.macbox/snapshots/finder.msnap --overlay ~/.macbox/deltas/a.delta
```

## 9. Status and results

Prototype, working in QEMU q800 (68040, 128 MB, 800x600x8, `-icount
shift=6`), System 7.5.3 disk, Mac RAM 32 MB, kernel personality on,
on top of the integration branch at `7e6a7db`. Test driver:
`tools/snapshot/snaptest.py --out out/snapN --icount 6`. All times are
guest time printed by macbox (so they scale with the emulated CPU, not the
Mac host).

Final run with the trust fixes of section 10: out/snap17 (earlier runs:
out/snap13 before the fixes; out/snap14-failed-validate, out/snap15-partial
and out/snap16 are the fix-up runs described below).

| | out/snap17 | out/snap13 (before section 10) |
|---|---|---|
| cold boot, macbox start to first Finder idle (plain, no snapshot options) | **13.67 s** | 14.10 s |
| restore, macbox start to resume | **2.08 s** (init 2.03, map 0.01, devices 0.03) | 1.77 s (init 1.57, map 0.14, devices 0.06) |
| of which: base disk identity (sampled CRCs, read once) | 0.29 s | (head and tail only, read twice) |
| restore, macbox start to first Finder idle | **2.10 s**; second clone while the first runs 2.40 s | 1.80 s; 2.47 s |
| snapshot write (2888 KB non-zero of 33 MB RAM+ROM) | 10.75 s (9.85 s in snap15/16) | 8.74 s |
| full MD5 of the 224 MB base (what a full-hash identity would cost) | 302.6 s | - |
| clone A (frame buffer) `/proc/PID/status` | RssShmem 2680 kB, RssAnon 1364 kB | 2644 / 1984 kB |
| clone B (headless) | RssShmem 3168 kB, RssAnon 1052 kB | 3184 / 1664 kB |

So a clone reaches the Finder about 6.5x faster than a cold boot (7.8x
before the stronger disk identity). The snapshot write is 1-2 s slower than
before; the cause was not isolated (candidates: the save-time validation,
writing Mac memory directly instead of through the buffer).

Tests in out/snap17 (screenshots there):
- origin: cold boot, the driver dismisses the "not shut down properly"
  alert, waits until the desktop is drawn and asks for the snapshot through
  the control FIFO (`snapshot-exit finder.msnap`); `origin exit 0`.
- clone A on the frame buffer: Finder desktop (`a-restored.png`),
  `reopened 1 ExtFS fork(s)` (now at the resume), mouse calibration and
  the Apple menu (`a-menu-about.png`), About This Macintosh
  (`a-about.png`), Cmd-W (`a-closed.png`), Cmd-N "untitled folder"
  (`a-newfolder.png`). Special menu: the pointer lands on Restart, the Mac
  writes 22 blocks to `a.delta` and macbox exits ("Mac reset #2", gone
  after 1 s).
- clone B headless from the same snapshot while A runs (`b-headless.png`:
  the snapshot's desktop without A's folder); `b.delta` stays empty.
- the whole base disk has the same MD5 before and after both clones
  (`BASE-UNCHANGED-WHOLE-DISK`).
- file modes: `finder.msnap`, `a.delta`, `a.delta.xpram`, `b.delta`,
  `b.ppm`, `a.ctl` are all 0600.
- control commands to clone B: `screenshot /etc/evil.ppm`,
  `screenshot ../evil2.ppm` and `snapshot /tmp/x.msnap` are refused;
  `screenshot evil.ppm` where `evil.ppm` was a symlink to /etc/passwd
  replaces the link by a 0600 file and /etc/passwd is unchanged
  (`EVIL-REPLACED-BY-FILE 600`, `PASSWD-UNCHANGED`).
- refused at start (exit 1, before the Mac runs): a control FIFO with mode
  0666, of another user, a regular file, a symlink to a FIFO, a FIFO or
  `--snapshot-save` in a mode-0777 directory; `--restore` of a snapshot
  with mode 0666, owned by uid 65534, with a second hard link, in a
  mode-0777 directory, through a symlink, or truncated; a clone given the
  delta of a running clone ("in use by another macbox").
- a writable floppy (`--floppy f.img`, a blank image mode 0600): "snapshot
  postponed: a writable floppy disk is inserted", no snapshot written.
- the snapshot file copied back to the host (`finder.msnap`) is the
  fuzzer's seed.

Fuzzing (`tools/snapshot/fuzz/run.sh`, ASan + UBSan, host clang on arm64
macOS): 1.0 M mutations of out/snap17/finder.msnap (one open ExtFS fork),
1.1 M of out/snap16/finder.msnap, 1.2 M of the synthetic seed
(`synth.py`, ExtFS items and an open fork): no sanitizer report, no crash;
about half the mutations are accepted (they hit pixels, scratch memory or
names, which have no structure to check), the rest are rejected by every
one of the checks (per-reason counts are printed).

Found by the new checks during these runs:
- the save-time validation refused the first snapshot (out/snap14):
  Time Manager tasks that were installed but never primed have an
  uninitialised wakeup time, saved as a huge relative time that the
  restore would have added to the clock with a signed overflow. Wakeups
  are now clamped to +-1e18 ns at save time.
- The prefs binding first included the floppy and CD-ROM lists, but
  SonyInit/CDROMInit add their default entries after the restore checks the
  binding; floppies are now compared by `FLPB` after InitAll.
- The disk partition (start, size) is set by DiskOpen, i.e. by the Mac, so
  a restore cannot compare it with a fresh instance; it is checked to lie on
  the medium instead.

Not done / known limits:
- A snapshot of a clone (or a second snapshot of the same origin) is
  refused: it would need chained deltas.
- Refused, waiting at the idle point instead: CD-ROM with a medium, active
  playback or recording, open serial port with pending I/O, UDP tunnel
  networking, an open `.LinuxPTY` session, a Remote Toolbox request in
  progress.
- (Before the sandbox merge two clones of the same user shared the Remote
  Toolbox socket. Each clone is now its own instance with its own socket,
  `/run/macbox/UID/INSTANCE-NAME/toolbox`; `MACBOX_INSTANCE` picks one for
  `mactool`, docs/remote-toolbox.md.)
- Clones share the ExtFS directory (`extfs ~/Mac`): it is host files,
  not copy-on-write; two clones writing the same Unix file see each
  other's writes.
- slirp TCP connections do not survive a restore (section 4).
- The base disk identity is sampled (section 5); a change to a
  block-device base that misses the sampled blocks is not detected.
- `pwrite()` from Mac memory at user address 0 fails with EFAULT on this
  kernel (cause not investigated; docs/known-issues.md); only page 0 goes
  through a buffer now, the rest is written directly.
- No S50macbox integration (no boot-time "restore if a snapshot exists"),
  and the snapshot and deltas live wherever the user puts them (on the
  initramfs they are lost at power-off).
- Only tested in QEMU q800 (68040). Not tested on the LC II/IIcx (68030,
  10 MB). The code has no 040-only instructions; the FPU save/load
  (FMOVEM) relies on the kernel's FPU emulation on the FPU-less LC II, as
  all of macbox does. On a diskless machine the snapshot file's pages
  live in RAM, so the snapshot costs its non-zero size (about 3 MB here)
  in addition to the clones.
- Accounts (round 4 integration, docs/integration-round4.md): macbox is
  started as root with `--user USER` and the snapshot options;
  `snapshot_early_init()` runs after `MacboxUserInit()` (so the owner is
  USER), `snapshot_resume()` after `MacboxDropPrivileges()` (ExtFS forks
  are reopened as USER), and a clone keeps the snapshot's XPRAM and its
  `DELTA.xpram` (`load_user_xpram()` does nothing on a restore, so clones
  never share `~/.macbox/xpram`). The ROM's identity is read once at
  start, while still root. Snapshots are not started by `macbox-start`
  (no boot-time restore); they are run by hand, as root, with `--user`.
- `PTY `, `RTB ` and `PVSR` are required chunks with exact layouts in
  `snap_validate`; the hooks are strong symbols now that the Terminal,
  Remote Toolbox and 68030 speed work are in the same tree.
- The fuzzer covers the validator, not the device restore functions (they
  need Basilisk); those only see validated chunks through `SnapReader`. It
  ran on a 64-bit host: the 32-bit pointer-wrap class is avoided by
  construction (only lengths are compared), not by a 32-bit fuzz run.
- A read-only floppy (accepted by the snapshot) was not tested.

## 10. Security and trust

A snapshot file holds all of the Mac's RAM (documents, typed passwords) and
is executable code: restoring it runs its RAM image as the Mac, inside
macbox. A delta holds the clone's disk writes. With the accounts work macbox
starts as root, does its privileged set-up (RAM at address 0, the frame
buffer, the disks, and so also the snapshot's RAM mapping and the deltas)
and only then becomes the user. So snapshot files are judged against *the
user macbox runs as* ("the owner": the accounts branch's `--user`, found
through the weak `MacboxUserName()`, else the effective uid), whether macbox
is root at that moment or not.

Files macbox creates:
- snapshot, its temporary file, screenshots, the origin's delta after a
  snapshot: mode 0600, created with `O_CREAT | O_EXCL | O_NOFOLLOW` in this
  Mac's own staging folder inside the snapshot directory
  (`.macbox-staging-INSTANCE`, 0700, the owner's, made before the sandbox)
  and moved into the snapshot directory with `renameat2(RENAME_NOREPLACE)`.
  A Mac never replaces a file in the snapshot directory: if the name
  exists, the snapshot or screenshot is refused ("remove it first");
- deltas and `DELTA.xpram`: mode 0600, `O_NOFOLLOW`; an existing one must be
  a regular file of the owner's with one link (its mode is reset to 0600).
  A clone's delta must be in a folder of its own: one that holds a
  `.macbox-staging-*` folder (a snapshot directory) is refused, and so is
  any snapshot file or folder inside the Mac's share or state folder;
- the control FIFO: `mkfifo` 0600;
- created by root on the owner's behalf: `fchown` to the owner.

Directories: the snapshot directory, the FIFO's directory, the directory of
a snapshot being restored and the directory of each delta must belong to
the owner or root and must not be writable by group or others; every
ancestor must be the same, or sticky (so a snapshot directory under /tmp is
fine, /tmp itself is not).

Loading a snapshot (`--restore`): the file must be a regular file (no
symlink: `O_NOFOLLOW`), owned by the owner or root, not writable by group
or others, with one hard link (a hard link to a root file planted in the
user's directory is refused), in a trusted directory.

The control FIFO: an existing path is used only if it is a FIFO of the
owner's with mode 0600 (checked with `fstat` on the opened descriptor, the
open uses `O_NOFOLLOW`); anything else is refused, not replaced. Its
`snapshot`, `snapshot-exit` and `screenshot` commands take a file name in
the snapshot directory (or a path whose directory is the snapshot
directory); other paths, `.` names and names starting with `.` are refused.

Validation (`snapshot_format.cpp`, no Basilisk dependencies) runs before
anything in the snapshot is used:
- header: magic, version, header CRC, state offset and length (at most
  16 MB, inside the file), RAM size, RAM image page-aligned, after the
  state, inside the file (so a mapping never reaches past the end of the
  file, which would be SIGBUS);
- chunk table: lengths compared with the bytes left (never pointer sums
  that could wrap on a 32-bit machine), padding inside the area, no
  duplicate tags, no trailing bytes, at most 64 chunks;
- every chunk exactly, with the layout of its device's save code: every
  count is capped; the CPU register block lies in Mac RAM; scratch and
  screen addresses are page-aligned and above Mac RAM+ROM; screen depth,
  size, row length and mapping length agree; ADB queue indices are inside
  their buffers; saved C++ bools copied raw are 0 or 1; Time Manager
  wakeups and the uptime are bounded; ExtFS items form a tree (root items
  first, every parent earlier in the list, unique ids below `next_cnid`),
  every name is one path component (no `/`, `.`, `..`, at most 255
  bytes), depth at most 128 and path at most 512 bytes; open forks name an
  existing item with mode -1/O_RDONLY/O_WRONLY/O_RDWR and an FCB offset
  inside the FCB buffer (checked against the live RAM image again in
  `ExtFSSnapshotRestore`).
The device restore functions still bounds-check every read (`SnapReader`)
and check what depends on this instance (drive counts, disk layout, video
mode index, screen geometry). macbox also runs the validator over the state
it is about to write, so a save function whose layout drifted from the
validator fails at the snapshot, not at a later restore.

Fuzzing: `tools/snapshot/fuzz/run.sh SNAPSHOT [N]` builds the validator for
the host with AddressSanitizer and UBSan and mutates a real snapshot N
times (header fields, chunk lengths, chunk contents, the FCB words in the
RAM image, truncated files; the state is copied into a buffer of exactly
its length as macbox reads it). Result: section 9. The device restore
functions themselves are not part of the host build; they consume only
validated chunks through `SnapReader`.

Media: only `disk` prefs go through the copy-on-write overlay. A floppy
that is writable (an image opened read-write with a disk in the drive)
makes the snapshot wait ("a writable floppy disk is inserted"); use
`floppy *PATH` or a read-only image. Floppy images are part of the prefs
binding and of the identity check (`FLPB`). CD-ROMs with a medium are
refused as before; the ExtFS directory is shared, as before.

Under the sandbox (docs/sandbox.md 2.9): the snapshot directory, the
control FIFO and the deltas are opened before the sandbox, in Linux's own
mount namespace. macbox's Landlock domain then allows, in the snapshot
directory, only adding new files (`MAKE_REG`, and `REFER` to move one in);
every plain-file right in its own staging folder; and a clone's
`DELTA.xpram`. Before the third sandbox review a Mac could read, write,
truncate and remove every file in the snapshot directory. That directory
holds the snapshot every clone maps (`MAP_PRIVATE`: pages not yet copied
show later writes to the file) and, in the documented layout, the clones'
deltas, so Mac code in one Mac could change another Mac's RAM while it ran
or its disk at the next start. Now a Mac can only add names there, and
deltas live elsewhere. A
clone is its own sandbox instance, `INSTANCE-NAME` for `--overlay
NAME.delta` (lock, cgroup, state folder, Remote Toolbox socket), so clones
no longer share a socket. Keep snapshots and deltas outside `/tmp`: the
Mac's `/tmp` is its own.

Remaining trust limits:
- Snapshots are authenticated only by who owns the file; there is no
  signature. Anyone who can write a snapshot the owner trusts (the owner,
  root) can run code as the Mac of whoever restores it.
- Mac code in a Mac that takes snapshots or screenshots can add *new*
  files to its snapshot directory, with any content and the owner's
  ownership. Restore only snapshots you took yourself, by a name you chose;
  a file that appeared there by itself may have been written by a Mac.
- The ancestors of a trusted directory are checked once at start, on the
  descriptors that are then used: since round 4 the directory is opened by
  walking from `/` one component at a time with
  `openat(O_DIRECTORY | O_NOFOLLOW)` and an `fstat` of each descriptor
  (symbolic links on the way are read once and their target is walked the
  same way). The earlier `realpath()` check followed by an open by name
  let a user swap a directory of their own for a symlink in between, and
  root would then have created the user's delta or `.xpram` file in, say,
  `/etc/init.d`. A directory owned by the user can of course still be
  changed by the user afterwards; files are then created through the
  directory descriptor, never by name.
- A macbox started without snapshot options takes no lock on a frozen base.

## Preparing desktop apps before first use

On a writable disk installation, Control Panels → Snapshots lets each user
select which private MacBoxes to prepare after login. SimpleText starts
enabled. Apps routed to the shared Finder are skipped automatically.
After 30 seconds without input the desktop checks one profile at a time,
waiting for idle time between jobs. Preparation runs at low priority and
doesn't show the Mac desktop or activate the app. A foreground launch of
the same variant waits for the save to finish.

Prepare Now also works on a temporary root. It uses the current desktop
depth, memory and System configuration. The launcher checks available RAM,
an 8 MiB disk reserve and an estimated 128 MiB cache budget per user.
These limits apply to preparation, not normal launches. The idle queue
retries a resource deferral once. A cache hit checks for the snapshot and
its layers. Full compatibility checks still run at restore. Use Remove
and confirm Remove All to clear an idle application's variants, then
Prepare Now to rebuild. Keep apps with interactive setup off the idle list.

To test a fresh disk with a frozen minimal base containing SimpleText,
run the following after building the system. The serial root shell is
for this disposable QEMU test only. Omit ROOTSHELL and CMDLINE for a
normal installation.

```sh
APPBASE=out/tiny-verified.dsk APPSET=minimal ROOTSHELL=1 \
  CMDLINE='console=ttyS0 logo.nologo vt.global_cursor_default=0 root=/dev/sda5 ro init=/init desktop macbox rootshell' \
  scripts/make-hda.sh out/prep.hda
python3 tools/appmacs/snapshot-preparation-test.py out/prep.hda
```
