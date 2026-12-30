# Booting from a disk: ext2 root and a BlueSCSI .hda for real Macs

Status 2026-12-16. `scripts/make-hda.sh` builds `out/HD00_512.hda`, a raw
SCSI disk image (Apple partition map, Apple driver, 512-byte blocks) that a
real 68k Mac boots from a BlueSCSI at SCSI ID 0. Mac OS 7.5.3 starts, a
Startup Items launcher starts Penguin 19, Penguin boots Linux with its root
filesystem on an ext2 partition of the same disk, and rcS starts macbox on
the System 7.5.3 partition. No initramfs is used on this path (Penguin's Ram Disk option is off), so
an 8 MB SE/30 or a 12 MB Duo never unpacks one; the initramfs build for
`qemu -kernel` keeps working. The rescue `initrd.gz` on Linux Boot is the
full initramfs and needs about 17 MB for its unpacked files, so it only
unpacks on machines of 28 MB or more (docs/known-issues.md, "32 MB q800
panicked while unpacking the initramfs").

Tested: the whole chain on QEMU q800 with the **real Quadra ROM**
(`images/quadra.rom`, F1ACAD13) to the Finder inside macbox, and Mac OS ->
Penguin -> Linux -> ext2 root -> shell on Snow's emulated 8 MB SE/30. Not
tested on real hardware yet.

## Booting with other SCSI disks

The default HDA build gives the Apple partition map entry for Linux root
a fresh `Copland-<hex>` name and passes it to Penguin as `root=PARTLABEL=...`.
Build the kernel and userland together with `scripts/build.sh` first. Kernel
patch 0081 exposes Apple partition names to Linux's early root lookup.
An explicit `CMDLINE` preserves the old fixed-device layout for custom tests.

The examples below assume the HDA is the first Linux disk. When another
hard disk gets `sda`, the same image may instead use `sdb5` or `sdc5`.
On labelled builds, `/init` reads the mounted root's device number, checks
that filesystem and binds the matching boot and MacBox paths at runtime.
Keep just one copy of a given HDA attached. Clones share a partition label.
Use distinct SCSI IDs for all devices.

Test an ID 3 boot with two extra disposable disks using the following
command. Remove one or both `--blank-id` options for the other cases.

```sh
python3 scripts/qemu-rom-boot.py --hda out/HD30_512.hda --scsi-id 3 \
  --blank-id 0 --blank-id 1 --out out/rom-scsi --pram out/rom-scsi/pram \
  --pram32 --wait-for 'rcS: done' --after 15 --total 160 --ram 64
```

Look for `init: Copland root /dev/sdc5, boot /dev/sdc3, MacBox /dev/sdc6`
in the serial log when both extra disks precede the HDA.

## Disk layout

```
sda1  Apple_partition_map  Apple                63 blocks
sda2  Apple_Driver43       Macintosh            32 blocks   SCSI driver (copied from ~/repo/macemu/MacOS81.hda)
sda3  Apple_HFS            MacOS             224 MB         System 7.5.3 (BOOTVOL, default images/system753.dsk): the real Mac's boot volume; root only
sda4  Apple_HFS            Linux Boot         16 MB         Penguin, vmlinux (stripped ELF), initrd.gz (rescue ramdisk, not loaded)
sda5  Apple_UNIX_SVR2      Copland-<hex>      64 MB         ext2, filesystem label aux68root
sda6  Linux_macbox         Mac               224 MB         System 7.5.3 (MACVOL): macbox's disk, written by the user's Mac
total 529 MB; partitions start on 1 MB boundaries
```

Round 3 split the Mac volume in two (docs/accounts.md, "Boot volume"):
before, sda3 was both the boot volume and macbox's disk, so the user's Mac
could rewrite Penguin's prefs (the kernel command line) and Startup Items
and get root at the next boot. `Linux_macbox` is not a type the Apple
driver mounts, so the real Mac never sees sda6.

Linux numbers Mac partitions by map entry (`sda: [mac] sda1 sda2 sda3 sda4
sda5`). Apple_UNIX_SVR2 is the type A/UX and Debian m68k use for Unix
partitions; Mac OS ignores it.

## Building

```
scripts/build.sh                     # out/vmlinux.stripped + out/initramfs.cpio.gz (+ ROM in the rootfs)
scripts/make-hda.sh                  # -> out/HD00_512.hda, ~10 s
```

`make-hda.sh` (env: KERNEL, INITRD, MACVOL, TEMPLATE, ROOT_MB, BOOT_MB,
CMDLINE, DELAY, RAMSIZE, MAC_MINIMAL, SCREEN, E2FSCK; see the header).
Host requirements: bash, python3, docker with the `apple-linux-build` image
(`scripts/build.sh` makes it; `mke2fs` runs in it), hfsutils (`hformat`,
`hmount`, `hcopy`, `hattrib`, `hls`, `hdel`, `hmkdir`, `hrename`,
`humount`; Homebrew or Debian package `hfsutils`). Written on macOS, nothing
in it is macOS-only (`cp -c` falls back to `cp`, `dd bs=1048576`).

1. **ext2 root** (in docker, `mke2fs -d`): the initramfs contents, plus
   `/etc/fstab`, `/etc/macbox/prefs` with `disk /dev/sda6`,
   `/etc/macbox/bootvol` (`/dev/sda3`), `/etc/boot-cmdline` (the command
   line below; rcS checks it), no `/etc/rootshell` unless `ROOTSHELL=1`, a static
   `/sbin/e2fsck` (`out/e2fsck/e2fsck`, built by `scripts/build.sh` from
   e2fsprogs 1.47.2, 1.2 MB, only on the disk, not in the initramfs) and
   `/etc/mtab` -> `/proc/mounts`.
2. **Linux Boot** HFS (`hformat`): Penguin (from the .hqx), `vmlinux`,
   `initrd.gz`.
3. **Penguin prefs without the GUI** (`scripts/penguin-setup.py`): Penguin
   finds its kernel through Alias Manager aliases (`alis` 128/129) in
   `System Folder:Preferences:Penguin Prefs`. The script reads the Linux
   Boot volume's catalog and writes version-2 alias records (volume name +
   creation date, parent dir ID, file ID, creation date, type/creator,
   absolute path) and the data-fork records: `Cmdl` (command line), `Rb01`
   bit 31 off (no ramdisk), `BDly` = 3 (boot delay in seconds; Penguin
   prints "Delaying boot 3 seconds... done").
4. **System 7.5.3 volume** (a copy): prefs installed, `tools/bootlinux`
   app copied to `Startup Items:Boot Linux`, `Shutdown Check` deleted,
   General Controls' shut-down warning turned off
   (`scripts/mac-shutdown-warning.py --off`), and Display Preferences set
   so the screen starts in 256 colours at SCREEN (default 640x480)
   (`scripts/mac-display-colors.py --colors --size 640x480`; without it
   macbox came up in 256 grays). The script keeps whatever `scrn` resource
   ID the file has (checked: the ID does not matter) and takes any WxH;
   640x480 and 800x600 were boot-tested (13 non-grey colours on the
   desktop, `scripts/count-colours.py`), 512x384 was not.
5. `scripts/hda-assemble.py`: DDM + map + driver from the template, then
   the three partitions.

The default command line is `root=PARTLABEL=Copland-<hex> rootfstype=ext2 ro rootwait
init=/init console=tty0 console=ttyS0 macbox` (the last `console=` is
/dev/console, so rcS messages go to the serial port; `ro` so `/init` can
check the root before it mounts it read-write).

**BlueSCSI**: copy `out/HD00_512.hda` to the SD card root (ID 0, LUN 0,
512-byte sectors). Keep the Mac's PRAM in 32-bit addressing on Quadras.

## Why a launcher and not an alias in Startup Items

The Mac boot volume is also macbox's disk, so whatever starts Penguin on
the real Mac also runs when System 7.5.3 starts inside macbox, where Penguin
must never run. macbox only has its own volume (sda6 since round 3, sda3
before); the Linux Boot volume exists only on
the real Mac.

- First try: a Finder alias to `Linux Boot:Penguin` in Startup Items. On
  the real Mac it works; inside macbox the Finder stops at "The alias "Boot
  Linux" could not be opened, because the disk "Linux Boot", which contains
  the original item, could not be found." (`out/rom/run3/shot-0255s.png`).
- The current `tools/bootlinux` launcher looks for a mounted Linux Boot
  volume with the same driver reference as the startup System Folder.
  The stock build adds the root label's unique suffix to the HFS name so
  Penguin's kernel and ramdisk aliases resolve on the selected disk even
  with multiple Copland images connected. The partition map name remains
  "Linux Boot". Legacy and custom launchers use the unsuffixed HFS name.
  Avoid attaching two legacy disks or identical clones at once. The
  [Startup Disk panel](desktop.md#startup-disk) selects the physical SCSI
  target. Without a matching volume the launcher quits silently.
  Errors are shown through the Notification
  Manager, e.g. "Boot Linux: could not start Penguin, error -108".
  `BootLinux.bin` is committed because the docker build has no Retro68;
  rebuild with `tools/bootlinux/build.sh`.

To boot Mac OS without Linux on the real Mac: hold Shift while the Finder
starts (skips Startup Items), or Cancel during Penguin's 3 s delay.

Linux never mounts the Mac volumes while macbox runs: macbox-start's
hfsclean + mount + `Shutdown Check` removal + umount happen on sda6 before
macbox starts. Penguin does not unmount the Mac volumes, so after every
real-Mac boot sda3 is marked dirty and has a `Shutdown Check`. Since round 3
Linux leaves sda3 alone: Mac OS checks the volume at the next real boot, and
make-hda.sh turned General Controls' shut-down warning off on it. Linux may
mount sda4 to install a new kernel (macbox never sees it).

## Root on disk

- `/init` is shared by both paths (`init=/init`); devtmpfs is mounted by
  the kernel (DEVTMPFS_MOUNT). `ro` on the command line; `/etc/fstab` has
  `/dev/root / ext2 rw,noatime`.
- **fsck**: when `/` is a block device mounted read-only, `/init` reads
  the root's ext2 superblock (`od`, 192 bytes): if it says the root was
  unmounted cleanly (state "valid" only, which the kernel clears on disk
  while the root is mounted read-write and sets again at a clean remount
  read-only, and adds "errors" to when it finds any), with no maximal
  mount count reached, no check interval, no journal and no recovery or
  orphan list pending, `/init` prints "init: DEV was unmounted cleanly;
  no e2fsck" and goes on: that is a root `e2fsck -p` would only call
  clean, and e2fsck, a 1.2 MB static program, took about 10 s of a IIcx's
  boot to say so. `COPLAND_INIT_FSCK=always` in init's environment (a
  word on the kernel command line) runs it anyway. Otherwise `/init` runs
  `/sbin/e2fsck -p` on the `root=` device, reboots (`reboot -f`) if e2fsck
  says it changed the mounted root (exit bit 2), prints a warning if it
  could not repair (exit >= 4), then `mount -o remount,rw,noatime /`. This
  needs `CONFIG_BLK_DEV_WRITE_MOUNTED=y` (allnoconfig leaves it off, and
  then the kernel refuses e2fsck's read-write open of the mounted device:
  "Device or resource busy while trying to open /dev/sda5").
- **Clean shutdown**: `/etc/inittab` runs `/etc/init.d/shutdown` first on
  reboot/poweroff: it stops macbox (TERM, 5 s, KILL), syncs and remounts
  `/` read-only ("shutdown: / is read-only (clean)"); before, macbox still
  had `/var/log/macbox.log` open for writing when `umount -a -r` ran, the
  read-only remount failed and every boot left the ext2 root dirty.
- `/etc/macbox/.basilisk_ii_xpram` (macbox keeps it next to the prefs
  file) now persists. Checked with two real-ROM boots of the same disk:
  boot 1 (`out/rf1`) wrote it (256 bytes, 22:26:24, md5 1391abaa...);
  boot 2 from boot 1's disk (`out/rf2`, `--hda out/rf1/disk-after-boot1.qcow2`)
  found the same file, time and md5 right after rcS, before macbox saved
  again. Boot 2 also showed the real-Mac second boot is clean: Mac OS
  started from the volume macbox had left dirty with no alert, and Linux
  said `EXT2-fs (sda5): warning: mounting unchecked fs`.
- `tools/overnight/test-init-fsck.sh` checks that superblock test against
  `e2fsck -n` on images changed with `tune2fs` and `debugfs`.
- After a power cut the next boot's `e2fsck -p` replays nothing (ext2 has
  no journal) but checks and repairs the root before it is written to;
  writes younger than the 30 s dirty-expire time are still lost.

## QEMU q800 with the real Quadra ROM

```
scripts/make-hda.sh
cp out/rom/pram-32bit.img out/pram.img            # or make one, below
scripts/qemu-rom-boot.py --hda out/HD00_512.hda --out out/rf1 --pram out/pram.img \
    --every 15 --total 900 --wait-for "rcS: done" --after 400 [--keep-overlay] [--at "+SECS:CMD"]
```

`qemu-system-m68k -M q800 -m 128 -bios images/quadra.rom -g 800x600x8`,
disk through a qcow2 overlay as `scsi-hd scsi-id=0`, PRAM as `-drive
if=mtd` (QEMU's VIA1 keeps the 256-byte PRAM there).

**PRAM**: with a zeroed PRAM the ROM initialises it with 24-bit
addressing (byte 0x8A = 0x40); Mac OS then has 8 MB and Penguin warns
"System in 24-bit addressing mode" and waits for OK
(`out/rom/run1/final.png`). Boot once with `--pram FILE` (the ROM writes
its defaults), set byte 0x8A to 0x45 (32-bit), keep the file:
`printf '\x45' | dd of=FILE bs=1 seek=138 conv=notrunc`. Or pass
`--pram32` with `--pram FILE`: a missing FILE is created from an embedded
256-byte image (the ROM's defaults with 0x8A = 0x45, identical to the
`pram-32bit.img` used before), and an existing one gets 0x8A = 0x45.

Result (`out/rom/run4/`, montage `out/rom/run4/montage.png`): Mac OS 7.5.3
"Starting up" at 15 s, Penguin console "Using 'System 7
World:System Folder:Preferences:Penguin Prefs' settings ... Logical ->
physical 0x00000000 -> 0x00000000 : 0x08000000 ... Kernel format: ELF ...
Booting Linux" at 45 s, Linux kernel log at 60 s (`Detected Macintosh model:
35`, `macfb: mode is 640x480x8` - Mac OS ran the DAFB at 640x480 in 256
colours, which Penguin passes on), `VFS: Mounted root (ext2 filesystem) on
device 8:5`, rcS done at 62 s, macbox "Welcome to Macintosh" at 75 s,
Finder desktop with no alert at ~315 s (`shot-0315s.png`); 0 SCSI aborts.
Final image (`out/rf1/`): rcS done at 51 s, Finder desktop by 150 s, still
up and idle at 450 s (0 aborts, 92 MB free). Boot times vary with host load
(rcS done at 23-100 s over ten runs).

### Intermittent freeze on later boots (fixed)

Before round 2, booting the disk a second time froze Linux in 3 of 6 runs
(rf2, rf3, rf7): no serial echo, CPU at IPL 7 in `__hrtimer_run_queues` /
`ktime_get` / `mac_read_clk` for minutes. Cause: the VIA1 clocksource could
step backwards, and the timekeeping core turns a backwards step into a jump
of 2^32 VIA cycles (+5482.7 s) (docs/known-issues.md, "Mac Ticks stall").
patches/kernel/0002 keeps `mac_read_clk` monotonic.

With 0002 (round-2 integration, `scripts/qemu-rom-boot.py --pram32`, 5 to 7
QEMUs in parallel on a 10-core host; `out/rom/`):

| runs | disk | result |
|---|---|---|
| r1-r5 | first boot, .hda before the fsck fix | 5/5 Finder, macbox alive at +420 s, `glitches 0`, `shutdown: / is read-only (clean)` |
| r6-r10 | first boot, final .hda | 5/5: `aux68root: clean`, Finder in 256 colours, alive at +420 s, `glitches 0`, clean shutdown |
| s6-s10 | second boot of r6-r10's disks | 5/5: `aux68root: clean` (no "mounting unchecked fs"), Finder, alive, clean shutdown |
| d1 -> d2 | d1 killed at 332 s without shutdown; d2 boots its disk | d2: "was not cleanly unmounted, check forced", `***** REBOOT SYSTEM *****`, `/init` reboots, Mac OS -> Penguin -> Linux again, `clean`, Finder, clean shutdown |

18 Linux boots through the real ROM and Penguin, 0 freezes, 0 SCSI
aborts. The watchdog kicked the tick thread once in r9 and once in s7
(heartbeat still for > 500 ms under that load); Mac Ticks were 85% of the
tick thread's heartbeat (r6-r10: 20789-21570 Ticks for ~24600 heartbeats).

### QEMU ESP stalls on requests over 128 KiB

With the root on disk the page cache reads ahead in up to 4 MB requests
(`max_sectors_kb` 4096, `read_ahead_kb` 8192). On QEMU 11.1.2 q800 a SCSI
READ larger than 128 KiB stalls in the ESP's pseudo-DMA and Linux aborts and
resets the bus every 30 s (`scsi host0: Aborting command ... Gross error
sreg[c1] ... Power-on or device reset occurred`); macbox never reaches the
desktop. Same with `qemu -kernel` and with Penguin (not tried with the
old kernel config). Bisected with `cat /etc/macbox/ROM`: `max_sectors_kb` 64 and 128
work, 256 and the default hang (`out/kd/ms128`, `out/kd/ms256`); a QEMU
trace shows the hung request as `READ(10) lba 503028 count 506` (259072
bytes). 128 KiB is QEMU's scsi-disk buffer size (SCSI_DMA_BUF_SIZE), so this
is most likely a QEMU ESP/PDMA bug at the buffer refill. Workaround in
`/init`: `max_sectors_kb` = 128 for every sd disk before anything else runs.
Real hardware should not care (the 53C96 moves at most 64 KiB per DMA
anyway); keep the line until it is checked there.

## Kernel memory cuts (config/kernel.fragment)

`BASE_SMALL=y`, `SLUB_TINY=y`, `KALLSYMS=n`, `INET_TABLE_PERTURB_ORDER=10`
(was 16: a 256 KB table; 10 = 4 KB. The table is the CVE-2022-32296 fix,
which makes TCP source ports hard to use for tracking a host; 8 was cut
too far, see the comment in config/kernel.fragment). `LOG_BUF_SHIFT=14` and `M68KFPU_EMU=y` were
already set. Not applied: `INIT_STACK_NONE` (saves 34 KB; it hides
uninitialised-stack bugs, keep the zeroing), `NET_RX_BUSY_POLL=n` (not
user-selectable).

| kernel | text | data | bss | stripped ELF |
|---|---|---|---|---|
| main (before) | 2712466 | 823212 | 82948 | 3545140 |
| this branch | 2700224 | 467724 | 83556 | 3175788 |

Oopses now print raw addresses; symbolise them with the vmlinux of the
kernel that crashed.

### Oopses on the screen and kernel build IDs

An oops or a panic while the desktop holds the console in graphics mode
used to leave a frozen picture. `patches/kernel/0201` puts the console
back into text mode at the first message of an oops or a panic, so the
report shows on the Mac's screen (`vt.oops_to_text=0` turns this off).
After an oops the kernel survives, the desktop may draw over the text
again.

Every kernel build has an ID, made from the patch set, the config
fragment and the profile (`p` portable, `q` quadra, then 8 hex digits).
It appears as `#ID` in `uname -v`, `/proc/version`, the rcS banner
(`Copland OS - booted on m68k, kernel 6.18.68 #p1a2b3c4d`) and a
`Kernel 6.18.68 #ID` line in every oops and panic report (0201), so a
photo of a crash names its kernel. `scripts/build-in-container.sh` keeps each kernel's
`vmlinux.gz`, `System.map.gz` and `kernel.config` in `out/kernels/ID/`
and writes the latest ID to `out/kernel.id`. To decode a tester's oops:

```
gzip -dc out/kernels/ID/System.map.gz | sort > /tmp/map
# the PC and the stack addresses: the nearest symbol below each one
```

An unchanged kernel keeps its ID and is not relinked.

### Free memory at 10 MB (QEMU q800 `-m 10`, `qemu-test.py --ram 10`)

| build | result |
|---|---|
| old kernel + initramfs | **panic**: OOM while unpacking the 3.2 MB initramfs (`Memory: 3012K/10240K available`) |
| new kernel + initramfs | **panic**: same (`3448K/10240K available`) |
| old kernel, root on disk | `Memory: 6140K/10240K`; shell: MemTotal 6552 kB, MemFree 404 kB, MemAvailable 1480 kB |
| new kernel, root on disk | `Memory: 6540K/10240K`; shell: MemTotal 6912 kB, MemFree 2180 kB, MemAvailable 3164 kB |

(after rcS, DHCP client running, no macbox; logs `out/mem-*.log`). On the
8 MB SE/30 (Snow, root on disk, `coherent_pool=32K`) rcS reports "RAM:
4992 KB total, 968 KB free" (docs/se30-boot.md had 4632 KB total, 356 KB
free with the old kernel).

### macbox at 10 MB: does not fit yet

- With the prefs' `ramsize 32`, macbox's threads could not even start:
  every thread reserves RLIMIT_STACK (8 MB) of address space and a 6.9 MB
  machine refuses ("macbox: tick thread: Cannot allocate memory").
  S50macbox now runs macbox with `ulimit -s 512` and gives the Mac at most
  half of Linux's RAM, at least 4 MB ("macbox: 6 MB RAM, Mac gets 4 MB").
- Mac RAM 5 MB: OOM-killed at 338 s. 4 MB: reached "Welcome to Macintosh"
  but thrashed (serial shell unresponsive) in one run
  (`out/mem/mb10-rs4/shot-480s.png`) and was OOM-killed at 362 s
  (anon-rss 3132 kB) in another (`out/mem/final-10mb`). System 7.5.3 itself
  needs 4 MB, so a 10 MB machine needs Linux's own use cut further (or
  swap on disk, or a lighter System 7.1 for the LC II).

## SE/30, IIcx, LC II

Tested on Snow's SE/30 (8 MB, `scripts/snow/run-snow.py`, the patched
snowdrive from docs/se30-boot.md) with a variant of the disk:

```
MAC_MINIMAL=1 CMDLINE="root=/dev/sda5 rootfstype=ext2 rw rootwait init=/init console=ttyS0 coherent_pool=32K" \
  scripts/make-hda.sh out/se30/HD00_se30.hda
scripts/snow/run-snow.py --disk out/se30/HD00_se30.hda --ram-mb 8 --total-ms 300000 --every-ms 15000 \
  --return-at 30000,36000,42000,48000,54000,60000,66000,72000,80000 --outdir out/se30/run3
```

(That run predates the fsck in `/init`; with `rw` in CMDLINE `/init` skips
the check. Use `ro` to get it; e2fsck on 8 MB was not tried.)

- With the full System Folder, 7.5.3 in 24-bit mode leaves less than
  Penguin's 2 MB minimum partition: "Boot Linux: could not start Penguin,
  error -108" (memFullErr; `out/se30/run2/shot-0030000.png`).
- `MAC_MINIMAL=1` renames Extensions and Control Panels to "... (Disabled)"
  (what Extensions Manager does): Penguin starts, warns about 24-bit mode
  (Return), reads the generated prefs, maps 0 -> 0 : 8 MB, "Delaying boot 3
  seconds... done", and Linux boots: `Macintosh SE/30`, `sda: [mac] sda1
  sda2 sda3 sda4 sda5`, `VFS: Mounted root (ext2 filesystem) on device
  8:5`, rcS, shell (`out/se30/run3/serial-a.log`, 60-90 s emulated).
  macbox is not started there (no `macbox` on the command line): it needs a
  32-bit-clean machine and more memory.

Path for the minimum-spec machines (not tested on hardware):

- **24/32-bit**: the SE/30 and IIcx ROMs are 32-bit dirty, so Mac OS runs
  24-bit (8 MB usable) unless MODE32 7.5 is installed; with more than 8 MB
  in 24-bit mode Penguin hands Linux a bad memory map (docs/se30-boot.md:
  panic with 16 MB). So: 8 MB without MODE32, or MODE32 for more. The LC II
  ROM is 32-bit clean but the machine has 10 MB max.
- **Memory**: with 8-10 MB, `MAC_MINIMAL=1` (or a leaner System Folder) so
  Penguin's 2 MB partition fits, root on disk (an initramfs cannot even
  unpack), `coherent_pool=32K`. macbox does not fit at 10 MB yet (above).
- **IIcx video**: the IIcx has no built-in video; Penguin passes the NuBus
  card's framebuffer (base, row bytes, depth) and macfb uses it. In Snow
  the IIcx needs a card ROM (`--vrom`, Macintosh Display Card 8-24 341-0868
  or Toby), which is not in ~/repo, so the IIcx was not run.
- **LC II**: 68030 without FPU: the kernel has M68KFPU_EMU; macbox's
  prefs say `fpu true`, so Mac FPU code would trap into the kernel
  emulator (slow, untested). Egret ADB (ADB_CUDA covers Egret) and V8
  video (macfb) are in the kernel config; untested.
- **Quadra 610** (the priority): same ROM family as QEMU's q800 (F1ACAD13
  covers 610/650/800), DAFB video, 53C96 SCSI, SONIC. If it is a 68LC040,
  the same FPU caveat as the LC II applies. Set Monitors to 256 colours
  once (stored in the Mac's PRAM): Penguin hands Linux the current depth and
  macfb cannot change it. Keep 32-bit addressing on (Memory control panel).

## Files

| file | what |
|---|---|
| `scripts/make-hda.sh` | builds the .hda |
| `scripts/hda-assemble.py` | partition map + driver from a template, partitions in order |
| `scripts/penguin-setup.py` | Penguin prefs with generated aliases (and optionally a Finder alias file) |
| `tools/bootlinux/` | Startup Items launcher (source, Retro68 build script, built MacBinary) |
| `scripts/qemu-rom-boot.py` | QEMU q800 boot from a disk with the real ROM: screenshots, serial log, PRAM file, serial commands; extra disks with `--blank-id ID[:MB]` (blank) and `--disk ID:IMAGE` (prepared image through an overlay) |
| `scripts/qemu-test.py --initrd none` | `-kernel` boot without an initramfs (root on `--disk`) |

## Known gaps

- Not run on real hardware (Quadra 610, IIcx, LC II).
- ext2 has no journal: after a power cut `e2fsck -p` checks the whole
  root (64 MB: seconds) and `/init` reboots once if it changed anything.
- macbox at 10 MB is OOM-killed (above).
- The SCSI 128 KiB cap is a workaround for an emulator bug; not reported
  upstream yet.
- `make-hda.sh` takes the Apple driver from a local image
  (~/repo/macemu/MacOS81.hda, Apple_Driver43 "Macintosh", 9392 bytes);
  any bootable Apple-partitioned image works as TEMPLATE.

## Starting Mac OS on demand

For a desktop HDA built with the default command line, set
`MAC_ON_DEMAND=1` alongside `APPSET=finder` or `APPBASE`. Finder starts
without a hidden Mac. Choose Bluebox in the Apple menu to start the shared
Mac when needed. The image also turns off automatic SimpleText preparation
for the bundled mac account unless a preference already exists. Use
Snapshots to prepare a profile now or enable its idle preparation.
The first launch of an uncached profile still takes a full Mac boot.
This build also skips the installer warm-up helper and disables desktop
animation effects. A shared Mac on a disk desktop stops after two
crashes in ten minutes by default. Launch Mac OS again from the menu
to retry. Check `/var/log/macbox/` for the reports.

## Additional disks and data CDs

On a trusted hardware desktop boot, S48volumes scans additional SCSI disks
and inserted data CDs before Finder starts. See
`/var/log/scsi-volumes.log` for target IDs, device nodes and mount errors. It skips the disk containing
the Linux root. Supported filesystems are HFS, HFS+ and ISO 9660 with
Joliet. Mounts under `/Volumes/SCSI` are read-only, nodev, nosuid and
noexec. HFS CDs use a read-only loop device for 512-byte block access.
Duplicate names get a device suffix. This is a startup scan. Insert the
disc before booting. Audio CDs, mounting discs inserted later and writing
to external disks are outside this scan. Browsing files does not establish
that classic resource forks can be copied or that applications can run
from these volumes.
