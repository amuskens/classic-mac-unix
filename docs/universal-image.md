# One image for the Quadra 610, the IIcx and the PowerBook Duo 230

One build boots all three Macs. Each SD card gets its own copy, stamped
with its own names, and adapts itself to the Mac it boots on. A card can
move between the three Macs.

Status 2026-12-21: built and checked in QEMU q800 (the 68040 path), in
Snow as a 16 MB SE/30 (the 68030 and NCR 5380 path) and with host tests.
No real Mac has booted it yet. Adapted to the owner's answers of
2026-12-21 (a 20 MB IIcx with a RasterOps TrueColor 24, a 12 MB Duo 230
with a Duo MiniDock, BlueSCSI v2 boards); see "The owner's three Macs". The Duo 230 has never run Copland; see
[duo-230.md](duo-230.md). Snow has no IIcx video card ROM here, so the
IIcx's NuBus video is untested.

## Build

```sh
scripts/build.sh                     # the portable profile (the default)
scripts/build-remote.sh              # only for SSH (--remote-key)
scripts/make-universal.sh --stamp 3 --remote-key ~/.ssh/copland_quadra_test.pub
```

This writes `out/universal-image/card-a/HD00_512.hda`, `card-b/…` and
`card-c/…`, and `out/universal-image/cards.txt` with each card's root
name, command line and SHA-256.

Copy each image to its SD card by the name of the SCSI ID you want:

| Mac | File on the SD card |
|---|---|
| Quadra 610 | `HD00_512.hda` (ID 0) |
| PowerBook Duo 230 | `HD00_512.hda` (ID 0, internal BlueSCSI) |
| IIcx | `HD30_512.hda` (ID 3), as in [iicx-test.md](iicx-test.md) |

The name of the file only sets the SCSI ID. The disk contents are the same.

Options of `make-universal.sh`:

| Option | Effect |
|---|---|
| `--cards a,b,q` or `--stamp N` | the cards to write (default one card, `a`) |
| `--overnight CONF` | installs the [overnight tests](overnight-tests.md) |
| `--remote-key PUB` | SSH as `mac` with this Ed25519 key ([remote-access.md](remote-access.md)) |
| `--panic SECS` | `panic=SECS`: after a kernel panic the Mac restarts instead of stopping |
| `--no-serial CARD` | leaves `console=ttyS0` off that card, for a Duo that hangs in the early boot ([duo-230.md](duo-230.md), "Serial port") |
| `--out DIR` | default `out/universal-image` |
| `--no-rom` | no Mac ROM on the cards, and Copland Installer on the startup volume; see [Beta images without a ROM](#beta-images-without-a-rom) |

The script needs the clean System 7.5.3 disks ([system753.md](system753.md);
`COPLAND_SYSTEM753` points at them if they are not in `out/system753`) and
Retro68 for the Boot Linux launcher. It stops if `out/` holds a 68040-only
build. It warns if the kernel lacks `CONFIG_ADB_PMU` or, without
`--no-rom`, if `images/quadra.rom` is missing.

## Provisioning the SD cards

One card per Mac. The cards of one build differ only in their names, so
any card works in any of the three Macs, but give each Mac its own card
and keep a note of which is which. Steps on the build Mac:

1. **Build.** In the main checkout (it has `images/` and `out/system753`):
   ```sh
   scripts/build.sh && scripts/build-remote.sh
   cp tools/overnight/overnight.conf.example out/overnight.conf
   # add push=<this Mac's LAN address>:8765 to out/overnight.conf to collect results live
   scripts/make-universal.sh --stamp 3 --overnight out/overnight.conf \
       --remote-key ~/.ssh/copland_quadra_test.pub
   ```
   Leave `--panic` off for the first night: a panic restart on the Duo
   goes through the PMU and may hang instead. Leave `--overnight` off for
   cards that should just boot to the desktop.
2. **Write each card.** Format each spare BlueSCSI's SD card as FAT32 or
   exFAT and copy the files below to its top level. Then check the copy
   against `cards.txt` and eject:
   ```sh
   cp out/universal-image/card-a/HD00_512.hda /Volumes/BLUESCSI/HD00_512.hda
   shasum -a 256 /Volumes/BLUESCSI/HD00_512.hda    # must match card a in cards.txt
   diskutil eject /Volumes/BLUESCSI
   ```

   | Mac | Card | Disk file | Wi-Fi file | `bluescsi.ini` `[SCSI]` |
   |---|---|---|---|---|
   | Quadra 610 | a | `HD00_512.hda` (ID 0) | `NE4.hda`, empty | `WiFiSSID=`, `WiFiPassword=` |
   | IIcx | b | `HD30_512.hda` (ID 3) | `NE4.hda`, empty | the same |
   | Duo 230 | c | `HD00_512.hda` (ID 0, internal) | none on the first boot ([duo-230.md](duo-230.md), step 2); `NE4.hda` once it has booted | the same |

   - The file name only sets the SCSI ID. Pick IDs that no other device
     on that Mac's bus uses. On the IIcx, ID 3 keeps clear of an internal
     disk at 0.
   - Leave `WiFiMACAddress` out of `bluescsi.ini`. Each board then makes
     its own MAC from its serial number. A copied ini with a fixed
     address would give two Macs the same one.
   - The Quadra keeps its second Wi-Fi board as it is.
   - Never put two Copland cards on one Mac's bus. Never clone a card that
     has booted: it carries that Mac's host key and `provisioned` marker.
     To start a card again, copy the image from `out/universal-image`
     again.
   - Cards built without `--no-rom` hold the owner's Quadra ROM. Do not
     publish or share them.
3. **Before the first boot of each Mac** (once, in Mac OS):
   - IIcx: MODE32 7.5 on the startup disk and 32-bit addressing on in
     Memory ([iicx-test.md](iicx-test.md)). Without it Boot Linux stays in
     Mac OS by design. Monitors: one screen, **Thousands** if the
     RasterOps card offers it, otherwise **Millions**. Never 256 colours
     or fewer on that card: Linux has no colour-table driver for it (see
     "The IIcx's RasterOps TrueColor 24").
   - Duo: on AC power and **undocked** for the first night (see "The Duo
     230 and its MiniDock"). Memory: 32-bit addressing on, Virtual Memory
     off. Monitors: 16 greys (or 4).
   - Quadra: nothing new.
4. **First boot.** Each Mac boots Mac OS, then Linux. S05machine adapts
   the card and makes its SSH host key; on a 68030 this takes minutes in
   the background. The fingerprint appears on the screen and the serial
   port and in `/var/lib/copland/hostkey.fp`. Note it before you trust
   SSH to that Mac.
5. **Overnight.** With `--overnight`, the tests start by themselves about
   a minute after the desktop appears and run until `hours=` or
   `stop_at=`. To switch them off on one Mac:
   `doas rm /etc/copland/overnight.conf`. To stop a running night:
   `doas copland-overnight --stop`. Run the listener with
   `python3 tools/overnight/listen.py --bind <LAN address>` if the
   configuration has `push=`.
6. **In the morning.** See [overnight-tests.md](overnight-tests.md),
   "Owner's runbook", step 6: the listener's `out/overnight/`, or
   `ssh mac@<host> tar -C /var/lib/copland-test -cf - . > card-a.tar`, or,
   with no network, copy the image off the SD card and run
   `tools/overnight/extract.sh HD00_512.hda`. A copy is faster and safer
   than reading the SD card in place.

## What is the same on every card

All cards of one build have the same files. `cards.txt` and
`/etc/copland/build` record the build:

- **Kernel.** One kernel for the 68030 and the 68040. The CPU is chosen
  at run time, as on main. Two additions:
  - `CONFIG_ADB_PMU=y`, for the Duo's keyboard, trackball, clock, PRAM
    and power-off. The driver only accepts PMU type `MAC_ADB_PB2`, so it
    does nothing on the Quadra and the IIcx.
  - `patches/kernel/0110-scsi-dayna-polled-io-on-ncr5380.patch` marks
    BlueSCSI's DaynaPORT "borken". NCR5380 then moves its data by polled
    I/O, so Wi-Fi can receive on the IIcx and the Duo
    ([duo-230.md](duo-230.md), "BlueSCSI Wi-Fi"). The disk keeps
    pseudo-DMA. Only NCR5380.c reads the flag, so the Quadra's ESP is
    unaffected.
- **Userland.** The portable profile: desk, macbox and the tools are
  built with `-m68030`. The `quadra` profile's binaries contain
  68040-only FPU instructions and must not go on a shared card
  ([desktop-portability.md](desktop-portability.md)).
- **Boot Linux.** The 32-bit-checking launcher from
  [iicx-test.md](iicx-test.md). It stops in Mac OS unless 32-bit
  addressing is on. Its alert says to turn 32-bit addressing on in the
  Memory control panel, or, when this Mac cannot (no MODE32), to install
  MODE32 7.5 first. That matters on the SE/30, II, IIx and IIcx, whose
  ROMs are not 32-bit clean: in 24-bit mode with more than 8 MB Penguin
  would hand Linux an empty command line (no `root=`), and the kernel
  stops before Copland's `/init` could explain
  ([se30-boot.md](se30-boot.md), "16 MB with mac_ram="). On the Quadra
  and the Duo it changes nothing.
- **Startup volume.** The Memory and Monitors control panels are enabled.
  Display Preferences is left alone (`SCREEN=none`), so each Mac starts
  Linux at the depth Monitors chose.
- **Macs.** The minimal app set (SimpleText). Mac OS starts on demand
  (`MAC_ON_DEMAND=1`), so the desktop comes up first.
- **ROM and widgets.** The owner's Quadra ROM and `widgets.bin` from the
  build host, as in every image built so far. These cards are the
  owner's own and must never be published. With `--no-rom` the cards
  carry neither; see the next section.

## Beta images without a ROM

An image for anyone but the owner must not contain the owner's ROM. The
`NO_ROM=1` build leaves every ROM out, and each user's own ROM is
installed at the first boot.

The owner's decision (28 Dec 2026):

- **No image that leaves the owner's house carries a Mac ROM.** Every
  card for a tester is built with `NO_ROM=1` and `--no-rom`. The ROM must
  come from the tester's own Mac: Copland Installer's Save ROM writes it
  to the startup volume, and S04macrom installs it at the next boot. A
  ROM from anywhere else (a download, another Mac's file, the owner's) is
  not supported.
- **System 7.5.3 may go to some testers for now**, chosen by the owner,
  on `--no-rom` cards. It is not meant to ship in the end: a later image
  should take Mac OS from the tester's own disks too, as it does the ROM.
  Until then, treat a card as something lent to one tester, not as a
  download.

```sh
NO_ROM=1 scripts/build.sh                  # or SKIP_KERNEL=1 NO_ROM=1 ...
scripts/make-universal.sh --no-rom --stamp 1
```

What `NO_ROM=1` and `--no-rom` change:

| where | what |
|---|---|
| `scripts/build-in-container.sh` | does not install `images/quadra.rom` as `/etc/macbox/ROM`, and removes one that an earlier build left in `out/rootfs-extra`; does not install `widgets.bin` (bitmaps captured from the ROM's Control Manager, `tools/controls`); stops if the initramfs would still hold either |
| `scripts/make-hda.sh` (`NO_ROM=1`) | stops if the initramfs it is given holds `/etc/macbox/ROM` or `widgets.bin`. The same initramfs is the root and the rescue ramdisk on "Linux Boot", so the check covers both |
| `scripts/make-hda.sh` (`MAC_INSTALLER=FILE`) | puts Copland Installer at the top of the Mac startup volume (sda3) |
| `scripts/make-universal.sh --no-rom` | builds Copland Installer (`tools/installer/build.sh`, Retro68) and sets both of the above |

A build in a worktree has no `images/` folder, so it has no ROM anyway;
`NO_ROM=1` makes that a checked property rather than an accident.

### First boot: `S04macrom`

`/etc/init.d/S04macrom` runs before `S05machine`, only while
`/etc/macbox/ROM` does not exist. It looks for a file named `Mac ROM`:

1. on the real Mac's startup volume (`/etc/macbox/bootvol`): at the top
   of the volume, in a folder `Copland`, or on the Mac desktop
   (`Desktop Folder`);
2. in `~/Mac` of the desktop's user (`/etc/autologin`), only if that user
   is in the group `admin`, because the one ROM serves every user's Macs.

`/usr/sbin/macrom-import` (`macbox/romimport`) does the work:

- The startup volume is read with libhfs in a child process that runs as
  `nobody`, with no new privileges, 30 s of CPU, 32 MB of address space,
  no file writes and a 60 s alarm. Root opens the partition read-only and
  hands over the descriptor; the kernel never mounts the volume, so a
  malformed volume written by Mac OS can at worst make the child fail.
  The file in `~/Mac` is read by a child running as its user, through
  `openat2` with no symbolic links, and must be a plain file that user
  owns.
- Root takes at most 1 MB + 1 byte from the child and checks it: the ROM
  checksum (the first long is the sum of the 16-bit words after it,
  checked on the F1ACAD13, F1A6F343 and 97221136 ROMs), then the
  installer's classes (`ci_rom_class` in `tools/installer/core.c`: 512 KB
  or 1 MB with version `0x067C`, the same rule as MacBox's `CheckROM`).
- Classes A, B and C are written as `/etc/macbox/ROM`, root's, mode 0444,
  one link (MacBox shares the pages of such a file), through a temporary
  file and a rename that never replaces an existing ROM.
- The outcome goes to the console and to `/run/copland/rom`
  (`state=installed`, `unusable`, `damaged`, `absent`, `untrusted` or
  `error`, with the class, first long and size). The desktop's Mac OS
  command shows a note worded from it while there is no ROM
  (`desktop/src/rom_note.h`).
- On a boot whose command line rcS does not trust (`/run/cmdline-untrusted`)
  nothing is imported.
- Whoever can write the startup volume while no ROM is installed chooses
  the ROM that every user's Mac then runs. From Linux only root can: the
  disk devices are root's, mode 0600. The checks above test the file,
  not where it came from.
- Each boot without a ROM looks again, so a file put in place later is
  found at the next start. The desktop starts after `S04macrom` and uses
  the ROM's fonts at once; the text console's Monaco font is set earlier
  in rcS, so the console changes from the next boot on.

| class | ROMs | result |
|---|---|---|
| A | 1 MB, first long `F1ACAD13`: Quadra and Centris 610, 650, 800 | installed; the only ROM MacBox has run |
| B | 1 MB, `420DBFF3`, `F1A6F343`, `06684214` | installed, "never run: Mac OS may not start" |
| C | any other 512 KB or 1 MB 32-bit-clean ROM: IIci, IIsi, IIvx, LC II, LC III, Color Classic and others | installed, "never run under Copland: Mac OS may not start" |
| D | 256 KB, version `0x0178`: II, IIx, IIcx, SE/30; any ROM that is not 32-bit clean | not installed. Linux and the desktop work; Mac OS under Copland needs a 32-bit-clean ROM from another Mac the user owns |
| damaged | wrong checksum or size | not installed; save it again |

MODE32 does not make a class D ROM usable: it only lets Penguin start
Linux on those Macs ([installer.md](installer.md), "ROM handling").

### How a tester gets the file

With Copland Installer's **Save ROM** ([installer.md](installer.md)),
which the `--no-rom` cards carry at the top of the Mac startup volume.
On the cards that volume is called "Copland System" (sda3, the
partition named "MacOS"):

1. Start the Mac from the card and hold **Shift** while Mac OS starts, so
   that Startup Items (Boot Linux) do not run; or click Cancel in
   Penguin's boot delay.
2. Open **Copland Installer**, go to the Mac ROM screen and choose
   **Save ROM**. Save it as `Mac ROM` on that volume (the top of the
   volume, its folder `Copland` or its desktop). Save ROM reads the
   file back and compares it with the ROM.
3. Restart. Linux installs the ROM at startup and Mac OS can be started
   from the desktop.

On an SE/30, II, IIx or IIcx Save ROM offers no copy (class D). The user
can save a ROM on another Mac they own and copy that file to the top of
the startup volume as `Mac ROM`. A ROM file can also be placed in
`~/Mac` with the desktop's Finder (from a disk the desktop shows under
`/Volumes`) or over SSH.

To change the ROM later, an administrator removes it
(`doas rm /etc/macbox/ROM`) and restarts with the new file in place.
Snapshots are bound to the ROM and are made again.

### Tested

Host test `macbox/romimport/test.sh` (made-up ROMs with valid checksums;
no Apple ROM is read): every class, damaged, short and oversized files,
the three places on a volume, a folder named `Mac ROM`, random bytes as a
volume, 40 volumes with damaged catalog and master directory blocks
(only the intact ROM is ever installed), symbolic links and foreign
files in `~/Mac`, an existing ROM kept, the whole `S04macrom` flow under
BusyBox and the desktop's note texts. `make -C desktop test` checks that
each note fits its window.

On 28 Dec 2026, with a `NO_ROM=1` build (none of this ran on a real Mac):

- The initramfs and a `--no-rom` card were searched for the owner's
  Quadra ROM: no copy (see the next section for the pieces of it that
  System 7.5.3 shares).
- The image's own m68k `macrom-import` under `qemu-m68k -cpu m68030`
  read the host test's volumes as in the host test (class A and C
  installed 0444 root, class D, damaged, empty and random volumes
  refused).
- QEMU q800 (68040), initramfs boot, `macbox/romimport/qemu-test.py`:
  the desktop starts without a ROM, `state=absent`, no MacBox; the
  disk devices are root's, 0600; the SE/30's ROM (class D) on the
  startup volume is refused; the Quadra ROM is installed root's, 0444,
  one link, the same bytes; MacBox then starts from it ("jumping into
  ROM", the Finder idle after 10 s) and still runs a minute later.
- QEMU q800, disk boot of a `--no-rom` card with its own command line:
  the card as built says "none found" and how to get the ROM, and
  starts the desktop; a copy with `Mac ROM` at the top of "Copland
  System" installs it at startup, and the file on the card's root is
  root's, 0444, with the ROM's bytes.

Not run: Snow (68030) or a real Mac, the `~/Mac` path in an emulator,
and the note in the desktop's window (only its size was checked).

### Apple software still on a `--no-rom` card

`--no-rom` removes ROMs only. The cards still carry the Apple software
below. Under the owner's decision above, these cards may go to testers
the owner picks, but the System 7.5.3 files are to be taken out of
distributed images later:

| on the card | from | how it gets there |
|---|---|---|
| Mac startup volume "Copland System" (sda3): System, Finder, System 7.5 Update, System 7.5.2 Update, Memory, Monitors, Monitors & Sound and Sound control panels, Finder Help, ObjectSupportLib, AppleTalk, Display and Finder Preferences. No enabler; the fonts and sounds are those inside the System file | `out/system753/system.dsk` (Apple's "Minimal System for any Macintosh", [system753.md](system753.md)) | `make-universal.sh:88-100` (`BOOTVOL`), copied by `make-hda.sh:239` |
| MacBox's volume "Mac" (sda6): the same System 7.5.3, SimpleText (in Apple Extras), Finder Scripting Extension, ObjectSupportLib | `out/system753/console.dsk` | `MACVOL`, `make-hda.sh:109-113` and `:400` |
| `/var/lib/macbox/appbase.dsk` on the Linux root: System 7.5.3 with SimpleText | `out/system753/minimal.dsk` (`APPSET=minimal`) | `make-universal.sh:115` (`APPBASE`), `make-hda.sh:217-219` and `:260-261` |
| Chicago, Courier, Geneva, Helvetica, Monaco, New York, Palatino, Symbol and Times suitcases in the app base and on "Mac" | Easy Install fonts of `images/system753.dsk` | `prepare_fonts`, `make-hda.sh:196-199`, `:219` and `:402` (`tools/appmacs/standard_fonts.py`) |
| Apple's SCSI driver (`Apple_Driver43`) and the driver descriptor map | `~/repo/macemu/MacOS81.hda` (Mac OS 8.1's Drive Setup) | `TEMPLATE`, `make-hda.sh:126`, copied by `scripts/hda-assemble.py` (`make-hda.sh:422`) |
| `/usr/share/desktop/application.rsrc`: the generic application icon | the System file of the startup volume | `scripts/application-icon.py`, `make-hda.sh:240-241` and `:341-342` |
| `/etc/macbox/apps/.finf`, `.rsrc`: SimpleText's icons, `vers` and `SIZE` | the app base | `scripts/profile-icons.py`, `make-hda.sh:246-248` and `:276-281` |

The build scripts copy none of these into the initramfs (the rescue
ramdisk on "Linux Boot"); `make-hda.sh` adds the last three to the root
after unpacking it. A search of a `--no-rom` card for 385
128-byte pieces of the Quadra ROM found 23 in each System 7.5.3 volume
(startup volume, "Mac", the app base), the same 23 as in the clean
System 7.5.3 disks made by Apple's installer: the System file repeats
some of the ROM's code and resources. It found 3 in the Linux kernel
(common 68k code) and none in the initramfs. No copy of the ROM.

Not Apple's: the kernel and userland, Penguin 19 (GPL, its licence must
ship with it), Boot Linux, Linux Terminal and Linux Toolbox on "Mac",
Copland Installer. No snapshot is shipped: each Mac makes its own.

## What differs per card

`make-universal.sh` writes each card with `make-hda.sh`. Each card gets:

- a random root partition name `Copland-<hex>`;
- a matching "Linux Boot <hex>" volume;
- its own Penguin command line and `/etc/boot-cmdline`;
- `/etc/copland/card` (`card=a`).

Without different names, two copies on one SCSI bus could mount each
other's root. The owner keeps spare BlueSCSIs next to the ones already in
use, so this matters.

No card carries an SSH host key. Each Mac makes its own at first boot.

## First boot: `S05machine`

`rootfs/etc/init.d/S05machine` runs at every boot, before the other
services. The same script is in every image, so it does nothing harmful on
a Mac that is not one of the three. Its steps:

1. **Detect.** It reads the model from `/proc/hardware`, the CPU and FPU
   from `/proc/cpuinfo`, the RAM, and the screen from
   `/sys/class/graphics/fb0`. It writes them to `/run/copland/machine`
   and `/var/lib/copland/machine.txt`. The class is `q610` (the
   "Quadra 610" or "Centris 610" ROM name), `iicx`, `duo230` (`duo` for
   the other Duos) or `other`. Nothing is cached, so a card that moves to
   another Mac is detected again.
2. **MacBox RAM caps** (`/run/copland/macbox.env`). `macbox-start` and
   `macbox-app` read these values with awk; neither script sources the
   file. The steps are by MemTotal, which is 3.5 to 4 MB less than the
   RAM installed: the kernel and its reserved pages take the rest
   (measured: 12 MB in QEMU gives 7856 KB, 20 MB gives 15964 KB, a 16 MB
   SE/30 in Snow 12392 KB).

   | MemTotal | For example | Tier | Console Mac | App Macs | Macs at once | Finder indexer | Swap file | `COPLAND_IDLE_PREPARE` |
   |---|---|---|---|---|---|---|---|---|
   | up to 12 MB | the 12 MB Duo (about 8 MB), the 16 MB SE/30 (about 12 MB) | `tiny` | none (desktop only) | 2 MB | 1 | off | 16 MB | 0 |
   | 13 to 24 MB | the 20 MB IIcx (about 16 MB) | `small` | 4 MB, alone | 2 MB | 2 | on, paused while a Mac starts | 16 MB | 0 |
   | 25 to 56 MB | | `normal` | 6 MB | the profile's size | no limit | on | none | 0 |
   | more | the Quadra | `normal` | the profile's size | the profile's size | no limit | on | none | 1 |

   "Macs at once" (`COPLAND_MACS_MAX`): `macbox-app` and `macbox-local`
   refuse one Mac more, and on the small tier an app Mac while the console
   Mac runs; `macbox-start` refuses the console Mac while another Mac
   runs, each with a message that names the Mac to quit. Within the count
   a Mac starts only while there is memory for it
   ([low-ram.md](low-ram.md): the rule, the reserve, the swap file and the
   OOM scores). Without it the kernel's OOM killer would pick a process,
   possibly desk. The idle-preparation flag is recorded
   but not used yet. The image is built with `MAC_ON_DEMAND=1`, which
   turns idle preparation off, and `macbox-local --prepare` does nothing
   under 64 MB anyway.
3. **Desktop settings** (`/run/copland/desk.env`), which `S49desktop`
   reads by name, never by sourcing:
   - `DESK_GRAYSCALE=1` on a grey panel, at 4 or 8 bits. Without it the
     panel would show the 16-colour palette. macfb names screens by
     model, so the rules are:
     - "GSC" at 640x400: the Duo 210/230 and PowerBook 160/165/180
       panels. macfb calls any screen of those models "GSC", a MiniDock
       or external monitor too, so the size decides.
     - "GSC" at 640x480 on a PowerBook 150, which has no external video.
     - "CSC" at 640x400 on a Duo 250 or 280. The colour 270c and 280c
       are "CSC" too, so the model name decides.

     The PowerBook 190 and 520 share their model number with their
     colour versions and get no greys. A grey monitor on a NuBus card
     cannot be told apart at all: `copland.grays` on the kernel command
     line asks for greys on any 2, 4 or 8 bpp screen, and `copland.colors`
     turns the automatic choice off. Both count only on a trusted command
     line (`doas boot-cmdline accept` after changing Penguin's prefs).
     `macbox-start` passes the setting to a full-screen Mac as
     `MACBOX_GRAYS=1`, which switches it to Grays once it has started.
     The boot splash, painted before S05 runs, still uses the colour
     palette. Tested only with `tools/overnight/test-s05.sh` fixtures and
     in QEMU, not on a PowerBook.
   - `DESK_NO_INDEX=1` up to 12 MB of MemTotal. `S49desktop` then starts
     desk with a copy of `/etc/desk/session` without `deskindex`, in
     root's `/run/desk/session`. Finder search still works by walking
     the folders ([search.md](search.md)). On the 16 MB SE/30 in Snow the
     indexer held 1.1 MB resident while the first launch of a Mac ran.
4. **Host name.** If `/etc/hostname` is missing, the host name becomes
   `<class>-<card>`, for example `duo230-c`. A name chosen in the Sharing
   panel is kept. A name that S05 chose (recorded in
   `/var/lib/copland/hostname.auto`) changes when the card moves to
   another class of Mac.
5. **First boot of the card** (no `/var/lib/copland/provisioned`):
   - It deletes the Wi-Fi profiles in `/etc/bluescsi-wifi`, unless
     `/etc/copland/keep-wifi` exists. The BlueSCSI's own Wi-Fi settings
     in `bluescsi.ini` are not on this disk and are not touched.
   - It deletes the files in `/var/log`.
   - It deletes any host key that was not made on this card.
   - It syncs, and only then writes the `provisioned` marker (through a
     temporary file). The root is ext2 without a journal: after a power
     cut in this step the next boot does it again. Every step is safe to
     repeat.
6. **SSH host key.** A key that `dropbearkey -y` cannot read back, as a
   power cut soon after the key was made can leave, is moved to
   `/etc/remote/hostkey.bad`. Without this, desk-ssh would keep the
   broken non-empty key and SSH would never start. A missing key is
   made in the background at nice 19, synced, then renamed into place,
   so it is ready when SSH starts. On a 68030 this takes minutes. The
   fingerprint of the key in place (S05's or desk-ssh's, whichever came
   first) is printed through the kernel log on the screen and the serial
   port, and is saved in `/var/lib/copland/hostkey.fp`. Check it before
   trusting the machine.

S05machine never stops the boot and never turns a service off. Its errors
go to `/var/lib/copland/s05.log`. With a read-only root it only detects.
`copland.noprovision` on the command line limits it to detection. That is
a change to the command line, so rcS also treats the boot as untrusted.

`tools/overnight/test-s05.sh` runs S05machine under BusyBox against
made-up `/proc` and `/sys` files for each of the three Macs.

## Snapshots on two CPU types

A snapshot holds the CPU's state, so a 68040 snapshot cannot resume on a
68030 ([snapshots.md](snapshots.md)). On a 68030, `macbox-app` adds
`-030` to the snapshot variant (for example
`SimpleText-desk-8-ram2-set-minimal-030`). A card moved between the
Quadra and the IIcx keeps one set of snapshots per CPU, instead of
rebuilding at each move. 68040 names are unchanged, so existing Quadra
snapshots stay valid. A launch whose RAM was capped by S05 also gets its
own variant. `macbox-app --forget` removes the new names too.

## The owner's three Macs

The owner's answers of 2026-12-21, and what the image does with them.

### Memory: a 20 MB IIcx and a 12 MB Duo

| Mac | RAM | MemTotal (expected) | Desktop | Mac OS in MacBox |
|---|---|---|---|---|
| Quadra 610 | as before | over 56 MB | yes | as before |
| IIcx | 20 MB (the 2026-12-29 boot log: "memory size 0x14", "15948K/20480K available") | 16352 KB | yes, with the Finder indexer | two 2 MB app Macs at once, or the 4 MB console Mac alone ([low-ram.md](low-ram.md)) |
| Duo 230 | 12 MB | about 8 MB | yes, without the indexer, print service or AppleTalk printers | **none**: too little RAM, and no FPU (below) |

Measured in emulators, not on the Macs:

- **12 MB (QEMU q800, MemTotal 8244 KB).** The desktop comes up. With
  it idle, `MemAvailable` is 2.1 to 2.3 MB; desk and the Finder hold
  about 1.1 and 1.5 MB, the kernel's slab 1.9 MB. A 2 MB Mac needs about
  3.5 MB. A launch forced past the harness's check made the OOM killer
  end deskfinder, then macprintd. `macbox-app` now refuses such a launch
  on a capped machine ("not enough free memory for a 2 MB Mac (1904 KB
  available, 3584 KB needed)"). The page cache is so small that the
  machine was sluggish: in one run SSH took 200 s to answer and the idle
  sample showed 93% irq time from disk reads. So the Duo is a desktop
  machine. The 8 MB SE/30 in Snow (4 MB MemTotal) did not reach the
  desktop at all; 12 MB is just past that line.
- **20 MB (QEMU q800, MemTotal 15964 KB, class `other`).** All tests
  passed; the 2 MB SimpleText Mac took its snapshot and restored. With
  SimpleText running, `MemAvailable` was 7.8 MB and `macbox-start`
  refused the console Mac ("this Mac has RAM for one Mac at a time; quit
  SimpleText-1 first"; the message now leaves out the "-1"). With the
  console Mac running, SimpleText was refused, and desk-app showed the
  reason in a note
  (`out/universal-image/depth-8/one-mac-refusal-8bpp-20MB.png`).
- **16 MB SE/30 in Snow (68030, MemTotal 12392 KB).** See "Checked in
  emulators": with the quit fix below, the 2 MB Mac took its snapshot
  and restored. During the soak `MemAvailable` was 5.6 MB.

**Why the 2 MB SimpleText Mac quit in Snow.** It was not memory. macbox
ends an app Mac when its application's menu bar and window list are both
empty for two seconds ([app-macs.md](app-macs.md)). It took a menu bar
alone as "the application is running", and on a 68030 that happened
before the System had set those globals: in one run the "running" line
came before the boot blocks were read. The real start of SimpleText,
from process creation to its first event, then took more than 300 s in
Snow, and its first two seconds with no menu bar ended the Mac. The
`SimpleText idle 416.185 s after start` line of the fixed run shows how
long that is. macbox now counts the application as running only at its
first idle point, and before that needs 120 s without a menu bar or
window to call it a quit. A real IIcx runs at about the speed Snow
emulates, so the same false quit was to be expected there.

### The Duo 230 and its MiniDock

The owner has a Duo MiniDock, not a Duo Dock. Neither the Duo nor the
MiniDock has an FPU, so this Duo never has one. MacBox still tells Mac OS
there is an FPU, and a Mac on this Duo could loop on F-line traps at 100%
CPU ([duo-230.md](duo-230.md), "FPU"). Until macbox/no-fpu-host (#74,
MacBox tells the Mac there is no FPU) and kernel/fpu-emu-sigill (#73)
are in the image, the overnight harness starts no Mac on a Mac without an FPU and
reports the app tests SKIP with the reason
([overnight-tests.md](overnight-tests.md), `fpu_less_apps`). With 12 MB
there is no room for a Mac anyway, so on this Duo the nights test the
boot, the PMU, the screen, the desktop, SSH over Wi-Fi and the soak of
an idle desktop.

**Run it undocked** for the first night, on AC power, with the panel at
16 greys. That is the path that was studied. The MiniDock adds unknowns
and no FPU:

- **Video.** Linux has no driver for dock video. macfb uses the screen
  Mac OS made the main one. A monitor on the MiniDock would get the
  Duo 230's "GSC" name from macfb and a fixed palette at 8 bits or fewer.
  S05machine sets the 16 greys only for the 640x400 panel, so a monitor
  is never drawn in greys. Untested.
- **SCSI.** The kernel registers a second 5380 for a dock, at addresses
  from the Duo Dock II developer note, with no interrupt and no
  pseudo-DMA. Whether the MiniDock's SCSI port is the Duo's own bus or
  that chip is not verified. The port is believed to be HDI-30, not
  DB-25.
- **Serial.** The MiniDock's serial port is the one real benefit for a
  first night: a serial console shows where an early boot stops.

If the spare BlueSCSI v2 cannot go inside the Duo, dock it with no
monitor on the MiniDock, so the panel stays the main screen, and put the
BlueSCSI on the MiniDock's SCSI port. Where it goes is a question for
the owner (below).

### The IIcx's RasterOps TrueColor 24

Linux has no driver of its own for this card. macfb finds the frame
buffer by its address in the card's slot and calls it "Generic NuBus"
([cards.md](cards.md)). What that means at each depth Monitors offers:

| Monitors | Linux | desk | Advice |
|---|---|---|---|
| 256 colours or fewer | 8 bits or fewer, **fixed palette** (no colour-table driver for this card) | the colours Mac OS left in the card. desk's palette is Apple's standard 256 colours (`desktop/src/gfx.c`), so the desktop is probably right if Mac OS left its default palette; the kernel's text console is unreadable at 8 bits (audit of 2026-12-24) | not first: Thousands or Millions are safer; send a photo if you try it |
| Thousands | 16 bits, RGB 555, `TRUECOLOR` | `display_present_rgb555`, host tests pass | **use this if offered** |
| Millions | 32 bits (xRGB), `TRUECOLOR` | the 32-bit path, as on QEMU's 24-bit DAFB | use this if Thousands is not offered |

Thousands over Millions, as an expectation, not a measurement: desk
keeps the same memory at both depths (a 640x480 RGB buffer of 1.2 MB
and a 300 KB index shadow, which 8 bits would not need), but at
Thousands every repaint writes half as many bytes across NuBus. On a
16 MHz 68030 those writes are the slow part. Thousands costs a
conversion per pixel in desk; Millions is correct with no conversion.
Many 24-bit cards of that age offer 1, 2, 4, 8 and 24 bits only, with
no Thousands; then Millions it is. Neither depth has run on the card.

What was checked:
- **QEMU q800 at 24 bits** (`-g 640x480x24`, 20 MB): macfb reported
  `640x480x24, linelength=4096` (since patch 0210 it reports these
  4-byte pixels as 32 bits per pixel), S05 recorded `FB=640x480 FB_BPP=24`,
  and every harness test passed. Screenshots:
  `out/universal-image/depth-24-ram20/shot-1-*.png` (the desktop and
  SimpleText in a desk window; colours correct). QEMU's DAFB has no
  16-bit mode, and its NuBus card uses the same mode table, so
  **Thousands was not run in any emulator**; only desk's host test of
  the RGB 555 path covers it.
- **8 bits** for comparison: `out/universal-image/depth-8/`.

S05machine records the screen as `FB`, `FB_BPP` and `FB_NAME` in
`/run/copland/machine`, and the harness puts it in the `identity` line
and in `summary.txt` (`screen=640x480x16 Generic_NuBus`). On the IIcx,
`S10cards` also prints the card's slot and the palette warning at boot.
If the card is not found as "Generic NuBus" (its frame buffer outside
its slot space), boot once with `nubus.populate_procfs=1 cardreport` and
send `/var/log/nubus-report.txt` ([cards-runbook.md](cards-runbook.md)).

### BlueSCSI v2: Pico or Pico W

Only a board with a Raspberry Pi Pico **W** (or Pico 2 W) has Wi-Fi. To
tell them apart:

- **Look at the Pico module** on the BlueSCSI. A Pico W has a small
  square silver metal shield next to the end opposite its USB socket,
  with the antenna trace beyond it, and "Pico W" printed on the module.
  A plain Pico has no shield there; its RP2040 chip and flash chip are
  in the open.
- **Ask Linux.** With an `NE4.hda` file on the card and `WiFiSSID=` in
  `bluescsi.ini`, a Pico W board shows a DaynaPORT device at ID 4. The
  harness lists every SCSI device in `machine.txt` ("--- SCSI"); a
  `Dayna` line there means Wi-Fi hardware. Without one, the `wifi` test
  reports SKIP "no network interface" (IIcx, Duo) or FAIL "no DHCP
  lease" (the Quadra, whose own Ethernet port has no network behind it).
- **The BlueSCSI's own log**, `log.txt` on the SD card, names the
  firmware and board at start-up. Not checked here which words it uses.

The harness does not need Wi-Fi. Without it nothing is pushed and there
is no SSH; every result stays in `/var/lib/copland-test` on the card and
`tools/overnight/extract.sh` reads it off a copy of the image. Checked
twice on 2026-12-21: QEMU q800 at 12 MB with no network card (5 of 5,
results read with `extract.sh`), and Snow's SE/30, which has no network
at all (`wifi SKIP no network interface`, results read with
`extract.sh`). On a plain Pico board, leave `NE4.hda` off the card.

## Checked in emulators (2026-12-21)

None of this ran on a real Mac. Emulator timings are not real-Mac
timings. Logs are under `out/universal-image/` on the build Mac.

**QEMU q800 (68040 path)**, 128 MB, `tools/overnight/qemu-check.py`,
card `q` of the same build with a one-hour configuration and a listener (builds 7e52644 and 747e462, the same results on each):

- Two boots of one card: 10 of 10 checks passed. The first boot
  provisioned the card (`first boot of card q` once in
  `/var/lib/copland/s05.log`) and made the host key. The second boot did
  neither and kept the same fingerprint.
- Each run: desktop, SSH as `mac` with the key, SimpleText cold (snapshot
  taken after 6 s) and warm (`restore: first idle` after 1 s), idle,
  Wi-Fi through QEMU's Ethernet, two soak cycles, and a clean stop after
  about 236 s. Sound and the Open dialog: SKIP, as designed.
  `summary.txt` arrived 14 times per run, after each test.
- No network (`--no-net`): the harness ran to its stop. Thirty pushes
  failed and were only logged. Wi-Fi was reported as FAIL "no DHCP lease"
  (q800's on-board Ethernet exists, with no network behind it), and
  `extract.sh` read the whole results folder off the disk image.
- QEMU's Quadra 800 is class `other`. The `q610` class itself is only
  covered by `test-s05.sh`.

**Snow, Mac SE/30 (68030 + 68882, NCR 5380 SCSI)**. Snow has no IIcx
video card ROM on this Mac, so this is the closest model: the IIcx's CPU,
FPU, SCSI chip, VIAs and ADB, with built-in 1-bit video instead of NuBus.
Snow boots its own System 7.0.1 disk and Penguin, with the card as the
second SCSI disk, because the card's System 7.5.3 Boot Linux needs 32-bit
addressing, which an SE/30 ROM without MODE32 does not have.

- **8 MB** (the shipped kernel, the card's own command line): Linux
  booted from the card (`init: Copland root /dev/sdb5`), S05machine ran
  (`other, 68030, FPU yes, 4 MB`), and the services started. The splash
  then stayed for the remaining 20 emulated minutes, with 280 KB free.
  An 8 MB Duo should not be expected to reach the desktop.
- **16 MB** needs a test kernel: patch 0091 from #68 (`mac_ram=16M`,
  Penguin's 24-bit memory map) and the command line built in, because
  Penguin empties it above 8 MB. The card copy's `/etc/boot-cmdline`
  was set to that line so rcS trusts it. Results, two runs:
  - Linux had 12 MB. First boot provisioned the card in 94 s
    (host name `copland-s`, marker written). desk-ssh made the host key
    before S05's background job; S05 then recorded desk-ssh's
    fingerprint, as it should.
  - The desktop came up (desk socket at 158 s, `/init` at 17 s), and
    the Finder answered. SSH listened at 517 s.
  - The 2 MB SimpleText Mac (S05's cap for 13 to 24 MB) used the new
    `SimpleText-desk-8-ram2-set-minimal-030` snapshot name, reached
    `startup application SimpleText running` after 77 s, and then quit
    and shut down without a snapshot, in both runs. The first run's
    harness reported this as a PASS; that bug is fixed and the second
    run reported FAIL. The cause was macbox's quit detector, not memory
    (see "The owner's three Macs", "Memory").
  - The idle sample showed 62% nice CPU: S05's background key
    generation, still running after desk-ssh had made a key, or the
    Finder's indexer.
  - The harness's progress lines reached the serial console, and its
    results were read off the disk image with `extract.sh`.
- **16 MB again, with the quit fix** (a copy of the same card with the
  new macbox, S05machine, S49desktop, macbox-app, macbox-start and
  copland-overnight written in, second boot of the card; out/universal-image/snow-run/run16c):
  9 PASS, 0 FAIL, 3 SKIP (open dialog, sound, Wi-Fi: "no network
  interface"). MemTotal 12 MB is now the smallest step, so no indexer
  ran.
  - `app_cold` PASS: the snapshot was taken 637 s after the launch.
    SimpleText reached its first idle point 416 s after macbox started,
    and the snapshot took 109 s to save.
  - `app_warm` PASS: `restore: first idle` after 177 s.
  - One soak cycle PASS (a launch from the snapshot in 182 s);
    `MemAvailable` 5.6 MB.
  - With SimpleText idle in the background, the CPU was 4.6% idle
    (32% user, 64% system). On a 68030 an idle Mac is not cheap.
  - Results read off the image with `extract.sh`. The run before had
    left the root unclean; `/init`'s `e2fsck` repaired it and rebooted,
    as designed.

**QEMU q800 at the owner's RAM sizes and at 24 bits** (build d8088dc
plus this round's changes, card `q`; out/universal-image/ram12-duo,
depth-24-ram20, probe12, probe20):

- 12 MB, no network (`--no-net`): 5 of 5. The desktop came up; app
  tests SKIP "MemAvailable below 2 MB + 1.5 MB"; Wi-Fi FAIL "no DHCP
  lease" as before; results read with `extract.sh`.
- 20 MB at 24 bits: every test passed up to the stop (snapshot after
  10 s, restore after 6 s, two soak cycles). The check itself did not
  finish: about 20 s after the Wi-Fi test, the kernel warned
  `macsonic: DMA addr 0x003b8056+74 overflow (mask ffffffff, bus limit
  0)` while wget sent, and every later transmit failed ("failed to map
  tx DMA buffer"), so the last pushes never arrived. That address is in
  the kernel image's range; pages freed from the kernel's init section
  may be what the network stack was handed. Not seen at 128 MB. It is
  the on-board SONIC driver, which the Quadra 610 also has, and has
  nothing to do with this branch's changes. Not investigated further.
- 12 and 20 MB by hand over SSH: the free-memory refusal and the
  one-Mac-at-a-time refusals described above.
- **Build 9134120** (all of this round's commits, card `q` in
  out/universal-image/qemu4): at 128 MB, two boots of one card, 10 of
  10, as before this round (out/universal-image/final-128). At 12 MB
  without a network, 5 of 5 (final-12): `appletalk` and `macprint` "not
  started: this Mac has too little RAM for a Mac", no indexer, desktop
  up, `MemAvailable` 2.2 to 2.5 MB, app tests SKIP, a clean stop after
  154 s, results read with `extract.sh`.
- The owner's cards a, b and c were built again from 9134120 with
  `tools/overnight/overnight.conf.example` and the test key, as before;
  their checksums are in `out/universal-image/cards.txt` (the previous
  set's in `cards-747e462.txt`).

## Not in this image

These items are in the design but not in this branch:

- **One kernel and one set of binaries per CPU.** The design (Section
  1.3) would give the Quadra a 68040 kernel and `-O3` desk and macbox.
  Build it only if a Quadra A/B Speedometer run shows that the portable
  build misses the target.
- **FPU-emulator trap fix.** Without an FPU (the owner's Duo, docked in
  its MiniDock or not), an F-line opcode that the kernel emulator rejects
  traps again for ever. The fix is a SIGILL from `fp_entry.S` (branch
  kernel/fpu-emu-sigill). Until then, a Mac on the Duo can hang at 100%
  CPU ([duo-230.md](duo-230.md), "FPU").
- **MacBox telling its Mac there is no FPU** when the host has none
  (branch macbox/no-fpu-host). Until both are in, the overnight harness
  starts no Mac on a Mac without an FPU (`fpu_less_apps=auto` looks for
  that branch's `MACBOX_FPU` setting in the macbox binary).
- **Grey flag in macfb for GSC models.** This would replace step 3
  above.
- **The Centris 610 ROM ident in quadra_pcm.** A "Quadra 610" whose ROM
  says Centris has no sound.

## Open pull requests the image gains when they merge

Since d6ddb79 this branch contains main with #66 to #71 (private Macs
resume from a snapshot, smooth sound and the Quadra's PCM counters, the
SE/30 in Snow and `mac_ram=`, installers without the Finder, SSH that
does not depend on desk, macpapd stopped at shutdown). The owner cards
of 2026-12-21 were built earlier, from d42b93a, and have none of these.

Still open:

| PR | What the cards gain |
|---|---|
| #73 kernel/fpu-emu-sigill | patch 0111: on a Mac without an FPU (the Duo), an F-line opcode the kernel's emulator cannot run gives SIGILL instead of looping for ever (K3) |
| #74 macbox/no-fpu-host | MacBox tells Mac OS there is no FPU when the host has none. With it, `fpu_less_apps=auto` lets the harness start Macs on the Duo. Both #73 and #74 are needed for that. |
| perf/quadra-mmu | 68040-only MMU work. It sits behind `CPU_IS_040` checks, so the shared kernel can carry it. Its boot words stay off the shared command line until the Quadra proves them. |

Neither FPU pull request changes anything on the Quadra 610 or the IIcx
except one cold boot of each Mac after #74 (snapshots then record the
FPU answer), and on the 12 MB Duo there is no room for a Mac anyway, so
the cards for the first night do not need them.

Patch numbers: this branch uses 0110, #73 uses 0111.

## Facts needed from the owner

Each of these facts changes the plan for a night of tests. The overnight
harness records most of them itself.

Answered on 2026-12-21: the IIcx has about 20 MB and a RasterOps
TrueColor 24; the Duo has 12 MB and a Duo MiniDock; the spare boards are
BlueSCSI v2. See "The owner's three Macs". Still open:

| Question | What changes |
|---|---|
| Are the spare BlueSCSI v2 boards Pico W (or Pico 2 W)? Firmware? | Without Wi-Fi there is no push and no SSH, and the results stay on the SD card. See "BlueSCSI v2: Pico or Pico W". |
| Where does the Duo's BlueSCSI v2 go: inside the Duo (a board made for PowerBooks), or outside on the MiniDock's SCSI port (a desktop or DB-25 board, with an HDI-30 cable)? | Inside: run undocked. Outside: dock with no monitor on the MiniDock, and the disk is on a bus that has not been studied. |
| The Duo on AC power? | AC power is required: Linux cannot read the battery. |
| IIcx: does Monitors offer Thousands on the TrueColor 24, and at what resolution? MODE32 and 32-bit addressing; 68882 present? | Thousands if offered, else Millions; never 256 colours. Without 32-bit addressing, Boot Linux stays in Mac OS by design. |
| IIcx: is it 20 MB ("I think")? The harness's `identity` line will say. | Anything from 17 to 28 MB installed gives 13 to 24 MB of MemTotal, one step with the same caps; only the margin changes. |
| Is the Quadra's `/proc/hardware` model "Quadra 610" or "Centris 610"? | Centris: no sound until the quadra_pcm ident change. |
| May the Quadra ROM stay on the IIcx and Duo cards? | No: build those cards without `images/quadra.rom`. They then run the desktop without Mac OS. |
| A Mac and an IP for `tools/overnight/listen.py`? | This gives the `push=` setting. |
| A serial console on any machine? | It would catch early-boot hangs on the Duo. |
