# The System 7 installer app

Status, 2026-12-21: **stage 1 is built and tested in two emulators; nothing
else is built.** The app checks and reports; it installs nothing and sends
no SCSI write command. Its only writes are files, through the File Manager:
the ones the user names in a Save dialog, or two fixed files in unattended
mode. See [Status](#status) for what was run. The rest of the
document is design: it rests on reading the repository, on sizes measured
from files already in `out/`, and on a grep of the Retro68 headers.

Decided by the owner and not reopened here: the installer is a System 7
application that the user runs under their own Mac OS.

## Status

Built (`tools/installer`, `tools/installer/build.sh`, output
`out/installer/CoplandInstaller.bin`, 70 KB MacBinary, creator `CpIn`):

- Welcome, Check, Mac ROM and Disks screens in one window; Save Report, Save
  ROM (Standard File, read back and compared), Choose File (classifies a ROM
  file); unattended mode.
- The rules in `core.c`, tested on the host by `test_core.c` (222 checks):
  pre-flight levels, ROM classes, the sampled blank test, the Copland map, the
  marker block and its rule, CRC-32.
- `scsi.h` declares `SCSIGet`, `SCSISelect`, `SCSICmd`, `SCSIRead` and
  `SCSIComplete` only. There is no SCSI write call in the program.
- Files are written under the name `Copland Installer Temp` in the target
  folder and renamed when complete. In unattended mode `Copland Report` and
  `Mac ROM` are replaced without asking.
- The scan is refused while Virtual Memory is on; it names the ID being read
  in the window title, stops on Command-period, and reports how long it took.
  A disk that is too small is not read.
- An ID is called empty only when the selection got no answer. Any other
  failure is listed as "no clear answer ... Do not use this ID for a new
  disk".
- If the drive queue has an entry that is neither a floppy drive (driver
  `-5`) nor numbered `-(33 + ID)`, no disk is offered or read.

Run, with files already on the development computer and nothing downloaded:

| where | what was seen |
|---|---|
| Host | `test_core`: 222 checks, 0 failed; also clean with the address and undefined-behaviour sanitizers |
| QEMU q800, `images/quadra.rom`, System 7.5.3, 64 MB, 32-bit (`tools/installer/qemu-test.py`, unattended) | 68040, FPU, 32-bit on, 7.5.3, class A. `Mac ROM` written by the app is byte for byte `images/quadra.rom`. Seven SCSI IDs, one verdict each: startup disk in use; 600 MB blank eligible; 24 MB blank too small; bare HFS volume, PC partition table refused; a complete Copland disk "Reinstall or Remove only"; a marker disk "unfinished Copland installation". The six prepared images were not written (`qemu-img compare`, and no cluster allocated in their overlays) |
| The same, driven by keys through the QEMU monitor | Welcome, Check, Mac ROM, Save ROM dialog, Disks, scrolling with the Down key, Save Report dialog. Both files were written where Standard File pointed, the ROM file equal to the ROM |
| Snow SE/30, 8 MB, System 7.0.1 (`tools/installer/snow-test.py`, unattended) | 68030, 68882, `'addr'` 0: Stop "install MODE32"; ROM 256 KB, `'romv'` `0178`, first long `97221136`: class D, no copy offered. ID 0 in use, 600 MB blank eligible, 24 MB blank too small, Copland disk recognised, IDs 3, 4 and 6 empty. Two floppy drives (driver `-5`) did not count as unmatched drives. The scan took 14 emulated seconds. The three images were unchanged afterwards (`cmp`) |
| The same, driven by mouse clicks | Every button used was clicked: Check, Mac ROM, Choose File (the app's own empty data fork: "0 bytes. Too short to be a ROM."), Disks, Scan Again, Save Report, Quit; the About box from the Apple menu. The window title named the ID being read. Command-period stopped the second scan, and the saved report said so. No temporary file was left |
| QEMU q800, 8 MB, zeroed PRAM (24-bit mode), by hand, **before** the review fixes | Stop for 8 MB, Stop "turn on 32-Bit Addressing", Save ROM refused, SCSI scan works in 24-bit mode. Not repeated with the current code |

What stage 1 settled, in emulators only:

- Retro68's default is `-mcpu=68000` (from `gcc -Q --help=target`); the build
  passes `-m68000` explicitly. The same binary ran on the emulated 68040 and
  68030.
- The hand-declared `_SCSIDispatch` selectors work through the Quadra ROM on
  QEMU's ESP and through the SE/30 ROM on Snow's 5380, in 32-bit and 24-bit
  mode, on System 7.0.1 and 7.5.3.
- The `-(33 + ID)` rule matched: the startup disk at ID 0 had driver `-33` in
  both emulators. On the development disk one driver owned four drive queue
  entries, two of them for partitions with no volume (the Linux root and the
  MacBox partition). So "in use" must be decided per driver, as the rule does.
- Disks with no driver (blank, bare HFS, PC table, `ER` with zero drivers,
  marker) were not mounted, got no "initialise?" dialog and were not written
  by Mac OS during these boots.
- Gestalt values seen: q800 `'proc'` 5, `'mmu '` 4, `'fpu '` 3, `'addr'` 7
  (4 in 24-bit mode), `'mach'` 35; SE/30 `'proc'` 4, `'mmu '` 3, `'fpu '` 2,
  `'addr'` 0, `'mach'` 9.

Not run:

- Any real hardware, any BlueSCSI, any third-party disk driver. The Quadra was
  in use by other work.
- Snow's IIcx model; the LC II (MAME); a 68000 or 68020 machine; System 6
  (the "needs System 7" alert); System 7.1, 7.6, 8.x; class B and C ROMs.
  That the binary runs on a 68000 rests on the compiler flag and on a search
  of the disassembly for 68020 instructions, not on a run.
- **Virtual Memory on.** The code refuses to scan then, and the host test
  covers the rule, but the app has not run with Virtual Memory on. One
  attempt was made: on Snow's SE/30, Virtual Memory was turned on in the
  Memory control panel of System 7.0.1, and the next startup stopped at
  "Welcome to Macintosh", before any application. QEMU was not tried. One
  such run is required before the app is tried on real hardware.
- The paths the emulators never produced: an ID with "no clear answer" (a
  busy bus, a device that fails INQUIRY, a device that sends fewer than 36
  bytes), a target that answers "no unit here", and a drive queue entry
  that matches no SCSI ID (a RAM disk, a CD-ROM, a third-party driver).
- The scroll bar with the mouse (scrolling was done with the Down key only),
  Choose File on a real ROM file, a failed write (full or locked volume).
- The scan time on real hardware. 14 seconds is Snow's emulated 5380 with
  one 600 MB blank, one Copland disk and three empty IDs.
- Anything from stage 2 on: no disk write, no Penguin, no Linux-side change.

## How to read the claims

Every claim that matters carries one of these marks.

- **[repo]** read in this repository (file named where useful). The code or
  doc says so; this document did not run it.
- **[measured]** a size or layout measured from a file in `out/` or from the
  Retro68 headers on this computer.
- **[memory]** from general knowledge of Mac OS, Penguin or the Linux kernel.
  Not checked against a source on this computer. Treat as unverified.
- **[unverified]** a design assumption that nobody has tried. Each one is
  repeated in [Open questions](#open-questions) or in the test table.

A sentence with no mark is a design decision of this document, not a fact.

## Goals

1. A user with a supported 68k Mac, a working System 7 and a BlueSCSI can
   install Copland without a modern computer doing any disk building.
2. The package contains nothing of Apple's: no ROM, no System software, no
   snapshots, no Apple disk driver, nothing generated from those.
3. The user's Mac volume stays theirs. The install adds one folder to it and,
   at most, one Startup Items alias. Linux never writes to it.
4. A wrong choice of target disk is prevented by the app, not left to the
   user's care.
5. Every step can be interrupted (power loss, crash, Cancel) and the app can
   be run again to finish or undo it.
6. "Try without installing" starts Linux, writes to no SCSI disk through
   Linux or the SCSI Manager, and leaves at most one settings file of a few
   KB on the startup volume. The Try screen names that file and the app
   deletes it the next time it runs.

## Non-goals

- Installing Mac OS. The user already has it.
- Repartitioning or resizing the user's Mac disk.
- Supporting a Mac with only one disk and no way to add a second (that is the
  HFS-file route, a later experiment, see below).
- Replacing `scripts/make-hda.sh`. Developers keep building whole disks on a
  modern computer; the installer is the route for everyone else.
- User accounts, sandboxing and the ext4 move. The installer follows those
  designs (`docs/accounts.md`, `docs/sandbox.md`, `docs/filesystem.md`) when
  they land. It does not make their decisions.
- PowerPC. `docs/powerpc.md` has its own boot path.

## What the package contains

One HFS volume, "Copland Install", of about 20 to 25 MB.

| item | size | origin | notes |
|---|---|---|---|
| `Copland Installer` | under 300 KB (estimate) | new, `tools/installer`, built with Retro68 | the app this document describes |
| `Penguin` | 142 KB resource fork [measured] | third party, `scripts/snow/penguin/Penguin-19.hqx` | GPL boot loader; its licence text must ship with it |
| `vmlinux` | 3,881,468 bytes today [measured, `out/vmlinux.stripped`] | our build | type `BINA`, creator `PNGN` as today [repo] |
| `Copland Root` | about 15 MB (estimate, see below) | new build step | the Linux root as a block list |
| `Copland Live` | 3 to 4 MB (estimate) | new build step | small initramfs for the live trial; from stage 5 |
| `Read Me`, licences | small | ours | |

Not in the package, and why:

- **The ROM.** A default build copies `images/quadra.rom` into the root as
  `/etc/macbox/ROM` [repo]. The installer build must not: `NO_ROM=1
  scripts/build.sh` leaves it out and stops if one is still there
  ([universal-image.md](universal-image.md), "Beta images without a ROM").
- **`/usr/share/desktop/widgets.bin`**, bitmaps generated from the ROM, and
  **`/usr/share/desktop/application.rsrc`**, an icon taken from Apple's System
  file [repo: `build-in-container.sh:193-197`, `make-hda.sh:189-193`]. Both
  must be produced on the user's machine at first boot from the user's own ROM
  and System file. Whether the desktop draws acceptably before they exist is
  [unverified]; `desktop/src/gfx.c:66-68` already falls back from ROM fonts
  [repo].
- **`appbase.dsk`, `otbase.dsk`, the role disks, snapshots.** All are System
  7.5.3 or contain it [repo].
- **Apple's SCSI driver.** `scripts/hda-assemble.py` copies the driver
  partition from a template disk [repo]. The installer writes no driver
  anywhere. This shapes both the target disk (Mac OS cannot mount it, which is
  wanted) and the delivery format (next paragraph).

### Delivery format

A hard-disk image that Mac OS can mount needs a disk driver in the image, and
the only driver in the repository is Apple's. So the package is delivered as a
**CD image**: a bare HFS volume that the user puts on the BlueSCSI SD card
with a CD name, or burns. The CD-ROM driver is the one already in the user's
System Folder. That a bare HFS volume with no partition map mounts this way on
System 7.0 to 7.6 is [memory] and [unverified]; no 68k CD script exists in the
repo (only the PowerPC ones, unread).

Second form, same files: a MacBinary or BinHex archive for users who move
files another way (BlueSCSI Toolbox, AppleShare, floppies for the app alone).

The app runs from the read-only volume. It never needs to write next to
itself.

### The root as a block list

The Linux root is ext2 today, built by `mke2fs -t ext2 -b 1024 -m 0 -L
aux68root -d` and placed verbatim at a partition start [repo:
`make-hda.sh:264`, `hda-assemble.py:84-97`]. The installer keeps that: the
build makes one ext2 image at a fixed filesystem size, and a new host tool
(`scripts/root-blocklist.py`) turns it into `Copland Root`:

- a header: magic, format version, filesystem block size, filesystem size in
  blocks, number of runs, CRC-32 of the header;
- runs: start block, block count, CRC-32 of the data, then the data.

Runs are of two types. A **data run** is as above. A **zero run** has a start
block and a count and no data: the app writes zeros from a buffer and reads
them back. The tool covers every block that the ext2 block bitmaps mark as in
use and no free block; an in-use block that is all zero goes into a zero run.
The app writes exactly those runs. Free blocks keep whatever the disk had,
which ext2 allows.

The zero runs are needed because inode tables are large. The existing 384 MB
development root (`out/copland-753.hda`, partition 5, made by the same
`mke2fs -t ext2 -b 1024 -m 0` call) has 98,304 inodes of 256 bytes, 2,048 per
8,192-block group: 25.2 MB of inode tables [measured from its superblock].
Scaled to 491,520 blocks that is 60 groups and about 30.7 MB, nearly all of it
zero. Stored as data, the file would be about 45 MB.

Sizes. Without the ROM and the Apple disks the contents are about 13 MB
(12.3 MB unpacked initramfs minus the 1 MB ROM, plus `e2fsck` 1.2 MB and
wallpapers 0.76 MB) [measured sizes, arithmetic not confirmed by a build].
With zero runs the file is those 13 MB plus the non-zero metadata, about
15 MB (estimate). The zeros still have to be written to the disk: about 31 MB
on top of the data, on a first install as on a reinstall, because the app
cannot know that a blank-by-sample disk is zero everywhere.

The installer's `mke2fs` call should also ask for fewer inodes. `-N 32768`
would cut the tables to about 8 MB; the root today uses a few thousand inodes
and each role disk or snapshot is one file. `-I 128` would halve them again
but gives up timestamps after 2038, so it is not proposed. The inode count and
the block list format are fixed only after a real build has been measured
(stage 2). No compression in the first version: a 68030 would spend minutes
inflating, and the file fits the delivery budget without it.

The filesystem size is fixed at package build time, because the root has no
resize tool (only `e2fsck` is added [repo: `make-hda.sh:262`]) and ext2 cannot
grow while mounted [memory]. Proposal: **480 MB**, so the target disk must be
at least 481 MB. Existing development roots hold 43 to 87 MB with one or two
sparse 224 MB app disks inside [measured]; six role disks and snapshots need
more, and the real need is [unverified]. See open question 4.

Build-time values that today's root bakes in [repo: `make-hda.sh:233-249`]:

- `/etc/boot-cmdline`, the exact kernel command line with the random root
  label. `rcS` compares it with `/proc/cmdline` and on a mismatch disables
  autologin, the root shell, the desktop and MacBox [repo: `rcS:39-58`]. The
  check runs only if the file exists.
- `/etc/macbox/bootvol`, `disk /dev/copland-mac` in `/etc/macbox/prefs`.

The label is generated on the Mac at install time, so the image cannot hold
the final command line. The image ships **without** `/etc/boot-cmdline`, and
the first-boot service writes it from `/proc/cmdline` once (trust on first
boot). This weakens the check for exactly one boot. See open question 5.

## What the install puts where

On the user's Mac volume (the startup volume by default, any HFS volume with
room on request), one folder:

```
Copland:
  Start Copland        small app, successor of tools/bootlinux
  Penguin
  vmlinux
  Copland Prefs        Penguin settings for the installed system
  Mac ROM              only if a usable ROM was saved or chosen
  install.conf         text: the completed installation (see below)
  install.pending      text: an installation in progress; absent otherwise
```

Optionally an alias to `Start Copland` in `System Folder:Startup Items`. That
is the only thing an installation puts inside the System Folder, unless
Penguin cannot be driven by a private settings file (see
[Starting Penguin](#starting-penguin)). The live trial's one file is described
under [The live trial](#the-live-trial).

On the target disk, written through the SCSI Manager:

| blocks (512 bytes) | content |
|---|---|
| 0 | driver descriptor record: signature `ER`, block size 512, block count, **zero drivers** |
| 1 to 63 | Apple partition map, two entries (below); unused map blocks zero |
| 64 to 2047 | unused, zero |
| 2048 onward | the ext2 root, at a 1 MB boundary as `hda-assemble.py:51` does |

Partition map entries, fields as `hda-assemble.py:60-67` writes them [repo]:

1. `Apple_partition_map`, name `Apple`, blocks 1 to 63.
2. `Apple_UNIX_SVR2`, name `Copland-<16 hex digits>`, status `0x37`, start
   2048, length = filesystem size.

While the installer is working on a disk, and after "Remove Copland", block 0
holds a **marker** instead of the driver descriptor (next section).

The name is the root label. The kernel finds the root with
`root=PARTLABEL=Copland-<hex>`, which works because
`patches/kernel/0081-mac-partition-labels.patch` copies the map name into the
partition's label [repo]. The 16 hex digits are generated by the app at
install time from the clock, `TickCount` and the microsecond timer.

### The marker block

The installer's first write to a target is a marker in block 0, and block 0
becomes the `ER` descriptor only as the last write. The marker is what ties a
half-written or released disk to the installer; SCSI ID, size and `INQUIRY`
strings are not identity (on a BlueSCSI every fixed image reports the same
strings and the ID comes from the file name [repo:
`bluescsi/src/BlueSCSI_config.h:105, 123-127`, read only]).

```
offset size
  0     8   "CoplMark"
  8     2   version, 1
 10     2   state: 1 = installing, 2 = released
 12    32   the root label, NUL padded
 44     8   nonce, random per attempt, also in install.pending
 52     4   CRC-32 of bytes 0 to 51
 56   456   zero
```

All fields big-endian. The block does not start with `ER`, so Mac OS and
Linux treat the disk as they treat a blank one [memory].

A **marker disk** is the installer's own in every state. The app accepts a
disk as a marker disk only if block 0 parses (magic, version, state, label
form, CRC, zero tail) **and** blocks 1 to 2047 are either all zero or hold
exactly the Copland map for the marker's label in blocks 1 and 2 with blocks 3
to 2047 zero. The second condition is what stops a later user of the disk from
being overwritten: a filesystem or partition table made on the bare disk
without touching block 0 still writes somewhere in the first megabyte (ext2
and HFS at byte 1024, a partition map at block 1, and so on), and then the
disk is "contains data" again. What lies beyond block 2047 is not examined on
a marker disk; it is the old or half-written root.

`tools/installer/core.c` implements the marker and this rule, and
`tools/installer/test_core.c` tests it on the host.

Consequences of the layout:

- **Mac OS never sees this disk.** With no driver in block 0 the ROM loads
  nothing for it at startup, so it has no drive-queue entry, no volume and no
  "initialise this disk?" prompt [memory] [unverified].
- **Linux accepts a map with no driver partition.** The kernel's Mac
  partition parser checks the `ER` signature and block size in block 0 and
  then walks `PM` entries; it does not require a driver [memory]. The kernel
  source is not in the checkout, so this is [unverified] until stage 2 boots.
- **The root is partition 2, not 5.** `/init` accepts only `sd[a-z]5` and
  derives the boot volume as partition 3 and the MacBox volume as partition 6
  of the same disk; `S48volumes:7` has the same test [repo]. Both must change:
  identify the root by its label alone, and take the boot volume and the
  MacBox disks from configuration, not from partition numbers.
- **MacBox disks become files.** There is no partition 6. The console Mac's
  disk becomes `/var/lib/macbox/console.dsk` in the root, like the app Macs'
  `appbase.dsk` [repo]. Today `/etc/macbox/prefs` names a device and
  `macbox-start:16` requires `/dev/sda` [repo]. A file-backed console Mac is
  [unverified].
- **`/etc/macbox/bootvol` must name the user's real startup volume**, so
  MacBox keeps refusing it [repo: `macbox-start:40-45`]. Device names are not
  stable across boots: `/init` already binds the paths per boot "so a later
  boot can have a different SCSI order" [repo: `rootfs/init:67-76`], and
  `macbox-start` compares by device path only. So the volume is **resolved at
  every boot**, never stored: an early script scans the HFS partitions for the
  creation date in `copland.vol`, and binds the result over
  `/etc/macbox/bootvol`, as `/init` does today. If more than one volume has
  that creation date (copied BlueSCSI images do), the one holding
  `Copland:install.conf` with the booted label is taken; if that does not
  decide it, all matches are protected. MacBox's check must then accept a list.
- **`S48volumes` will mount the user's Mac volume read-only** under
  `/Volumes/SCSI` [repo: lines 53-89]. It is read-only, so it is kept. Today
  it exits unless `/etc/macbox/bootvol` exists and the root is `sd[a-z]5`
  [repo: lines 3 and 7]; both gates change. First boot does not depend on this
  mount: `copland-setup` finds and reads the volume itself, before
  `S48volumes` runs (see [First Linux boot](#first-linux-boot)).

### install.conf

Plain text, `key=value`, written by the app and read by the first-boot
service, read-only, from the Mac volume.

`install.conf` always describes the last **completed** installation, or does
not exist. An attempt in progress is recorded in `install.pending`, which has
the same keys plus `nonce` and `state=writing`. The completed record is
replaced only when the new installation is whole: the app writes
`install.new`, flushes, deletes `install.conf` and renames `install.new`. A
reader that finds no `install.conf` but an `install.new` uses that. So a
second install that aborts, or loses power, never costs the record of a
working one.

```
version=1
label=Copland-0e0ae47b7d082077
target_scsi_id=3
target_blocks=2097152
root_format=ext2
root_blocks_fs=491520
mac_volume=Macintosh HD
mac_volume_created=0xB1A2C3D4
copland_dir_id=1234
rom=Mac ROM            (or: rom=none)
rom_checksum=F1ACAD13
system_source=startup  (or: disk, download, later)
system_version=0x0753
machine=53 cpu=5 fpu=3 ram_kb=40960
installer_version=...
startup_alias=1        (the Startup Items alias exists or is to be restored)
penguin_fallback=0     (1: System Folder:Preferences:Penguin Prefs was written)
penguin_backup=0       (1: the user's own Penguin Prefs was saved first)
state=complete
```

The kernel command line carries only the root label and the volume's creation
date (`copland.vol=<hex>`), so the first-boot service can find the right HFS
volume among several. Penguin's command line field is 256 bytes
[repo: `penguin-setup.py:257-261`]; this fits.

## Screens and flow

One window, one screen at a time, Back and Continue buttons, in the style of
Apple's own Installer. Everything is a Dialog Manager dialog; no screen needs
more than the calls the existing apps already use [repo: `tools/terminal`,
`tools/toolbox`].

1. **Welcome.** What Copland is, that nothing of Apple's is included, that the
   target disk will be erased. Buttons: Check This Macintosh, Quit.
2. **Check.** The pre-flight table (next section), one line per check with
   Pass, Warning or Stop and a sentence saying what to do. Stop disables
   Install and Try. A "Save Report" button writes the table to a text file.
3. **Choose.** Three buttons: Install Copland, Try Without Installing, Remove
   Copland (only when `install.conf` is found).
4. **Mac ROM.** What the machine has and whether MacBox can use it; Save ROM,
   Choose ROM File, or Continue Without Mac OS.
5. **System 7.5.3.** The three sources in order, with the one that applies to
   this machine selected. Also "Decide later".
6. **Target disk.** The list of SCSI devices, each eligible or greyed with the
   reason. No default selection.
7. **Confirm.** One sentence naming the SCSI ID, vendor, product and size, and
   what will be erased. Default button is Cancel.
8. **Install.** Progress bar with the current step; Stop asks for
   confirmation and leaves a restartable state.
9. **Done.** Start Copland Now, Start at Every Startup (checkbox), Quit.

The app is also the repair and uninstall tool. Run again, it reads
`install.conf` and the target disk and offers what fits the state it finds.

## Pre-flight checks

Before anything else the app checks that `_Gestalt` exists (compare its trap
address with `_Unimplemented`) and stops with a plain alert on System 6. The
app itself must be 68000 code so that this alert can appear on any Mac.
Retro68's default is `-mcpu=68000` [measured], and the installer's build
script passes `-m68000`. The alert itself has not been seen on System 6.

Selectors are declared in Retro68's `Multiverse.h` lines 6464-6521
[measured by grep]. The header declares few of the result constants, so the
app defines the values below itself. All values are [memory] of Inside
Macintosh and must be checked on the test machines.

| check | selector | reading | result |
|---|---|---|---|
| CPU | `gestaltProcessorType` `'proc'` | 1 = 68000, 2 = 68010, 3 = 68020, 4 = 68030, 5 = 68040 | 4 or 5: pass. 3 or less: stop, "Copland needs a 68030 or 68040". The kernel is built with `CONFIG_M68030` and `CONFIG_M68040` only (`# CONFIG_M68020 is not set` in `out/kernel.config`) and userland with `-m68030` [repo: `config/kernel.fragment:5-11`, `scripts/build-in-container.sh:16`], so a Mac II with a 68851 cannot run it. A 68020 build is not planned |
| MMU | `gestaltMMUType` `'mmu '` | 0 none, 1 AMU, 2 68851, 3 68030, 4 68040 | 2, 3, 4: pass. 0 or 1: stop ("Linux needs a memory management unit") |
| FPU | `gestaltFPUType` `'fpu '` | 0 none, 1 68881, 2 68882, 3 68040 built in | 0: warning. Linux then relies on kernel FPU emulation, which is untested [repo: `docs/hardware-support.md`] |
| RAM | `gestaltPhysicalRAMSize` `'ram '` | bytes | under 16 MB: stop for Install, with "Install Anyway" behind the Option key. 16 to under 32 MB: warning (one Mac, no snapshots). 32 MB up: pass |
| Virtual memory | `gestaltVMAttr` `'vm  '` | bit 0 = VM on | on: stop, "turn off Virtual Memory in the Memory control panel and restart" [memory: Penguin needs it off] |
| 32-bit addressing | `gestaltAddressingModeAttr` `'addr'` | bit 0 = running in 32-bit mode, bit 2 = machine is 32-bit capable | bit 0 set: pass. Bit 2 set, bit 0 clear: stop, "turn on 32-Bit Addressing in the Memory control panel and restart". Bit 2 clear: stop, "install MODE32 7.5 or the 32-bit System Enabler"; the package does not include it [repo: `docs/iicx-test.md:15-22`] |
| System version | `gestaltSystemVersion` `'sysv'` | BCD, `0x0753` = 7.5.3 | under `0x0700`: stop. `0x0753`: pass and source 1 is offered. Other 7.x or 8.x: pass, source 1 is not offered |
| File Manager | `gestaltFSAttr` `'fs  '` | bit 1 = FSSpec calls | clear: stop |
| Alias Manager | `gestaltAliasMgrAttr` `'alis'` | bit 0 = present | clear: stop (Penguin's settings use aliases) |
| Machine | `gestaltMachineType` `'mach'` | the numbers Linux takes from Penguin as its model ID: 7 IIx, 8 IIcx, 9 SE/30, 11 IIci, 37 LC II, 48 IIvx, 53 Quadra 610 and the rest of Linux's `bootinfo-mac.h` table (`ci_machine_name`) | information; chooses the wording of the ROM screen. Unknown values are shown as numbers, never a stop |
| ROM | `gestaltROMSize` `'rom '`, `gestaltROMVersion` `'romv'`, first long at `LMGetROMBase()` | size in bytes; `0x067C` = 32-bit-clean family, `0x0178` = Mac II family [repo: `rom_patches.h:25-31`] | see ROM handling |
| Free disk | `PBHGetVInfoSync` on the chosen Mac volume | free bytes | less than kernel + Penguin + ROM + 1 MB (about 7 MB): stop, offer another volume |
| Free memory for Penguin | `TempFreeMem()` | bytes | less than Penguin's 2 MB minimum partition plus the kernel [measured: SIZE resource 6 MB preferred, 2 MB minimum]: warning with "quit other applications or start with extensions off" |
| Target disk | SCSI scan | see Target disk | none eligible: Install is disabled, Try stays available |
| Other applications | `GetNextProcess` | every process except the Finder and the installer | before any Penguin launch: stop until they are quit (see [Starting Penguin](#starting-penguin)) |

The RAM thresholds come from `docs/hardware-support.md` ("16 MB or more for
one Mac, 32 MB or more for several Macs or snapshots") and from the measured
10 MB case, where a root on disk leaves 2 MB free after `rcS`
[repo: `docs/disk-boot.md:285`]. They are provisional: the minimum has not
been measured [repo]. `macbox-local --prepare` needs 64 MB [repo]; the Check
screen says so on smaller machines.

In 24-bit mode Penguin shows a warning and waits, and with more than 8 MB it
hands Linux a bad memory map [repo: `docs/disk-boot.md:197-199, 335-338`].
That is why 24-bit mode is a stop and not a warning.

`'sysv'` cannot tell 7.5.3 from 7.5.3 Revision 2 [memory]. The host build
uses Revision 2 [repo: `docs/system753.md`]. Whether the difference matters to
MacBox is [unverified].

## ROM handling

MacBox always runs a 32-bit-clean ROM, 512 KB or 1 MB, in 32-bit mode,
whatever the host is [repo: `docs/macbox-design.md:86-94`,
`main_macbox.cpp:1690-1695`]. Only the 1 MB ROM with checksum `F1ACAD13` has
been run. Basilisk's patch offsets were checked identical in `420DBFF3`,
`F1A6F343` and `06684214`, but those were never run
[repo: `docs/macbox-design.md:98-106`].

The app classifies by size, `'romv'` and the first long of the ROM:

| class | machines | what the app does |
|---|---|---|
| A. Tested | first long `F1ACAD13` (Quadra and Centris 610, 650, 800) | "This Macintosh's ROM can run Mac OS under Copland." Save ROM is the default |
| B. Same family, not run | 1 MB, `'romv'` `0x067C`, first long `420DBFF3`, `F1A6F343` or `06684214` | Save ROM, with "not tested; Mac OS may not start" |
| C. 32-bit clean, unknown | any other 512 KB or 1 MB ROM with `'romv'` `0x067C` (IIci, IIsi, LC II and others) | Save ROM, with a stronger warning. MacBox accepts the size; nothing else is known [unverified]. The desktop's ROM fonts need `F1ACAD13` and fall back otherwise [repo: `gfx.c:66-73`] |
| D. Not usable | 256 KB, `'romv'` `0x0178`: SE/30, II, IIx, IIcx | No copy is offered: this ROM cannot run MacBox. "Choose ROM File" lets the user pick a ROM they dumped from their own class A machine. Without one, Linux and the native desktop install and Mac OS under Copland is unavailable |

MODE32 is a separate matter. It makes the user's Mac OS 32-bit so Penguin can
start Linux. It does not make a class D ROM usable by MacBox
[repo: `docs/hardware-support.md`, "Requirements"].

Saving the ROM:

1. Size from `'rom '`, base from `LMGetROMBase()` (low memory `0x02AE`)
   [measured: both are in the headers].
2. Pre-flight has already required 32-bit mode, so the base address is used as
   it is. No `SwapMMUMode` is needed.
3. Write `Copland:Mac ROM` (type `ROM `, creator of the app), read it back and
   compare with memory.
4. Record size and first long in `install.conf`.

A chosen ROM file is checked for size (524,288 or 1,048,576 bytes) and first
long, classified as above, and copied.

The first-boot service copies the file to `/etc/macbox/ROM`, root-owned, mode
0444, single link, as MacBox requires for a shared mapping
[repo: `main_macbox.cpp`, the shared ROM mapping]. This step is built for
images made with `NO_ROM=1`: `/etc/init.d/S04macrom` and
`/usr/sbin/macrom-import` take `Mac ROM` from the top of the Mac startup
volume, its folder `Copland` or its desktop, or from an administrator's
`~/Mac`, check the checksum and these classes, and install classes A to C
([universal-image.md](universal-image.md), "Beta images without a ROM").
They read the volume with libhfs as `nobody`, not through a kernel mount.
`make-universal.sh --no-rom` puts this app on the startup volume, so
Save ROM is at hand on the user's own Mac. The 040 ROM runs on an 030 because MacBox
patches the CPU probe from `/proc/cpuinfo` [repo:
`docs/macbox-design.md:107-110`].

The package never contains a ROM, and the app has no code that fetches one.

## The three System 7.5.3 sources

MacBox has only been built and tested against 7.5.3 [repo]. The role disks
are cut from two inputs: Apple's "Minimal System for any Macintosh" install
after one boot, and an Easy Install donor that supplies SimpleText, MacTCP,
ImageWriter, the Finder Scripting Extension and nine font families
[repo: `tools/appmacs/build753.sh:17-62`, `docs/system753.md:42-49`].

In every case the role disks are built **on the Linux side at first boot**.
The System 7 app only records the choice. Reasons: the role edits already
exist as hfsutils operations and libhfs is built for 68k Linux
[repo: `macbox/folder`, `docs/boot-macbox.md:48-56`]; the app cannot create an
HFS volume on a disk Mac OS cannot mount; and one implementation is easier to
keep right than two.

### Source 1: the startup System Folder

Offered only when `'sysv'` is `0x0753`. With any other version the screen says
"Copland needs System 7.5.3 for the Macs it runs; yours is 7.x" and moves to
sources 2 and 3.

First boot reads the blessed System Folder from the read-only mount of the
user's volume and builds a new HFS volume from it, as `macbox-folder` does for
a loose System Folder: copy both forks, bless, take boot blocks
[repo: `docs/boot-macbox.md:48-56`]. Then the role edits of `mkappdisk.sh` and
`build753.sh` run on that copy: every extension, control panel and startup
item moves to a "(Disabled)" folder, `Shutdown Check` is deleted, and each
role gets its additions [repo].

What it needs and what can go wrong:

- `macbox-folder` limits: 4,096 entries, 16 levels, 128 MiB of fork data,
  and it takes boot blocks "of the installed System 7 app base"
  [repo]. A user's System Folder can exceed the limits, and at first install
  there is no app base to take boot blocks from. The service must copy only
  what the roles keep and read the boot blocks from the user's volume instead.
  New work.
- How Linux reads resource forks from the kernel's HFS mount is [unverified].
  `macbox-folder` expects `.rsrc` files as Linux Finder writes them [repo].
  The safe choice is to read the raw partition with libhfs, read-only, and not
  go through the kernel driver at all.
- The donor files may be missing. A minimal or customised install can lack
  SimpleText, MacTCP, ImageWriter, the Finder Scripting Extension or some of
  the nine fonts. Each role lists what it needs; a role with a missing piece
  is skipped and reported, the others are built.
- A System Folder installed "for this Macintosh" on a IIcx may lack resources
  a Quadra-ROM MacBox needs. [unverified]; the repo's roles all start from
  "for any Macintosh" [repo].
- Third-party extensions are disabled by the role edits, as on the host
  build. A patched System file is copied as it is. [unverified] that such a
  System behaves.

### Source 2: a 7.5.3 install disk or image

The user has Apple's 7.5.3 installation: a CD, a CD image on the BlueSCSI, or
the 19 downloaded segments in a folder. The app asks where (Standard File),
checks that the 19 names or an `Installer` application are there, and records
volume and folder in `install.conf`. Segments in a folder are verified at
first boot against `tools/appmacs/system753.sha256`, which holds one SHA-256
per segment in order [repo]. A CD cannot be verified this way.

### Source 3: download from Apple, from Linux

The System 7 app only records "download". After first boot, when the network
is up, the service fetches the 19 segments from the location in
`tools/appmacs/stage753.py:11-12`
(`download.info.apple.com/.../System_7.5_Version_7.5.3/`), verifies each
against the same checksum list before keeping it, and resumes after an
interruption segment by segment. Total 22,763,648 bytes [measured from the
local cache].

Unknowns:

- Whether Apple's server still serves these files. Not checked, by rule; this
  document's author made no network request.
- **The clock and certificates.** A Mac with a dead clock battery starts in
  1904 or 1956 and Linux takes its time from that clock; nothing in the root
  sets the time (a grep of `rootfs/etc` and `docs/` for `ntpd`, `rdate` and
  `hwclock` finds nothing). A TLS client that validates Apple's certificate
  would then reject it as not yet valid, and validation also needs a CA bundle
  in the root. Decision: **the download does not validate the certificate.**
  The integrity check is the SHA-256 of every segment against the list that
  ships in the root; a segment that fails is discarded. TLS is used only
  because the server requires it. Nothing secret is sent, and what a network
  attacker can do is limited to making the download fail. The Setup window
  still says when the clock is clearly wrong (before 2024), because file dates
  will be wrong too, and offers to set it; that is not a condition for the
  download.
- Whether the root has an HTTPS client. `curl` appears only in the build
  container [repo: `docker/Dockerfile:9`]; no TLS client in the target root
  was found. Adding one costs space and, on a 68030, time. An SSH handshake on
  the Quadra is reported as 30 to 60 s; a TLS handshake should be similar
  [unverified].
- The checksums are project checksums of the North American segments, not an
  Apple signature [repo: `docs/system753.md:6-8`].

### Sources 2 and 3: Apple's Installer, not an unpacker

Both deliver Apple's install set, not a System Folder. Something has to turn
one into the other.

**Decision: run Apple's Installer, inside a MacBox, on the Linux side.**

- It is what the host build already does. `install753.py` runs macbox on the
  staged disks while a person clicks through Apple's Installer, three times
  [repo: `docs/system753.md:24-34`]. The route is known to work in QEMU.
- No unpacker exists in the repository, and the format is two unknown layers:
  the self-mounting segmented image, then the Installer's compressed files.
  Neither is documented in the repo and neither was analysed. `macexpand` is a
  StuffIt decoder and does not apply [repo]. An unpacker is an open-ended
  reverse-engineering job.
- The user sees Apple's licence in Apple's own software.

Why not run Apple's Installer under the user's own Mac OS, before Linux
starts? It needs a blank Mac volume as its target, and the installer app
cannot provide one: the target disk has no driver, by design. The user would
have to supply and initialise a spare volume with their own tools. With
source 3 the segments also arrive on the Linux side, after Mac OS has gone.

What the MacBox route needs:

- **A ROM** (class A to C). Without one, sources 2 and 3 are pointless and the
  app says so on the System screen.
- **A Mac OS to host the Installer.** The host build uses an existing bootable
  7.5.3 disk "only as the installer host" [repo]. On the user's machine the
  only Mac OS present is the user's own, so the host is a temporary copy of
  their startup System Folder, of whatever version. That a 7.0, 7.1, 7.6 or
  8.x System Folder boots in MacBox far enough to run Apple's Installer is
  [unverified] and is the main risk of sources 2 and 3. See open question 2.
- **A blank target volume**, 224 MiB, labelled "Copland System", made with
  libhfs as `stage753.py:68-71` does with `hformat` [repo].
- **The user's clicks.** The MacBox window opens next to a native note that
  lists the choices: Custom Install, System Software, "Minimal System for any
  Macintosh"; then the second run with Easy Install plus Printing,
  ImageWriter. The host flow also boots the result once and sets 256 colours
  in Monitors so that Display Preferences exists [repo]. Whether that step can
  be replaced by writing the display record directly, as
  `scripts/mac-display-colors.py` does for the console role, is [unverified].
- Whether Apple's Installer can be scripted so that the user does not click is
  not covered anywhere in the repo [unverified]. The first version does not
  try.

## The second-disk install, step by step

### What the user prepares

A second SCSI disk of at least 481 MB that holds nothing: on a BlueSCSI, a new
blank image file on the SD card with its own SCSI ID. The Read Me says how to
make one on a modern computer. The BlueSCSI firmware has "send file" Toolbox
commands (`0xD3` to `0xD5` in `src/BlueSCSI_Toolbox.h`, read only by grep), so
creating the image from the Mac may be possible later; `TOOLBOX_API` is 0 in
`BlueSCSI_config.h` and a new image is presumably not attached until the
BlueSCSI restarts. All of that is [unverified] and outside the first stages.

### Finding candidates

The SCSI Manager is not in Retro68's headers: `SCSIGet`, `SCSISelect`,
`SCSICmd`, `SCSIRead`, `SCSIWrite`, `SCSIComplete` and `SCSIStat` have no
declarations [measured by grep]. The app declares the `_SCSIDispatch` selectors
itself with `M68K_INLINE`, as `tools/toolbox/main.c:55` does for two other
traps [repo]. Stage 1 showed the read calls compiling and working through
the Quadra ROM on QEMU's ESP and through the SE/30 ROM on Snow's 5380
[measured, see Status]; on the real chips, and for writes, it is still
[unverified]. The app uses the original SCSI Manager only (one bus). A
Quadra 900 or 950 with two buses is out of scope.

**Not while Virtual Memory is on.** Between `SCSIGet` and `SCSIComplete` the
app holds the bus, and its buffer, stack and code are ordinary application
memory that nothing holds in RAM. With Virtual Memory on the backing store
is on a SCSI disk, so a page fault in that window could not be served
[memory: Inside Macintosh, not from a run]. The app therefore does not touch
the bus when `'vm  '` bit 0 is set; the Disks screen and the report say
"Turn off Virtual Memory ... to list the disks". Stage 2 keeps this rule for
writes.

For SCSI IDs 0 to 6:

1. `INQUIRY`, first for the 5-byte header and then for as many bytes as the
   header announces, 36 at most, because a device that sends fewer bytes
   than were asked for is an error to `SCSIRead`. Three outcomes:
   - the selection gets no answer: the ID is empty. It is named in the line
     "IDs where no device answered";
   - anything else fails (the bus stays busy, the command or the data phase
     fails, the device keeps answering CHECK CONDITION): the ID is listed as
     "no clear answer", not eligible, with "Do not use this ID for a new
     disk". It is never called empty;
   - an answer: the device is listed. A target that answers "no unit here"
     (peripheral qualifier not zero) is listed as not a hard disk.
2. Keep only peripheral type 0 (direct access), not removable.
3. `READ CAPACITY`; require 512-byte blocks. A disk smaller than the root
   needs is refused here and not read.
4. `MODE SENSE` for the write-protect bit.
5. Read blocks 0 to 2047 and the last 2048 blocks, plus 64 blocks at each of
   32 evenly spaced places, 64 KB per transfer. The window title names the
   ID being read. Command-period, read from the keyboard state between
   transfers, stops the scan; the disk being read and the IDs after it are
   then listed as "not examined".

### Deciding eligibility

A disk is **eligible** only if all of these hold:

- **Mac OS is not using it.** No entry in the drive queue belongs to a driver
  whose reference number is `-(33 + ID)`, the SCSI driver numbering
  convention [memory], no mounted volume has that driver, and the device is
  not the one the startup volume or the app's own volume lives on (found from
  the volume's `ioVDRefNum`, as `bootlinux.c:79-86` does [repo]). Such a disk
  is not read at all. Stage 1 showed the convention holding for Apple's driver
  on QEMU and for the driver of the Snow test disk, and showed that one driver
  can own several drive queue entries, including entries for partitions with
  no volume [measured, see Status]. That third-party drivers and the
  BlueSCSI's images follow the convention is still [unverified]. The blank
  test below is a backstop for the blank verdict only: a Copland or marker
  disk is not blank, and Reinstall and Remove will write to one. So there is
  a second test that does not rest on the numbering: **if the drive queue
  has any entry that is neither a floppy drive (driver `-5`) nor numbered
  `-(33 + ID)`, the app cannot tell which SCSI disks are unused, and it
  offers none and reads none.** It names the drive and driver number, and
  says it may be a RAM disk, a CD-ROM or a hard disk with an unknown driver.
  This is deliberately too strict (a RAM disk blocks the install); it is to
  be relaxed only with evidence from real machines, and Reinstall and Remove
  in stage 2 must obey it as well.
- **It is blank, or it is the installer's own.** *Blank* means every block
  read in step 5 is zero. A *Copland disk* means block 0 is `ER` with zero
  drivers, the map has exactly the two entries above with a `Copland-` name
  (both entries say the map has two entries; the root starts at block 2048,
  has a length above zero and ends on the disk), and blocks 3 to 2047 are
  zero. The root's length is not required to be exactly 480 MB while the
  root size is an open question. A *marker disk* is defined under
  [The marker block](#the-marker-block).
- It is a fixed disk with 512-byte blocks, is not write-protected and is at
  least as large as the root needs. If `MODE SENSE` gives no answer the
  write-protect state is unknown and does not block; a protected disk then
  fails at the marker write, before anything else.

Blank is a sampled property: about 3 MB of the disk is read, not all of it.
A disk with data only between the samples and nothing in its first or last
megabyte would pass. No filesystem or partition scheme known to the author
looks like that, and reading a whole disk on a 5380 machine takes too long to
do for every ID on every scan.

Everything else is listed greyed, with the reason in plain words: "in use by
Mac OS (startup volume Macintosh HD)", "contains a Macintosh partition map",
"contains a PC partition table or boot sector", "contains a Macintosh volume",
"contains a Linux filesystem", "contains data (block N)", "too small (240 MB,
481 MB needed)", "write-protected". Several reasons are shown together.

**There is no override.** A disk with anything on it cannot be chosen. A user
who wants to reuse one erases it with their own disk tool first. This is the
main protection against a wrong choice: the installer can only ever write to a
disk that was empty or that it wrote itself. Its own disks it can always take
back: a Copland disk through Reinstall or Remove, a marker disk through
Install.

A Copland disk is eligible for "Reinstall" and "Remove" only, behind its own
confirmation that names the label and says the Linux system and all user files
on it will be erased. If `install.conf` names a different label, the dialog
says the disk belongs to another installation. A marker disk is offered for
Install like a blank one, with its label and state shown ("unfinished Copland
installation", "released by Remove Copland").

### Confirming

The list has no default selection. The Confirm screen repeats ID, vendor,
product, revision and size from `INQUIRY` and `READ CAPACITY`. Cancel is the
default button. Return and Enter cancel.

### Writing

Order matters. The disk carries the marker from the first write to the last,
and is a valid Copland disk only after the last.

1. On the Mac volume: remove the Startup Items alias if there is one, so that
   no startup tries to boot a disk that is about to change. Write
   `install.pending` with `state=writing`, the new label, a new nonce and the
   target's ID and size (hints for the wording only). `FlushVol`.
   `install.conf` of an earlier installation is left alone.
2. Re-run the eligibility checks on the chosen ID. Any difference from what
   the user confirmed aborts with nothing written to the target.
3. Write the marker (state installing, new label, nonce) to block 0 and read
   it back. This is the first write to the target. On a Copland disk it
   replaces the `ER` block, so the old system is gone from this point; on a
   write-protected disk it fails here.
4. Zero blocks 1 to 63 if they are not zero (reinstall, or a marker disk that
   still had its map). Read back.
5. Write the runs of `Copland Root` at block 2048 + offset, in chunks of at
   most 64 KB: data runs from the file, zero runs from a zeroed buffer. After
   each run, read it back and compare its CRC-32 with the one in the file
   (zero runs: compare with zero). A mismatch retries once, then aborts.
6. Write the partition map, blocks 1 to 63. Read back and compare.
7. Write the `ER` block over the marker in block 0. Read back and compare.
   One block, so the change from "marker disk" to "Copland disk" is a single
   write.
8. Copy `Penguin`, `vmlinux` and `Start Copland` into the `Copland` folder;
   save the ROM if chosen; write `Copland Prefs` (next section).
9. Write `install.new` with `state=complete`, `FlushVol`, delete
   `install.conf`, rename `install.new` to `install.conf`, delete
   `install.pending`, restore or create the Startup Items alias if the user
   wants one. `FlushVol`.

A power loss or a Stop at any point leaves one of the states in
[Failure and recovery](#failure-and-recovery), and none of them needs
anything but the marker on the disk to be recognised.

Time: about 15 MB of data plus about 31 MB of zeros (8 MB with fewer inodes),
written and read back, so roughly 90 MB of transfer. Estimated two to four
minutes on the Quadra and ten or more on a 5380 machine [unverified; no
transfer rate through the SCSI Manager has been measured].

The 128 KiB transfer cap that `/init` applies is a QEMU-only workaround on the
Linux side [repo: `docs/known-issues.md`]; the 64 KB chunk keeps the Mac side
under it anyway.

### Starting Penguin

Today Boot Linux launches Penguin with no parameters, and Penguin reads
`System Folder:Preferences:Penguin Prefs`: kernel alias, ramdisk alias,
command line, ramdisk flag, boot delay [repo: `bootlinux.c:115-120`,
`penguin-setup.py`]. The settings hold Alias Manager records, so they are
specific to the volume and must be made on the machine [repo]. The app makes
them with `NewAlias`; the record layout is the one `penguin-setup.py` edits
(`Cmdl`, `Rb01` bit 31, `BDly`, `alis` 128 and 129) [repo].

Preferred: the app writes the settings as `Copland:Copland Prefs` and `Start
Copland` launches Penguin with that file as a document, leaving the user's
own Penguin settings alone. Penguin's binary has an open-document handler that
calls `read_prefs`, a file reference for the settings type and the string
"Auto Boot On Prefs File Open" [measured from the local `.hqx`]. That it boots
unattended this way, which record holds that option (`Pb01` bit 31 is a
guess), and whether launch parameters work on 7.0 and 7.1 or an `odoc` event
must be sent after launch, are all [unverified].

Fallback if that fails: write `System Folder:Preferences:Penguin Prefs`. An
existing file is first saved as `Penguin Prefs (before Copland)`, **only if no
file of that name exists yet**: on a re-run, Reinstall, Repair or Finish the
existing `Penguin Prefs` is Copland's own and must not replace the user's
saved one. `install.conf` records `penguin_fallback=1` and whether a backup
was taken (`penguin_backup`). Uninstall restores the backup if there is one
and otherwise deletes the file it wrote.

Command line for the installed system:

```
root=PARTLABEL=Copland-<hex> rootfstype=ext2 ro rootwait init=/init
console=tty0 console=ttyS0 desktop copland.vol=<hex>
```

`macbox` is not on the command line at first boot: there is no ROM in the
root and no Mac OS disk yet. The first-boot service enables MacBox when the
pieces exist. This matches today's `MAC_ON_DEMAND` builds, which have
`desktop` without `macbox` [repo: `docs/disk-boot.md:380-392`].

**One launch routine.** Every start of Penguin goes through the same code,
shared by `Start Copland`, "Start Copland Now" on the Done screen and the live
trial:

1. **Check that there is something to boot** (not for the trial). Read
   `install.conf`; require `state=complete` and no `install.pending`; scan the
   SCSI bus for a Copland disk with that label (read commands only). If any of
   this fails, stay in Mac OS and say why in a notification: "Copland was not
   started: its disk (Copland-...) was not found", or "an installation is not
   finished; open Copland Installer". Without this, a missing BlueSCSI image
   or an interrupted reinstall leaves the Mac waiting in Linux at every
   startup, because the command line has `rootwait` and waits without limit,
   and every such attempt leaves the startup volume dirty. Step 1 of Writing
   removes the alias for the same reason; this check covers a removed image
   and a moved SD card.
2. **Check for other applications.** List the running processes
   (`GetNextProcess`). If anything but the Finder and the launcher itself is
   running, do not launch: at startup `Start Copland` waits and tries again
   (other startup items may still be opening); when started by the user, the
   app lists the applications and asks the user to quit them. Penguin jumps
   into Linux without quitting anything, and `FlushVol` does not save a
   document that exists only in another application's memory.
3. **`FlushVol` on every mounted volume.** Boot Linux does not, and unwritten
   Mac OS cache contents are lost [repo: `docs/known-issues.md:207-210`].
4. Launch Penguin.

Penguin does not unmount Mac volumes, so the startup volume is left marked
dirty [repo: `docs/disk-boot.md:148-150`]; Mac OS checks it at its next
startup. The app says so on the Done and Try screens.

Holding Shift while the Finder starts skips Startup Items, and Cancel during
Penguin's delay returns to the Finder [repo: `docs/disk-boot.md`]. The Read Me
says so.

## The live trial

"Try Without Installing" starts Linux with a root that lives only in RAM.
Linux mounts nothing read-write and the app sends no SCSI write.

Nothing is copied to the user's disk. Penguin's kernel and RAM disk settings
are aliases, and the app points them at `vmlinux` and `Copland Live` **on the
package volume**, read-only CD or not (`penguin-setup.py` already builds
aliases to files on another volume [repo]). The one thing that must be
written is Penguin's settings file itself, a few KB, because the package
volume may be read-only:

- With the document route (see [Starting Penguin](#starting-penguin)) it is
  `Copland Trial Prefs` in `System Folder:Preferences`. The Try screen says
  "This writes one small file, Copland Trial Prefs, to your Preferences
  folder", checks that the volume has 64 KB free, and the app deletes the
  file the next time it is launched. No `Copland` folder is created.
- With the fallback route Penguin reads only `Penguin Prefs`. If the user has
  none, the app writes one and deletes it at its next launch, as above. If the
  user has one, the trial must not lose it: the app saves it as `Penguin Prefs
  (before Copland)` (only if no such file exists), and puts a copy of `Start
  Copland` named `Copland Cleanup` in Startup Items, which at the next Mac OS
  start puts the user's file back and deletes itself. The Try screen lists
  both files before the user agrees. Whether this case is worth having at all
  depends on the document route failing; see the unknowns.

The launch goes through the one launch routine above, so other applications
must be quit and volumes are flushed.

The current initramfs cannot be used. It is 6.1 MB packed and 12.3 MB
unpacked, both in RAM during unpacking next to a 3.9 MB kernel: about 22 MB
[measured sizes]. A 3.2 MB initramfs already fails on a 10 MB machine
[repo: `docs/disk-boot.md:278-285`]. `SQUASHFS`, `OVERLAY_FS`, `BLK_DEV_RAM`
and `ZRAM` are off in the kernel [repo: `out/kernel.config`].

Design:

- A separate **`Copland Live`** initramfs: the native desktop, a shell, the
  network tools. No test and probe tools (about 4 MB of the current tree), no
  ROM, no MacBox, no `e2fsck`. Target 3 to 4 MB packed, 7 to 8 MB unpacked.
  How small it can get is [unverified]: nobody has checked which files the
  desktop needs.
- Peak RAM is then roughly kernel 4 MB + packed 4 MB + unpacked 8 MB = 16 MB
  before anything runs. The Try button is enabled at **32 MB or more** and
  otherwise greyed with "the trial needs 32 MB of memory; installing needs
  16 MB". The threshold is an estimate and must be measured.
- Command line: `rdinit=/init console=tty0 console=ttyS0 desktop
  copland.live`. With `copland.live`, `/init` skips root discovery and
  `e2fsck`, mounts tmpfs where the system writes, and `S48volumes` keeps its
  read-only mounts. The desktop shows "Trial: nothing is saved" in the menu
  bar.
- **No Mac OS in the trial**, at least at first. MacBox needs a ROM in the
  root and a 224 MB disk image, neither of which fits a RAM root. A later
  version could run a MacBox directly on the read-only mount of the user's
  volume, which `docs/boot-macbox.md:43-47` describes as an existing path
  [repo]. Not planned in the stages below.
- Leaving the trial is a restart. Mac OS finds its volume dirty, as after any
  Penguin boot.

A cheaper trial for small machines (root image as a read-only file on the Mac
volume, mounted through HFS and loop from a tiny initramfs) is not RAM-only
and shares its work with the HFS-file route. It is listed there.

## First Linux boot

Today nothing in `rcS` is first-boot-only [repo]. The installer adds one
service, `copland-setup`, in two parts. The early part is an init script that
runs **before `S48volumes`** (`S47copland-setup`): it finds the user's Mac
volume itself, by scanning HFS partitions for the creation date in
`copland.vol`, reads `Copland:install.conf` from the raw partition with libhfs
(read-only, no kernel mount), and binds the boot-volume guard (steps 1 to 3).
It does not rely on `S48volumes`, whose gates depend on what step 3 produces.
The rest starts with the desktop and continues in the background. It is a state machine with its state in
`/var/lib/copland/setup.state`; every step is idempotent and writes its output
under a temporary name before renaming it.

| step | what | needs |
|---|---|---|
| 1 | Write `/etc/boot-cmdline` from `/proc/cmdline` (once) | |
| 2 | Find the HFS volume whose creation date matches `copland.vol`, read `Copland:install.conf` (every boot) | read-only access to the raw partition |
| 3 | Bind that volume's device over `/etc/macbox/bootvol` (every boot, never stored; all candidates if ambiguous) | |
| 4 | Install the ROM as `/etc/macbox/ROM` (0444, root). Built as `S04macrom` (see ROM handling); it looks on the startup volume, not by `copland.vol` | `Mac ROM` present |
| 5 | Generate `widgets.bin` from the ROM and `application.rsrc` from the System file | the generators running on the target; today they run in the build container [repo]. [unverified] |
| 6 | Obtain System 7.5.3: copy the startup folder, or stage an install disk, or download | source chosen; network for source 3 |
| 7 | Sources 2 and 3: run Apple's Installer in a MacBox, with the user | ROM, host System |
| 8 | Build the role disks under `/var/lib/macbox` (0444, root) | step 6 or 7 |
| 9 | Write MacBox configuration, enable Mac OS in the desktop | steps 4 and 8 |
| 10 | Snapshots: nothing to do here | |

Step 10 is empty on purpose. Snapshots are already built on the target: an app
Mac with no snapshot cold-boots and takes one, and on a writable disk root the
desktop prepares every profile after 30 s without input, one at a time at low
priority [repo: `docs/app-macs.md:77-87`, `docs/snapshots.md:590-607`,
`desktop/src/server.c:2103-2113`]. Snapshots are bound to the ROM, the macbox
build, the CPU type, the RAM size and the base disks' identity, so they could
not be shipped even if they were not Apple code [repo:
`docs/snapshots.md:254-272`, `docs/iicx-test.md:29-31`]. A missing snapshot is
not an error [repo].

Timing on real hardware is unknown. Every snapshot time in the docs is from
QEMU q800: 13.7 s cold boot to Finder idle, 10.8 s to write [repo:
`docs/snapshots.md:347-356`]. A 68030 will be several times slower
[unverified]. `macbox-local --prepare` refuses under 64 MB of RAM and times
out at 90 s [repo]; on a slow machine that limit may be too short.

### The desktop alone

Between the first boot and step 9 there is no Mac OS. With the download route
that can be a long time; with no ROM it is forever.

What exists: the desktop starts whenever `desktop` is on the command line,
with no check for a ROM or a Mac disk [repo: `S49desktop:13-21`]. Without a
ROM the Mac OS menu command shows a note worded from `S04macrom`'s result in
`/run/copland/rom`: how to save the ROM with this app, or why the ROM found
cannot run Mac OS (class D) [repo: `desktop/src/rom_note.h`], and idle
snapshot preparation is never queued [repo: `server.c`]. There is no waiting state and no progress
display [repo].

What is added:

- `copland-setup` writes `/run/copland/setup`: step number, step count, a
  one-line message, a percentage where it has one, and `waiting-for-user`,
  `running`, `failed` or `done`.
- The desktop shows a small **Setup** window from that file: the step, a
  progress bar, and a button when the user must act ("Open Apple's
  Installer", "Try Again", "Choose Another Source").
- Mac OS commands in the desktop are replaced by a note that reflects the
  state: "Mac OS is being prepared (step 6 of 9: downloading, 41 %)", or "Mac
  OS is not available on this Macintosh: no usable ROM. See the Read Me." for
  class D with no ROM file.
- When setup reaches `done`, the desktop enables Mac OS without a restart.
  Today `server.c` tests the ROM once when it starts [repo]; that test must be
  repeated when the setup file changes.
- "Decide later" and a failed source leave the system in the alone state. The
  user changes the source by running the installer app again under Mac OS, or
  from the Setup window if the chosen source can be reached from Linux.

Everything else (Finder, Terminal, control panels, network) works in the alone
state as it does on a `MAC_ON_DEMAND` build today [repo], apart from the
missing `widgets.bin` and application icon before step 5 [unverified].

## Later experiment: Linux in a file on the Mac volume

Not built in the first increments. It would let a Mac with a single disk
install Copland with no second image and no partitioning.

How it would work: the app creates one large file, `Copland:Linux Disk`, with
`PBAllocContig` so that it is contiguous, and writes the root into it with the
File Manager. A small initramfs mounts the HFS volume, attaches the file with
`losetup` and switches root. `HFS_FS` and `BLK_DEV_LOOP` are in the kernel,
`losetup` and `hfsclean` are in the root, and `docs/se30-boot.md:221-222`
already names "a loop file on the HFS volume" as an option [repo]. Nothing
implements it.

Risks:

1. **Linux writes the user's Mac volume for the whole session.** Penguin does
   not unmount, so the volume is dirty at every Linux boot, and Linux mounts a
   dirty HFS volume read-only [repo: `macbox-prepare-disk:11-13`]. The
   initramfs would have to mark it clean with `hfsclean` and mount it
   read-write. A crash or power cut can then damage the user's own files, not
   only Copland's.
2. **Two unjournalled filesystems stacked.** ext2 has no journal [repo:
   `docs/disk-boot.md:371-372`], HFS has none, and the kernel's HFS driver is
   the less trusted of the two; `docs/filesystem.md:132-135` rejects HFS+ for
   `/Users` for that reason [repo].
3. **It breaks a rule the rest of the design keeps:** the real Mac's startup
   volume stays away from MacBox and is never written by Linux [repo:
   `make-hda.sh:10-13`, `macbox-start:33-45`].
4. **It needs an initramfs on every boot,** which costs RAM on exactly the
   small machines that would want this route.
5. **HFS limits:** 2 GB per file [memory], and a fragmented volume may have no
   contiguous run large enough.
6. **`S48volumes` would mount the same disk again**, read-only, as a foreign
   volume [repo: lines 79-89]. It must learn to skip it.
7. Mac OS's disk check at the next startup runs over a volume that Linux
   changed. Its behaviour is [unverified].

A safer variant: write only inside the file. If the file is contiguous and
never grows, the initramfs can read its extent from the catalogue and map
that block range directly with a loop offset on the raw disk, without
mounting HFS read-write at all. HFS metadata is then never touched by Linux
and risks 1, 2 and 7 shrink to "Copland's own file may be damaged". This is
the variant worth trying first. [unverified]

The read-only form of the same mechanism is the small-machine live trial
mentioned above.

## Failure and recovery

The app decides what to offer from what it reads on the target disk, and from
`install.conf` and `install.pending` on the Mac volume. The disk decides
whether it may be written; the files only choose the wording and carry the
ROM and source choices.

| what happened | Mac volume | target disk | what the app offers when run again |
|---|---|---|---|
| Cancel or power loss before the marker (steps 1, 2) | `install.pending` | blank, or still the old Copland disk | "An installation was started and did not write anything." Install or Reinstall as before; the alias is restored if the old system is intact |
| Power loss after the marker, while zeroing the map or writing the root (steps 3 to 5) | `install.pending` | marker disk, state installing | "Continue the installation" if label and nonce match `install.pending`; it restarts at step 4. If they do not match or there is no `install.pending`: "unfinished Copland installation (label)", offered for a fresh Install. Either way the disk is written only because it is a marker disk |
| `install.pending` says writing, but the disk at that ID has no marker | `install.pending` | anything | Nothing was written to this disk by the attempt. It is judged like any disk: eligible only if blank. ID, size and `INQUIRY` strings are never used to allow a write |
| Power loss between map and block 0 (steps 6, 7) | `install.pending` | marker disk with the Copland map | as the marker row |
| Power loss after block 0, before the files (steps 8, 9) | `install.pending` | Copland disk, label as pending | "Finish": verify the root's runs by CRC, redo steps 8 and 9 |
| Power loss inside step 9 | `install.new`, maybe no `install.conf` | Copland disk | `install.new` is used as the record; the rename and the alias are completed |
| A second install to another disk aborted | `install.conf` of the first, `install.pending` of the second | first: Copland disk | The first installation still starts and can still be removed; the pending attempt is offered for continuing or discarding |
| `install.conf` lost (folder dragged to the Trash), Copland disk present | nothing | Copland disk | "Repair": rebuild the `Copland` folder and settings for the label found on the disk. The ROM and source screens are shown again. Or Remove |
| Records lost, marker disk present | nothing | marker disk | Offered for Install with its label shown. The app can always take a marker disk back |
| `state=complete`, but no Copland disk with that label on the bus | `install.conf` | missing, blank, or marker | `Start Copland` stays in Mac OS and says so. The app says "the Copland disk was not found" and offers to install again, or to forget the installation (delete the folder contents except `Mac ROM`) |
| Power loss during Remove | `install.conf`, or nothing | marker disk, state released, map still present or gone | The app finishes the removal: the disk is a marker disk in either case |
| Target disk's SCSI ID changed | `state=complete` | Copland disk at another ID | Nothing depends on the ID: the kernel and `Start Copland` find the root by label. The app updates the hint |
| Mac volume renamed, or `Copland` folder moved | settings hold stale aliases | | "Repair" rewrites `Copland Prefs`. Aliases match on creation date and folder IDs, so a rename alone should survive [repo: `docs/se30-boot.md:32-36`] |
| Root damaged (Linux power loss) | | | `/init` runs `e2fsck -p` at every boot and reboots if it changed anything [repo: `rootfs/init`]. If that is not enough: Reinstall, which erases the Linux side |
| First-boot setup interrupted | | `setup.state` | The service resumes at the interrupted step. Partial outputs have temporary names and are deleted |
| Download interrupted | | some segments verified | Resume with the missing segments |
| Apple's Installer aborted in the MacBox | | blank or partial "Copland System" | The step is repeated on a fresh target volume |

Reinstall erases user files on the Linux disk. Until `/Users` is a separate
filesystem (not planned here) there is no upgrade that keeps them. See open
question 6.

**Uninstall** ("Remove Copland"):

1. Remove the Startup Items alias.
2. If `penguin_fallback=1`: restore `Penguin Prefs (before Copland)` if
   `penguin_backup=1`, otherwise delete the `Penguin Prefs` the installer
   wrote.
3. Ask whether to release the Linux disk. If yes, and only if the disk is a
   Copland disk or a marker disk:
   1. write a marker with state released and the disk's label to block 0, and
      read it back (one write: the disk stops being bootable here);
   2. zero blocks 1 to 2047;
   3. zero the first 2 MB of the root, so that no tool finds an ext2
      superblock at the old place.

   The disk is now a marker disk in state released. It is **not** blank by the
   sampled definition, because the old root's data is still spread over it,
   and it does not need to be: the app accepts a marker disk for a new
   install, and any other use of the disk overwrites the marker or the first
   megabyte. A power loss between the three writes leaves a marker disk too.
   An optional "Erase Completely" then zeros every block from 1 to the end and
   block 0 last, which makes the disk blank for other tools; it takes as long
   as writing the whole disk.
4. Ask whether to keep `Mac ROM` (it is the user's and is slow to recreate on
   a class D machine). Delete the rest of the `Copland` folder.

Nothing else on the Mac volume was ever changed, so nothing else is undone.
The user can also uninstall by hand: drag the folder to the Trash and delete
the BlueSCSI image. If they trash the folder and keep the image, the app still
recognises the disk (Repair or Remove), because nothing it needs for that is
in the folder.

## What must be tested where

"Emulated" tests can be done now with files on this computer. Real-hardware
tests wait for the machines to be free.

| what | QEMU q800 + `images/quadra.rom` (`scripts/qemu-rom-boot.py`) | Snow SE/30, IIcx (`scripts/snow/run-snow.py`) | real Quadra 610 | real IIcx | LC II (optional) |
|---|---|---|---|---|---|
| App launches; Gestalt table is right | yes | yes | yes | yes | yes |
| Stop on 24-bit mode; wording for MODE32 | zeroed PRAM starts 24-bit [repo] | yes, no MODE32 | | with and without MODE32 | |
| ROM class and saved file equals the ROM | class A: compare with `images/quadra.rom` | class D: no copy offered | class A | class D; then "Choose ROM File" | class C |
| Hand-declared SCSI traps: INQUIRY, capacity, read | `--blank-id` | `--scsi ID:image` | 53C96, BlueSCSI | 5380, BlueSCSI | |
| Drive-queue exclusion: startup disk never eligible | yes | yes | with internal disk and BlueSCSI together | yes | |
| Blank disk is invisible to Mac OS; no initialise prompt | yes | yes | yes | yes | |
| Non-blank disks are refused (HFS, PC, ext2, random); marker and Copland disks are recognised | prepared images (`--disk ID:IMAGE`) | prepared images | one real case | | |
| Marker, write, read-back, map, block 0; Linux mounts the root by label | `--blank-id ID:MB` | yes | yes | yes | |
| Interrupted install at each step, then re-run; a marker disk with a foreign filesystem made on it is refused | kill QEMU, keep the overlay | | pull power once | | |
| `Start Copland` stays in Mac OS when the disk is missing or an install is pending | detach the disk | | remove the image once | | |
| Other applications running: launch refused | yes | yes | | | |
| Penguin started with a private settings file | yes | yes, System 7.1 if available | yes | yes | |
| `FlushVol` before Penguin; volume state after return to Mac OS | yes | yes | yes | yes | |
| First boot: ROM, source 1, role disks, first snapshot | yes (QEMU's Mac OS disk must be the developer's own 7.5.3) | no usable ROM: the alone state | times on a 68040 | with a Quadra ROM file: times on a 68030 | |
| Sources 2 and 3: Installer in MacBox with a non-7.5.3 host | with a host System the developer owns | | once | | |
| Download: resume and checksum failure | against a local HTTP server with the cached segments, never Apple's | | owner decides when | | |
| Live trial; RAM threshold | `-m` 16, 24, 32, 64 | 8, 16, 32 MB | yes | yes | expected to refuse |
| Uninstall leaves the Mac volume as before; Remove then Install on the same disk; power loss during Remove | compare volume listings; kill QEMU | | yes | | |

QEMU's SCSI Manager path is the real ROM driving an emulated chip. Whether it
behaves like hardware for raw writes to a driverless disk is [unverified], so
the write path is not considered tested until it has run on the Quadra and on
one 5380 machine.

## Staged plan

Each stage ends with something that runs and is tested in an emulator. No
stage needs real hardware to be finished; each lists what real hardware must
later confirm.

### Stage 1: the app that checks and reports (build now)

Scope:

- A new app, `tools/installer`, built with Retro68 like `tools/terminal`,
  named "Copland Installer". Four screens: Welcome, Check, Mac ROM and a
  read-only disk list.
- All pre-flight checks in this document's table, with the Gestalt result
  constants defined in the app.
- ROM classification (A to D) and "Save ROM" to a file the user names with
  Standard File, read back and compared. "Choose ROM File" validates a file
  and reports its class.
- SCSI scan with hand-declared SCSI Manager traps, **read commands only**:
  `INQUIRY`, `READ CAPACITY`, `MODE SENSE`, `REQUEST SENSE`, `READ`. The app lists every ID
  with the eligibility verdict and reason this document defines. The app
  contains no SCSI write command at all in this stage.
- The marker block and the Copland map are **recognised** (read), so the
  verdicts for the installer's own disks can be tested before anything can
  write them.
- "Save Report": the Check table, the ROM class and the disk list as a text
  file.
- **Unattended mode** for emulator tests: a file `Copland Installer Auto` next
  to the app or at the top level of its volume makes it run every check and
  the scan at launch, write `Copland Report` and `Mac ROM` into that file's
  folder, send the report to the modem port, and stay open.
- The rules (pre-flight, ROM class, eligibility, marker, CRC-32) are plain C
  in `tools/installer/core.c` with a host unit test.
- `scripts/qemu-rom-boot.py` gains `--blank-id ID[:MB]` (a size) and
  `--disk ID:IMAGE` (prepared images through overlays). Without them the
  script could attach only 24 MB blanks and no prepared disk, so neither
  "eligible" nor any content verdict could be reached.
- Tests: `tools/installer/qemu-test.py` boots a throwaway copy of the
  developer's own System disk with the app in Startup Items, one disk per
  verdict, and checks the report, the saved ROM against `images/quadra.rom`
  and that no extra disk was written; `tools/installer/snow-test.py` does
  the same on Snow's SE/30 and adds a pass with mouse clicks.
- Not in stage 1: any write to a SCSI disk, the root block list, Penguin, any
  Linux-side change, any System 7.5.3 handling, the live trial, packaging.

Why this first: it settles the three unknowns everything else rests on (does
Retro68 give one binary for 68030 and 68040, do the hand-declared SCSI traps
work, does the drive-queue rule identify Mac OS's disks) without being able to
damage anything. Its report file is also the tool for collecting facts from
real machines later.

### Stage 2: install Linux on the second disk

`scripts/root-blocklist.py` (data and zero runs) and an Apple-free root
build, with the inode count chosen from a measured build; `/init` and
`S48volumes` find the root by label alone; the SCSI write calls, used only
behind the eligibility rules and the marker; the app's Target, Confirm and
Install screens with the write order above; `install.pending` and the rename;
`Start Copland` with the one launch routine (disk check, other applications,
`FlushVol`); Penguin settings made with `NewAlias`; every recovery row.
Result: Linux and the native desktop start from the second disk, with no Mac
OS.

### Stage 3: first boot with source 1

`copland-setup` steps 1 to 5, 8 and 9 for the startup System Folder;
file-backed console Mac; the Setup window and the alone state in the desktop.
Result: on a class A machine running 7.5.3, MacBoxes appear after first boot
and take their snapshots.

### Stage 4: sources 2 and 3

Staging an install disk; Apple's Installer in a MacBox with the instruction
note; an HTTPS client in the root and the download with resume. Tested only
against a local server.

### Stage 5: the live trial

`Copland Live`, `copland.live` in `/init`, the RAM threshold measured.

### Stage 6: packaging and removal

The CD image build without Apple's driver, Read Me and licences, "Remove
Copland" with the released marker and "Erase Completely", the archive form.
Tested: Remove then Install on the same disk, and a power loss in each step
of Remove.

### Later

The HFS-file experiment (safer variant first), the small-machine trial,
creating the blank image from the Mac through the BlueSCSI Toolbox, scripting
Apple's Installer, a second SCSI bus.

## Open questions

For the owner:

1. **Class D machines (SE/30, IIcx, IIx, II).** Their own ROM cannot run
   MacBox. Is "Linux and the native desktop only, unless the user supplies a
   ROM file from a Quadra they own" the intended product on those machines?
2. **Installer host for sources 2 and 3.** The plan boots a copy of the user's
   own System Folder, of any version, in MacBox to run Apple's Installer.
   MacBox is tested with 7.5.3 only. If other versions do not boot there, the
   choices are: test and fix MacBox for 7.1 and 7.6, or make the user run
   Apple's Installer under their own Mac OS onto a spare volume they
   initialise themselves. Which fallback is acceptable?
3. **RAM limits.** Stop below 16 MB with a hidden "Install Anyway", warning
   below 32 MB, trial from 32 MB. Are these the limits to ship until they are
   measured, given the LC II is optional?
4. **Root size.** One fixed 480 MB filesystem, so a 481 MB blank image is
   required. Alternatives: several fixed sizes in the package, or add
   `resize2fs` and `mke2fs` to the root and grow at first boot from an
   initramfs. Which?
5. **`/etc/boot-cmdline`.** Trust on first boot (the service writes it once),
   or have the app patch the label into a reserved place in the image before
   writing it, so the check is strict from the first boot?
6. **Reinstall erases user files.** Acceptable for now, or should the disk
   get a separate `/Users` partition from the start, which the ext4 move
   (`docs/filesystem.md`) will also touch?
7. **No override for non-blank disks.** The user must blank a disk with their
   own tools before the installer will touch it; the installer's own disks
   (Copland and marker disks) it can always take back. Is that strictness
   wanted, or should there be an expert path?
8. **HTTPS client.** Source 3 needs TLS in the root. Is the added size and
   the slow handshake on a 68030 acceptable, or should source 3 be Quadra-only
   or dropped in favour of "download on another computer, use source 2"?
9. **Delivery as a CD image.** A mountable hard-disk image would need a disk
   driver, and the only one in the repo is Apple's. Is CD image plus archive
   enough?
10. **Startup.** `Start Copland` now refuses to start Linux when the disk is
    missing or an installation is pending. Beyond that: should "Start at
    Every Startup" be on by default, and should `Start Copland` show a few
    seconds of "hold the mouse button to stay in Mac OS"?
11. **The trial under the Penguin fallback.** If Penguin cannot be driven by a
    settings document and the user has Penguin settings of their own, the
    trial needs a backup and a self-removing startup item. Is that acceptable,
    or should the trial simply be unavailable in that case?
12. **Drives the installer cannot match to a SCSI ID.** A RAM disk, a
    CD-ROM with a disc in it or a third-party disk driver now makes the app
    offer no disk at all, because it can no longer show which disks are
    unused. Safe, but it will turn some users away until they switch the RAM
    disk off or eject the disc. Keep it this strict until the real machines
    have been surveyed with the report, or let known harmless drivers pass
    earlier?

Technical unknowns that the stages resolve, collected from the text:

- Retro68's default code runs on 68000, 68030 and 68040 alike (stage 1: seen
  on emulated 68030 and 68040; no 68000 machine tried).
- Hand-declared SCSI Manager traps under Retro68, on the 53C96 and the 5380
  (stage 1: reads work in both emulators; hardware and writes open).
- The `-(33 + ID)` driver numbering holds for the BlueSCSI and for
  third-party drivers (stage 1: holds for the two emulated disks; hardware
  open). Until it is confirmed, an unmatched drive queue entry blocks every
  disk.
- A page fault while the app holds the SCSI bus cannot be served (from
  memory; the app avoids the case by refusing to scan with Virtual Memory
  on, and no run had it on).
- A disk with `ER` and no driver is ignored by Mac OS and accepted by Linux
  (stages 1 and 2).
- Gestalt values in the table, and what `'rom '` and `'romv'` return on each
  machine (stage 1).
- Penguin boots unattended from a settings document; which record holds
  "Auto Boot On Prefs File Open" (stage 2).
- What Penguin's `boot_flushvol` flushes (stage 2).
- Real size of an Apple-free root and its block list, the inode count, and
  the transfer rate through the SCSI Manager on each machine (stage 2).
- A block 0 that is neither zero nor `ER` (the marker) is ignored by Mac OS at
  startup and by the Linux partition scan (stage 2).
- `GetNextProcess` at startup: which processes are normal there (stage 2).
- Desktop behaviour without `widgets.bin` and `application.rsrc`; generating
  them on the target (stages 2 and 3).
- File-backed console Mac (stage 3).
- Reading a user's System Folder with libhfs within sane limits; behaviour of
  a "for this Macintosh" 7.5.3 and of 7.5.3 before Revision 2 under MacBox
  (stage 3).
- Disk space after six role disks and snapshots; snapshot times on real
  68040 and 68030 hardware (stage 3 and hardware).
- Whether Apple's server still serves the segments (owner's call when to
  check).
- Whether the Monitors step of the host flow can be replaced by writing the
  display record (stage 4).
- How small `Copland Live` can be, and the true RAM threshold (stage 5).
- A bare HFS CD image mounts on System 7.0 to 7.6 from a BlueSCSI (stage 6).
