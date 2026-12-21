# The System 7 installer app

Status: design, 2026-12-21. Nothing in this document is built. Nothing in it
was tested for this document: it rests on reading the repository, on sizes
measured from files already in `out/`, and on a grep of the Retro68 headers.

Decided by the owner and not reopened here: the installer is a System 7
application that the user runs under their own Mac OS.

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
6. "Try without installing" starts Linux and writes to no disk.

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
| `Copland Root` | about 14 to 16 MB (estimate, see below) | new build step | the Linux root as a block list |
| `Copland Live` | 3 to 4 MB (estimate) | new build step | small initramfs for the live trial; from stage 5 |
| `Read Me`, licences | small | ours | |

Not in the package, and why:

- **The ROM.** Today `scripts/build-in-container.sh:151-157` copies
  `images/quadra.rom` into the root as `/etc/macbox/ROM` [repo]. The installer
  build must not.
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

The tool stores every block that the ext2 block bitmaps mark as in use
(including inode tables that are all zero) and no free block. The app writes
exactly those runs. Free blocks keep whatever the disk had, which ext2 allows.

Sizes. Without the ROM and the Apple disks the contents are about 13 MB
(12.3 MB unpacked initramfs minus the 1 MB ROM, plus `e2fsck` 1.2 MB and
wallpapers 0.76 MB) [measured sizes, arithmetic not confirmed by a build].
Filesystem metadata for a few hundred MB adds roughly 1 to 3 MB (estimate).
No compression in the first version: a 68030 would spend minutes inflating,
and the file fits the delivery budget without it.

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
  install.conf         text: what was installed where (see below)
  Copland Live         only while a trial is being started
```

Optionally an alias to `Start Copland` in `System Folder:Startup Items`. That
is the only thing the installer puts inside the System Folder, unless Penguin
cannot be driven by a private settings file (see
[Starting Penguin](#starting-penguin)).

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

The name is the root label. The kernel finds the root with
`root=PARTLABEL=Copland-<hex>`, which works because
`patches/kernel/0081-mac-partition-labels.patch` copies the map name into the
partition's label [repo]. The 16 hex digits are generated by the app at
install time from the clock, `TickCount` and the microsecond timer.

Consequences:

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
  MacBox keeps refusing it [repo: `macbox-start:40-45`]. First boot sets it
  from `install.conf`.
- **`S48volumes` will mount the user's Mac volume read-only** under
  `/Volumes/SCSI` [repo: lines 53-89]. That is what first boot needs for
  source 1, and it is read-only, so it is kept.

### install.conf

Plain text, `key=value`, written by the app and read by the first-boot
service through the read-only mount of the Mac volume.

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
state=complete         (written last; see Failure and recovery)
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
app itself must be 68000 code so that this alert can appear on any Mac. That
Retro68's default output is plain 68000 code is [unverified]; no build script
passes `-mcpu` [repo].

Selectors are declared in Retro68's `Multiverse.h` lines 6464-6521
[measured by grep]. The header declares few of the result constants, so the
app defines the values below itself. All values are [memory] of Inside
Macintosh and must be checked on the test machines.

| check | selector | reading | result |
|---|---|---|---|
| CPU | `gestaltProcessorType` `'proc'` | 1 = 68000, 2 = 68010, 3 = 68020, 4 = 68030, 5 = 68040 | 4 or 5: pass. 3: pass only if the MMU check passes. Less: stop |
| MMU | `gestaltMMUType` `'mmu '` | 0 none, 1 AMU, 2 68851, 3 68030, 4 68040 | 2, 3, 4: pass. 0 or 1: stop ("Linux needs a memory management unit") |
| FPU | `gestaltFPUType` `'fpu '` | 0 none, 1 68881, 2 68882, 3 68040 built in | 0: warning. Linux then relies on kernel FPU emulation, which is untested [repo: `docs/hardware-support.md`] |
| RAM | `gestaltPhysicalRAMSize` `'ram '` | bytes | under 16 MB: stop for Install, with "Install Anyway" behind the Option key. 16 to under 32 MB: warning (one Mac, no snapshots). 32 MB up: pass |
| Virtual memory | `gestaltVMAttr` `'vm  '` | bit 0 = VM on | on: stop, "turn off Virtual Memory in the Memory control panel and restart" [memory: Penguin needs it off] |
| 32-bit addressing | `gestaltAddressingModeAttr` `'addr'` | bit 0 = running in 32-bit mode, bit 2 = machine is 32-bit capable | bit 0 set: pass. Bit 2 set, bit 0 clear: stop, "turn on 32-Bit Addressing in the Memory control panel and restart". Bit 2 clear: stop, "install MODE32 7.5 or the 32-bit System Enabler"; the package does not include it [repo: `docs/iicx-test.md:15-22`] |
| System version | `gestaltSystemVersion` `'sysv'` | BCD, `0x0753` = 7.5.3 | under `0x0700`: stop. `0x0753`: pass and source 1 is offered. Other 7.x or 8.x: pass, source 1 is not offered |
| File Manager | `gestaltFSAttr` `'fs  '` | bit 1 = FSSpec calls | clear: stop |
| Alias Manager | `gestaltAliasMgrAttr` `'alis'` | bit 0 = present | clear: stop (Penguin's settings use aliases) |
| Machine | `gestaltMachineType` `'mach'` | 7 IIx, 8 IIcx, 9 SE/30, 11 IIci, 37 LC II, 52 Centris 610, 53 Quadra 610 | information; chooses the wording of the ROM screen. Unknown values are shown as numbers, never a stop |
| ROM | `gestaltROMSize` `'rom '`, `gestaltROMVersion` `'romv'`, first long at `LMGetROMBase()` | size in bytes; `0x067C` = 32-bit-clean family, `0x0178` = Mac II family [repo: `rom_patches.h:25-31`] | see ROM handling |
| Free disk | `PBHGetVInfoSync` on the chosen Mac volume | free bytes | less than kernel + Penguin + ROM + 1 MB (about 7 MB): stop, offer another volume |
| Free memory for Penguin | `TempFreeMem()` | bytes | less than Penguin's 2 MB minimum partition plus the kernel [measured: SIZE resource 6 MB preferred, 2 MB minimum]: warning with "quit other applications or start with extensions off" |
| Target disk | SCSI scan | see Target disk | none eligible: Install is disabled, Try stays available |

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
[repo: `docs/hardware-support.md:17-20`].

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
[repo: `main_macbox.cpp:1705-1711`]. The 040 ROM runs on an 030 because MacBox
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
traps [repo]. That this compiles and works on the Quadra's 53C96 and on the
5380 of the IIcx and SE/30 is [unverified]. The app uses the original SCSI
Manager only (one bus). A Quadra 900 or 950 with two buses is out of scope.

For SCSI IDs 0 to 6:

1. `INQUIRY`. No answer: the ID is empty and is not listed.
2. Keep only peripheral type 0 (direct access), not removable.
3. `READ CAPACITY`; require 512-byte blocks.
4. `MODE SENSE` for the write-protect bit.
5. Read blocks 0 to 2047 and the last 2048 blocks, plus 64 blocks at each of
   32 evenly spaced places.

### Deciding eligibility

A disk is **eligible** only if all of these hold:

- **Mac OS is not using it.** No entry in the drive queue (`GetDrvQHdr`)
  belongs to a driver whose reference number is `-(33 + ID)`, the SCSI
  driver numbering convention [memory], and the device is not the one the
  startup volume or the app's own volume lives on (found from the volume's
  `ioVDRefNum`, as `bootlinux.c:79-86` does [repo]). That third-party drivers
  and the BlueSCSI's images follow the convention is [unverified]; the next
  rule is the backstop.
- **It is blank**, or it is a Copland disk. Blank means every block read in
  step 5 is zero. A Copland disk means block 0 is `ER` with zero drivers and
  the map has exactly the two entries above with a `Copland-` name.
- It is not write-protected and is at least as large as the root needs.

Everything else is listed greyed, with the reason in plain words: "in use by
Mac OS (volume Macintosh HD)", "contains a Macintosh partition map", "contains
a PC partition table", "contains data", "too small (240 MB, 481 MB needed)",
"write-protected".

**There is no override.** A disk with anything on it cannot be chosen. A user
who wants to reuse one erases it with their own disk tool first. This is the
main protection against a wrong choice: the installer can only ever write to a
disk that was empty or that it wrote itself.

A Copland disk is eligible for "Reinstall" only, behind its own confirmation
that names the label and says the Linux system and all user files on it will
be erased. If `install.conf` names a different label, the dialog says the disk
belongs to another installation.

### Confirming

The list has no default selection. The Confirm screen repeats ID, vendor,
product, revision and size from `INQUIRY` and `READ CAPACITY`. Cancel is the
default button. Return and Enter cancel.

### Writing

Order matters; the disk is not a valid Copland disk until the last write.

1. Write `install.conf` on the Mac volume with `state=writing`, the new label
   and the target's ID, size and `INQUIRY` strings. `FlushVol`.
2. Re-run the eligibility checks on the chosen ID. Any difference from what
   the user confirmed aborts with nothing written.
3. On a reinstall: zero blocks 0 to 63 first. The old system is now gone and
   the disk reads as "contains data" to any other tool, and as "interrupted
   Copland install" to this app, because `install.conf` says so.
4. Write the runs of `Copland Root` at block 2048 + offset, in chunks of at
   most 64 KB. After each run, read it back and compare its CRC-32 with the
   one in the file. A mismatch retries once, then aborts.
5. Write the partition map, blocks 1 to 63. Read back and compare.
6. Write block 0. Read back and compare. The disk is now valid.
7. Copy `Penguin`, `vmlinux` and `Start Copland` into the `Copland` folder;
   save the ROM if chosen; write `Copland Prefs` (next section).
8. Rewrite `install.conf` with `state=complete`. `FlushVol`.

Time: about 16 MB written and read back. On the Quadra that should be a
minute or two, on a 5380 machine several [unverified].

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

Fallback if that fails: write `System Folder:Preferences:Penguin Prefs`, after
saving an existing one as `Penguin Prefs (before Copland)`. Uninstall puts it
back.

Command line for the installed system:

```
root=PARTLABEL=Copland-<hex> rootfstype=ext2 ro rootwait init=/init
console=tty0 console=ttyS0 desktop copland.vol=<hex>
```

`macbox` is not on the command line at first boot: there is no ROM in the
root and no Mac OS disk yet. The first-boot service enables MacBox when the
pieces exist. This matches today's `MAC_ON_DEMAND` builds, which have
`desktop` without `macbox` [repo: `docs/disk-boot.md:380-392`].

`Start Copland` must call `FlushVol` on every mounted volume before it
launches Penguin. Boot Linux does not, and unwritten Mac OS cache contents are
lost [repo: `docs/known-issues.md:207-210`]. Penguin does not unmount Mac
volumes either, so the startup volume is left marked dirty
[repo: `docs/disk-boot.md:148-150`]; Mac OS checks it at its next startup.
The app says so on the Done screen.

## The live trial

"Try Without Installing" starts Linux with a root that lives only in RAM. No
disk is written by the app except one small settings file in the `Copland`
folder (or none, if the app runs from a writable volume and the document
route works). Linux mounts nothing read-write.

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
service, `copland-setup`, started from `rcS` before the desktop and continuing
in the background after it. It is a state machine with its state in
`/var/lib/copland/setup.state`; every step is idempotent and writes its output
under a temporary name before renaming it.

| step | what | needs |
|---|---|---|
| 1 | Write `/etc/boot-cmdline` from `/proc/cmdline` (once) | |
| 2 | Find the HFS volume whose creation date matches `copland.vol`, read `Copland:install.conf` | read-only access to the Mac volume |
| 3 | Set `/etc/macbox/bootvol` to that volume's device | |
| 4 | Install the ROM as `/etc/macbox/ROM` (0444, root) | `Mac ROM` present |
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
ROM the Mac OS menu command shows "Mac OS cannot start: macbox or the Mac ROM
(/etc/macbox/ROM) is missing." and idle snapshot preparation is never queued
[repo: `server.c:1872-1874, 2103`]. There is no waiting state and no progress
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

The app decides what to offer from two things: `install.conf` on the Mac
volume and what it reads from the target disk.

| what happened | what is on disk | what the app offers when run again |
|---|---|---|
| Cancel or power loss before step 3 or 4 of writing | `state=writing`; target still blank (or still the old Copland disk) | "An installation was started and did not write anything. Install?" |
| Power loss while writing the root (step 4) | `state=writing`; target has data, no valid map | The target matches the ID, size and `INQUIRY` strings recorded in `install.conf`, and block 0 is zero: "Continue the interrupted installation" rewrites everything from step 3. This is the one case where a non-blank, non-Copland disk is written, and only when the record matches |
| Power loss between map and block 0 (steps 5 to 6) | as above | as above |
| Power loss after block 0, before `state=complete` | valid Copland disk, `state=writing` | "Finish": verify the root's runs by CRC, redo steps 7 and 8 |
| `install.conf` lost, Copland disk present | valid Copland disk | "Repair": rebuild the `Copland` folder and settings for the label found on the disk. The ROM and source screens are shown again |
| Target disk missing or its SCSI ID changed | `state=complete` | The app finds the label on another ID and updates `install.conf`. Nothing else depends on the ID: the kernel finds the root by label |
| Mac volume renamed, or `Copland` folder moved | settings hold stale aliases | "Repair" rewrites `Copland Prefs`. Aliases match on creation date and folder IDs, so a rename alone should survive [repo: `docs/se30-boot.md:32-36`] |
| Root damaged (Linux power loss) | | `/init` runs `e2fsck -p` at every boot and reboots if it changed anything [repo: `rootfs/init`]. If that is not enough: Reinstall, which erases the Linux side |
| First-boot setup interrupted | `setup.state` | The service resumes at the interrupted step. Partial outputs have temporary names and are deleted |
| Download interrupted | some segments verified | Resume with the missing segments |
| Apple's Installer aborted in the MacBox | blank or partial "Copland System" | The step is repeated on a fresh target volume |

Reinstall erases user files on the Linux disk. Until `/Users` is a separate
filesystem (not planned here) there is no upgrade that keeps them. See open
question 6.

**Uninstall** ("Remove Copland"):

1. Remove the Startup Items alias.
2. Restore `Penguin Prefs (before Copland)` if the fallback was used.
3. Ask whether to erase the Linux disk. If yes, and only if the disk carries
   the label in `install.conf`: zero blocks 0 to 2047 and the first 2 MB of
   the root. The disk is then blank by the app's own definition.
4. Ask whether to keep `Mac ROM` (it is the user's and is slow to recreate on
   a class D machine). Delete the rest of the `Copland` folder.

Nothing else on the Mac volume was ever changed, so nothing else is undone.
The user can also uninstall by hand: drag the folder to the Trash and delete
the BlueSCSI image.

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
| Non-blank disks are refused (HFS, PC, ext2, random) | prepared images | prepared images | one real case | | |
| Write, read-back, map, block 0; Linux mounts the root by label | needs a blank disk larger than the script's fixed 24 MB [repo: `qemu-rom-boot.py:64`] | yes | yes | yes | |
| Interrupted install at each step, then re-run | kill QEMU, keep the overlay | | pull power once | | |
| Penguin started with a private settings file | yes | yes, System 7.1 if available | yes | yes | |
| `FlushVol` before Penguin; volume state after return to Mac OS | yes | yes | yes | yes | |
| First boot: ROM, source 1, role disks, first snapshot | yes (QEMU's Mac OS disk must be the developer's own 7.5.3) | no usable ROM: the alone state | times on a 68040 | with a Quadra ROM file: times on a 68030 | |
| Sources 2 and 3: Installer in MacBox with a non-7.5.3 host | with a host System the developer owns | | once | | |
| Download: resume and checksum failure | against a local HTTP server with the cached segments, never Apple's | | owner decides when | | |
| Live trial; RAM threshold | `-m` 16, 24, 32, 64 | 8, 16, 32 MB | yes | yes | expected to refuse |
| Uninstall leaves the Mac volume as before | compare volume listings | | yes | | |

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
  named "Copland Installer". Screens 1 and 2 only (Welcome, Check), plus the
  ROM screen and a read-only disk list.
- All pre-flight checks in this document's table, with the Gestalt result
  constants defined in the app.
- ROM classification (A to D) and "Save ROM" to a file the user names with
  Standard File, read back and compared. "Choose ROM File" validates a file
  and reports its class.
- SCSI scan with hand-declared SCSI Manager traps, **read commands only**:
  `INQUIRY`, `READ CAPACITY`, `MODE SENSE`, `READ`. The app lists every ID
  with the eligibility verdict and reason this document defines. The app
  contains no SCSI write command at all in this stage.
- "Save Report": the Check table, the ROM class and the disk list as a text
  file.
- Tests: `scripts/qemu-rom-boot.py` with the app in Startup Items of a
  throwaway overlay of the developer's own System disk, with `--blank-id` for
  a blank disk and prepared non-blank images; `scripts/snow/run-snow.py` for
  the SE/30 and IIcx classes. The saved ROM is compared with
  `images/quadra.rom` on the host.
- Not in stage 1: any write to a SCSI disk, the root block list, Penguin, any
  Linux-side change, any System 7.5.3 handling, the live trial, packaging.

Why this first: it settles the three unknowns everything else rests on (does
Retro68 give one binary for 68030 and 68040, do the hand-declared SCSI traps
work, does the drive-queue rule identify Mac OS's disks) without being able to
damage anything. Its report file is also the tool for collecting facts from
real machines later.

### Stage 2: install Linux on the second disk

`scripts/root-blocklist.py` and an Apple-free root build; `/init` and
`S48volumes` find the root by label alone; the app's Target, Confirm and
Install screens with the write order above; `Start Copland` with `FlushVol`;
Penguin settings made with `NewAlias`; recovery cases. Result: Linux and the
native desktop start from the second disk, with no Mac OS. A size option for
blank disks in `qemu-rom-boot.py`.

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
Copland", the archive form.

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
   own tools before the installer will touch it. Is that strictness wanted,
   or should there be an expert path?
8. **HTTPS client.** Source 3 needs TLS in the root. Is the added size and
   the slow handshake on a 68030 acceptable, or should source 3 be Quadra-only
   or dropped in favour of "download on another computer, use source 2"?
9. **Delivery as a CD image.** A mountable hard-disk image would need a disk
   driver, and the only one in the repo is Apple's. Is CD image plus archive
   enough?
10. **Startup.** Should "Start at Every Startup" be on by default, and should
    `Start Copland` show a few seconds of "hold the mouse button to stay in
    Mac OS"?

Technical unknowns that the stages resolve, collected from the text:

- Retro68's default code runs on 68000, 68030 and 68040 alike (stage 1).
- Hand-declared SCSI Manager traps under Retro68, on the 53C96 and the 5380
  (stage 1 read, stage 2 write).
- The `-(33 + ID)` driver numbering holds for the BlueSCSI and for
  third-party drivers (stage 1).
- A disk with `ER` and no driver is ignored by Mac OS and accepted by Linux
  (stages 1 and 2).
- Gestalt values in the table, and what `'rom '` and `'romv'` return on each
  machine (stage 1).
- Penguin boots unattended from a settings document; which record holds
  "Auto Boot On Prefs File Open" (stage 2).
- What Penguin's `boot_flushvol` flushes (stage 2).
- Real size of an Apple-free root and its block list (stage 2).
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
