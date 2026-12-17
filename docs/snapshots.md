# Snapshots: boot a Mac once, start clones from it

Goal: boot System 7 to the Finder once, freeze that state, and start new
macboxes from it in about a second instead of a full boot. Clones share the
memory pages they have not changed, and each clone has its own disk.

Status and measurements: section 9. CLI: section 8.

## 1. What a snapshot is

A snapshot is one file (`*.msnap`) plus the disk image(s) it was taken
with, which are frozen from then on:

```
offset 0       header (4 KB): magic "MBXSNAP1", version, sizes, offsets,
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
file, CRC32 of the first and the last 64 KB; a change in the middle of a
block device with the same size is not detected). From then on that disk is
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
| no hot-plugged disk pending, no CD-ROM medium (the empty placeholder drive is fine), `nosound`, no open serial port reading/writing, no UDP tunnel, no open `.LinuxPTY` session (terminal branch) | these devices keep host state that is not saved (section 4) |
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
or a control FIFO (`--snapshot-ctl FIFO`; commands `snapshot FILE`,
`snapshot-exit FILE`, `screenshot FILE`, `quit`). SIGUSR1 (virtual IRQ) and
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
  mirrors `InterruptFlags`, which start empty after a restore.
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
| `SCRN` | video_fbdev.cpp | frame buffer geometry, host address and the pixels |
| `DISK`, `SONY`, `CDRM` | disk.cpp, sony.cpp, cdrom.cpp | per drive: drive number, DrvSts address, partition start/size, flags; `acc_run_called`. CDROMInit always adds an empty placeholder drive; its numbers are saved, a drive with a medium is refused |
| `TIME` | timer.cpp | Time Manager tasks (TMTask address) with their wakeup time *relative to now*; the Microseconds() uptime |
| `ADB ` | adb.cpp | mouse position/buttons, key matrix, key and button queues, ADB registers, relative mode |
| `ETHR` | ether.cpp, ether_unix.cpp | `ether_data` (Mac driver globals) and the attached protocol handlers (type -> Mac handler address) |
| `EXTF` | extfs.cpp | ExtFS globals address, drive number, next CNID and the CNID table (id, parent, host name, Mac name); open forks (FCB offset, CNID, data/resource, O_RDONLY/O_WRONLY/O_RDWR). Restore reopens each host file and writes the new descriptor into the clone's FCB |
| `SERD` | serial.cpp | per port: open, error and done flags, Deferred Task addresses (the pending flags are only meaningful once a port is open) |
| `UPTM` | snapshot_macbox.cpp | Microseconds() uptime at the snapshot |
| `DSKB` | disk_overlay.cpp | identity of each base disk (size, mtime, CRC of the first and last 64 KB) |
| `PTY ` | pty_macbox.cpp (terminal branch, weak hook) | only written when the build has `PtySnapshotSave` |
| `AUDI` | audio.cpp | `audio_data`, open count, `AudioAvailable` |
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

## 5. Copy-on-write disk overlay (disk_overlay.cpp)

A `disk_generic` (Basilisk's pluggable disk interface, `disk_unix.h`)
registered first in `sys_unix.cpp`'s factory list. It only claims paths
that were registered with `--overlay`/`--snapshot-*`; every other open, and
every open without these options, takes the unchanged path.

Delta file (one per disk per instance):

```
0      header 512 bytes: magic "MBXDELT1", version, block size (512),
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

The same layer gives persistent copy-on-write disks without snapshots:
`--overlay DELTA` on a cold boot keeps the base untouched and reuses DELTA
across runs (its header must match the base).

## 6. Bindings and checks

Refused at restore, with a message naming the difference:
- header magic/version/CRC, state CRC;
- ROM: size, checksum (first long) and CRC32 of the first 64 KB of the ROM file;
- macbox build: the GNU build-id note of the running binary (found through
  `getauxval(AT_PHDR)`), so any rebuild invalidates old snapshots;
- CPU type (from /proc/cpuinfo: an 040 snapshot has 040 code paths and
  CPUFlag) and RAM size;
- prefs that shape the machine: rom, ramsize, modelid, cpu, fpu, disk list,
  extfs, ether, nocdrom, nosound, seriala/b, udptunnel, bootdrive,
  bootdriver, idlewait;
- disk base identities;
- frame buffer geometry;
- no overlay given, or an overlay delta that already holds data.

The RAM image's checksum (a 64-bit word sum written at save time) is
checked only with `--restore-verify`, because reading the whole image would
defeat demand paging and cost seconds on a 68030.

## 7. Memory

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
  --snapshot-save FILE      take a snapshot to FILE (see --snapshot-when)
  --snapshot-when WHEN      finder:SECS (default finder:5), idle:SECS, or ctl (FIFO only)
  --snapshot-exit           exit after the snapshot (default: keep running on FILE.origin.delta)
  --snapshot-ctl FIFO       control FIFO (created if missing): "snapshot FILE",
                            "snapshot-exit FILE", "screenshot FILE.ppm", "quit"
  --restore FILE            start from a snapshot (needs --overlay)
  --restore-verify          also check the RAM image checksum
  --overlay DELTA           copy-on-write overlay for the disk(s): disk 0 uses
                            DELTA, disk N uses DELTA.N; created if missing
  --headless                no frame buffer or input devices; screen in memory
```

A restored instance uses `DELTA.xpram` for its XPRAM file, so clones do not
overwrite each other's (or the origin's) PRAM.

## 9. Status and results

Prototype, working in QEMU q800 (68040, 128 MB, 800x600x8, `-icount
shift=6`), System 7.5.3 disk, Mac RAM 32 MB, kernel personality on,
on top of the integration branch at `7e6a7db`. Test driver:
`tools/snapshot/snaptest.py --out out/snapN --icount 6`. All times are
guest time printed by macbox (so they scale with the emulated CPU, not the
Mac host); runs out/snap8 to out/snap13 agree within half a second.

| | out/snap13 (final run) |
|---|---|
| cold boot, macbox start to first Finder idle (plain, no snapshot options) | **14.10 s** (snap12 13.85, snap10 14.31, snap9 14.24, snap8 14.06) |
| same, origin instance (passthrough overlay) | 13.88 s |
| restore, macbox start to resume | **1.77 s** (init 1.57, map 0.14, devices 0.06) |
| restore, macbox start to first Finder idle | **1.80 s**; second clone while the first runs 2.47 s |
| snapshot write (2888 KB non-zero of 33 MB RAM+ROM, through the bounce buffer) | 8.7 s; file 35 MB apparent, about 3.3 MB allocated |
| clone A (frame buffer) `/proc/PID/status` | RssShmem 2644 kB (shared snapshot pages), RssAnon 1984 kB |
| clone B (headless) | RssShmem 3184 kB, RssAnon 1664 kB |

So a clone reaches the Finder about 7.8x faster than a cold boot, and most
of its restore time is macbox's ordinary start-up (ROM load and patch,
InitAll, frame buffer, slirp), which a cold boot also pays. Each further
clone costs about 1.5-2 MB of private memory; the 2.5-3 MB of Mac pages it
reads are shared with the other clones.

Tests (screenshots in out/snap13 unless noted):
- snapshot at the Finder: origin cold boots, the driver waits for the
  "not shut down properly" alert and dismisses it with Return, the snapshot
  is taken 10 s after the first Finder idle point and macbox exits
  (`origin exit 0`).
- clone A restores on the frame buffer and shows the same Finder desktop
  (`a-restored.png`); the Finder's open ExtFS Desktop file was reopened
  (`reopened 1 ExtFS fork(s)`). Mouse: the Apple menu opens by
  press-and-drag (`a-menu-about.png`) and "About This Macintosh" opens its
  window (`a-about.png`, at the right edge where it was last placed);
  keyboard: Cmd-W closes it (`a-closed.png`), Cmd-N makes an "untitled
  folder" (`a-newfolder.png`); the menu-bar clock shows the host's current
  time, not the snapshot's. In out/snap8, where the snapshot had the alert
  up, a mouse click on its OK button dismissed it in the clone
  (`a-ok-clicked.png`).
- clone B restores headless from the same snapshot while A runs; its screen
  (dumped through the control FIFO) still shows the snapshot's desktop
  without A's folder (`b-headless.png`).
- Special menu in clone A (the driver aims at Shut Down but the pointer
  lands on Restart, `a-shutdown-item.png`): the Mac flushes its caches
  (22 blocks to `a.delta`; blocks 2-5, the volume header and bitmap,
  differ from the base) and macbox exits ("Mac reset #2", "Mac restart
  requested; exiting", gone after 1 s). Before the reset-counter fix the
  clone re-ran the ROM and hung (out/snap11).
- disks: `b.delta` stayed empty (0 blocks) while A wrote 22 blocks to its
  own delta; the base's first 16 MB have the same MD5 before and after
  both clones ran (`BASE-UNCHANGED`). In out/snap12 B later wrote its own
  copy of block 2067.

Not done / known limits:
- A snapshot of a clone (or a second snapshot of the same origin) is
  refused: it would need chained deltas.
- Refused, waiting at the idle point instead: CD-ROM with a medium, sound
  (`nosound` required), open serial port with pending I/O, UDP tunnel
  networking, an open `.LinuxPTY` session (terminal branch, once its hooks
  are added).
- Clones share the ExtFS directory (`extfs /home/mac`): it is host files,
  not copy-on-write; two clones writing the same Unix file see each
  other's writes.
- slirp TCP connections do not survive a restore (section 4).
- The base disk identity is size, mtime (files) and CRC32 of the first and
  last 64 KB; other changes to a block-device base are not detected.
- `pwrite()` from Mac memory at user address 0 fails with EFAULT on this
  kernel (cause not investigated); macbox falls back to copying through a
  256 KB buffer, which makes the write a few seconds slower.
- No S50macbox integration (no boot-time "restore if a snapshot exists"),
  and the snapshot and deltas live wherever the user puts them (on the
  initramfs they are lost at power-off).
- Only tested in QEMU q800 (68040). Not tested on the LC II/IIcx (68030,
  10 MB). The code has no 040-only instructions; the FPU save/load
  (FMOVEM) relies on the kernel's FPU emulation on the FPU-less LC II, as
  all of macbox does. On a diskless machine the snapshot file's pages
  live in RAM, so the snapshot costs its non-zero size (about 3 MB here)
  in addition to the clones.
