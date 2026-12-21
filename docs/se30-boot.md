# Booting the kernel on an emulated SE/30 (Snow)

Status 2026-12-16. Minimum-spec target: Mac SE/30 (68030 + 68882, 1-bit
512x342 built-in video, NCR 5380 SCSI, Mac II-style VIAs and ADB, Z8530 SCC).
The IIcx is the same logic board family (same 256K ROM, 97221136) with the
video on a NuBus card.

## How it boots

Real 68k Macs boot Linux with **Penguin 19**, a Mac OS application that reads
the kernel (ELF) and an optional initrd from a Mac volume, builds the
bootinfo (machine type, memory chunks, video base/row bytes/depth, command
line), turns Mac OS off and jumps to the kernel. EMILE (boot blocks, no Mac
OS) is the other option; not tried yet.

Pieces in this repo:

| file | what |
|---|---|
| `scripts/snow/penguin/Penguin-19.hqx` | Penguin 19 (Debian woody `disks-m68k/current/mac`, identical on archive.debian.org and people.debian.org/~cts; sha256 b2327fa6...). Source: Debian `penguin` 19-3. |
| `scripts/snow/penguin/Penguin-Prefs.macbin` | Penguin settings saved through its GUI on the 7.0.1 disk: kernel `:Linux:vmlinux`, ramdisk `:Linux:initrd.gz`, "Auto Boot" on. |
| `scripts/snow/penguin/Penguin-Prefs-753.macbin` | the same for a System 7.5.3 disk made by `wrap-hfs.py` from `~/repo/retro-writer/System 7.dsk` |
| `scripts/snow/make-boot-disk.sh` | clones a System 7 device image, adds `:Linux:` (Penguin, vmlinux, initrd.gz), installs the prefs (command line rewritten) and puts Penguin in Startup Items |
| `scripts/snow/penguin-prefs.py` | show/edit the prefs: `--cmdline`, `--no-ramdisk` |
| `scripts/snow/make-rootfs-disk.sh` | the initramfs contents as a raw ext2 disk image (second SCSI disk, `root=/dev/sdb`) |
| `scripts/snow/wrap-hfs.py` | bare HFS volume (.dsk) -> bootable SCSI device image (map + driver from a template) |
| `scripts/snow/run-snow.py` | boots a disk headlessly in snowdrive: screenshots every N emulated ms, both SCC ports logged (ttyS0 = channel A), Return presses at given times, register/history dump at the end |
| `scripts/snow/snowcmd.py` | send FIFO commands to a running snowdrive and wait for the acks (GUI driving) |
| `tools/snowdrive/` | copy of retro-writer's headless Snow driver, extended: `--serial a|b:PORT` (SCC to TCP), `--pram FILE`, `wait` counted in the model's own clock |
| `tools/snowdrive/build-linux.sh` | builds snowdrive against Snow v1.5.0 **plus the patches Linux needs** (below) -> `tools/snowdrive/target/linux/target/release/snowdrive`; run-snow.py uses it when present |

Penguin's prefs hold Alias Manager aliases to the kernel and initrd. They
resolve on any disk made by `make-boot-disk.sh` from the same base image
(same volume name and creation date, same folder IDs), so the saved prefs
are reusable; a different base image needs the prefs made again by hand
(about ten snowcmd steps, recipe below) or `PREFS=none` and clicking.

### Quick start

```
tools/snowdrive/build-linux.sh                     # once, ~15 min
scripts/snow/make-rootfs-disk.sh images/se30/rootfs.img 24
NO_RAMDISK=1 CMDLINE="console=ttyS0,38400 console=tty0 root=/dev/sdb rootfstype=ext2 rootwait init=/init" \
  scripts/snow/make-boot-disk.sh images/se30/se30-diskroot.hda
scripts/snow/run-snow.py --disk images/se30/se30-diskroot.hda --scsi 1:images/se30/rootfs.img \
  --ram-mb 8 --total-ms 240000 --every-ms 30000 \
  --return-at 22000,26000,30000,34000,38000,42000 --outdir images/se30/run-8mb
```

The Return presses answer Penguin's "System in 24-bit addressing mode"
warning (and, on 7.5, the "not shut down properly" notice). The serial
console is in `OUTDIR/serial-a.log`; screenshots `OUTDIR/shot-*.png`.

### Interactive Linux desktop

Build the patched snowdrive as above. Use Python 3 with Tk and a System 7.0.1
boot disk. The viewer runs writable temporary copies of both images.
Closing the window discards the session.

```sh
DESK_DOUBLE_CLICK_MS=2500 scripts/snow/make-rootfs-disk.sh images/se30/desktop.img 96
NO_RAMDISK=1 CMDLINE="console=ttyS0,38400 logo.nologo vt.global_cursor_default=0 root=/dev/sdb rootfstype=ext2 rootwait init=/init desktop" \
  scripts/snow/make-boot-disk.sh images/se30/desktop.hda
python3 scripts/snow/live.py --disk images/se30/desktop.hda --root images/se30/desktop.img
```

The patched Snow CPU reads only the bytes covered by a BFEXTU field.
This matters when Linux takes an interrupt with its vector in the last
word of RAM. A four-byte read there could fault at 0x00800000.

The viewer uses hardware ADB motion and reads changed monochrome frames
from snowdrive. Press F6 to realign the pointer if you moved it during boot.
The guest runs uncapped. Adjust the double-click interval in guest milliseconds
for host speed when building the root image. The example allows roughly half
a second on a host running at five times real time. Without the override
Finder uses 500 ms and window shading uses 450 ms.

## Result: shell on an 8 MB SE/30

With the patched snowdrive and the root filesystem on a second SCSI disk,
Linux 6.18.68 boots to a BusyBox shell on an emulated **8 MB SE/30**
(System 7.0.1 + Penguin 19 as the loader), on both the built-in screen
(tty1, typed at through the emulated ADB keyboard) and the serial port:

```
[   17.290000] VFS: Mounted root (ext2 filesystem) readonly on device 8:16.
[   17.420000] Run /init as init process
  Copland OS - booted on m68k, kernel 6.18.68
  Model:          Macintosh SE/30
  System Memory:  8192K
  RAM: 4632 KB total, 356 KB free
~ # free; cat /proc/cpuinfo | head -8; uname -a
              total        used        free      shared  buff/cache   available
Mem:           4632        2740         420           0        1472         852
CPU:            68030
MMU:            68030
FPU:            68882
Clocking:       12.2MHz
BogoMips:       3.07
Linux aux68 6.18.68 #5 Wed Dec 16 16:43:20 UTC 2026 m68k GNU/Linux
```

(Screenshots: `images/se30/run-8mb/shot-0150000.png`, `shot-0210000.png`.)
Emulated time: Mac OS + Penguin ~45 s, kernel to `/init` 17 s.

## What happens, step by step (8 MB SE/30, System 7.0.1, 24-bit mode)

1. System 7.0.1 boots in ~20 s emulated, Penguin starts from Startup Items,
   warns about 24-bit mode (Return), reads its prefs ("Using 'OpenRetroSCSI
   7.0.1:System Folder 7.0.1:Preferences:Penguin Prefs' settings"), prints
   the memory map (`0x00000000 -> 0x00000000 : 0x00800000`) and boots.
2. head.S prints `ABCFGHIJK` on serial (MMU on, caches on), then the kernel:
   `Detected Macintosh model: 9` / `Apple Macintosh SE/30`, memory node
   0-8 MB, VIA1 clocksource, `Calibrating delay loop... 3.07 BogoMIPS`.
3. Drivers that work on the SE/30 without any config change:
   - **macfb**: `framebuffer at 0xfe008040 ... mode is 512x342x1,
     linelength=64`, fbcon 64x42 (screenshots show the boot log on the
     built-in screen).
   - **pmac_zilog**: `scc.0: ttyS0 at MMIO 0x50f04002 (irq = 4)` - the
     console on the modem port works (captured over snowdrive's TCP bridge).
   - **ADB (via-macii)**: `Detected ADB keyboard, type ANSI`, ADB mouse.
   - **mac_scsi (NCR5380)**: `scsi host0: Macintosh NCR5380 SCSI, irq 19,
     base 0x50010000 ... flags { DMA_FIXUP }`; with the Snow patches the
     disks are found (`SNOW VIRTUAL HDD`), `sda: [mac] sda1 sda2 sda3 sda4`
     (Mac partition map parsed), and ext2 root on `/dev/sdb` mounts.
4. **With the initramfs as initrd, 8 MB is not enough**: the kernel
   (2.5 MB code + 0.9 MB data) plus the initrd leave `Memory: 2932K/8192K
   available ... 4960K reserved`; unpacking the initramfs then runs out of
   memory (`kworker/u4:0 invoked oom-killer` in `unpack_to_rootfs`,
   `DMA free:188kB ... managed:3232kB`). With the newer 2.9 MB initramfs
   (5.5 MB unpacked, macbox ROM included) it cannot fit at all.
   Booting with `root=/dev/sdb` and no initrd leaves `4220K/8192K
   available`.

## Bugs found and fixed (in Snow, patches in tools/snowdrive/patches)

1. **No SCSI disks under Linux** (`Waiting for root device /dev/sdb...`
   forever, no `scsi 0:0:0:0` lines). Linux's NCR5380 driver always selects
   with ATN and sends an IDENTIFY message; Snow's 5380 target went from
   SELECTION straight to COMMAND, so `NCR5380_transfer_pio(PHASE_MSGOUT)`
   saw a phase mismatch and the command failed silently ("IDENTIFY message
   transfer failed" is a dsprintk). Fix: MESSAGE OUT phase after selection
   with ATN (`snow_core-scsi-msgout.patch`). Mac OS selects without ATN and
   is unaffected.
2. **Every disk appeared 7 times** (sda..sdg all the 500 MB disk, LUNs 0-6):
   Snow ignored the LUN. Same patch: IDENTIFY's LUN is kept; INQUIRY to
   LUN != 0 returns peripheral qualifier 3 (no device). Linux-side
   workaround if needed on other emulators: `scsi_mod.max_luns=1`.
3. **`unexpected bus error (0x101,0x3)` in an endless loop as soon as
   /init runs** (first copy-on-write write from user space). Linux's 030
   bus-error handler does `ptestr` on the faulting address and expects the
   MMUSR W bit for a write-protected (COW) page; Snow only reported WP when
   PTEST was a PTESTW. Fix in `snow_core-pmmu-linux.patch`: PTEST sets W
   (and M) from the walk regardless of R/W, as the 68030 does.
4. **Linux runs ~10x slower than Mac OS in Snow**: every PFLUSH cleared the
   whole ATC, a 2^20-entry table with 4K pages (~20 MB memset), and Linux
   flushes on every page fault and context switch. Same patch: PFLUSH
   clears only the entries filled since the last flush.

## More than 8 MB

Snow's SE/30 takes 1, 2, 4, 8, 16, 32 or 128 MB. Mac OS on an SE/30 is in
24-bit mode unless MODE32 is installed (the ROM is not 32-bit clean;
System 7.5.3 alone does not change that: with PRAM byte 0x8A = 0x05 it still
boots 24-bit and About This Macintosh shows 16,384K total with "System
Software 9,871K", i.e. the memory above 8 MB unusable).

**16 MB in 24-bit mode: the kernel panics before any console** (only
`ABCFGHIJK`). From a snowdrive dump: `vpanic` from `free_area_init`,
format string "Failed to allocate %ld bytes for node %d memory map" with
0x2331000 bytes - Penguin's 24-bit MMU walk reports the NuBus slot mappings
(`0x00900000 -> 0xF9000000` ... `0x00F00000 -> 0x50F00000`) and Linux gets a
memory chunk far above RAM, so node 0 spans ~4.4 GB. Ways round it, not yet
tried: MODE32 7.5 (free from Apple/Connectix, not found as a plain download
yet - discmaster blocks scripted downloads), or EMILE, or a Penguin
"Use old RAM detection" setting.

### 16 MB with mac_ram= (2026-12-21)

`patches/kernel/0091` drops memory chunks at or above 0x40000000 and adds
`mac_ram=SIZE` for the bank at physical 0. With it a 16 MB SE/30 in
24-bit mode boots to the desktop with `Memory: 12020K/16384K available`.
Penguin remains a limit: its bootinfo struct holds four memory chunks and
the 24-bit MMU walk gives nine at 16 MB (18 at 32 MB), so the extra
chunks overwrite the command line, which reaches the kernel empty
(Penguin's Boot_Info debug output shows `BI_COMMAND_LINE =` and a chunk
with address 0x12 and size 0). At 128 MB Penguin stops with "Too many
memory ranges". The test kernel therefore carried the line itself
(`KERNEL_EXTRA` fragment with `CONFIG_BOOTPARAM_STRING="root=/dev/sda5
... desktop mac_ram=16M"`), and `make-hda.sh` got `RECORDED_CMDLINE` set
to the same line so rcS trusts it (`CMDLINE_EXTRA` appends words to the
default line when Penguin's line does survive).

The desktop on 16 MB runs the native Finder, Terminal, Clock, Mission
Control and a MacBox Mac (System 7.5.3, Quadra ROM, `--ramsize 4` after
the supervisor's cut). Speedometer 4.02 (Quadra 605 = 1.0), one run each:

| Run | CPU | Graphics | Disk | Math | PR |
|---|---:|---:|---:|---:|---:|
| Snow SE/30, System 7.0.1 native, 8 MB | 0.284 | 0.183 | 4.258 | 0.897 | 0.312 |
| Speedometer's own "Mac SE/30" record | 0.27 | 0.25 | 0.57 | 0.97 | 0.31 |
| Speedometer's own "Mac Classic" record | 0.06 | 0.04 | 0.47 | 0.14 | 0.07 |
| MacBox on Snow SE/30, 16 MB | 0.019 | 0.009 | 0.160 | 0.198 | 0.018 |

Clock and Terminal stayed open in other Spaces during the MacBox run.
These are emulated-clock figures from Snow, not a real SE/30.

Clicks in `--se30-live` sessions need
`tools/snowdrive/patches/snow_core-adb-mouse-button2.patch`: Snow left
bit 7 of ADB mouse register 0 clear, and Linux's adbhid reports that as
the middle button held down, so the desktop ignored every click.

## IIcx

Snow needs a video card ROM for the IIcx (`--vrom`: Macintosh Display Card
8-24, 341-0868, or Toby 342-0008 with `--toby`); none is in ~/repo. The
IIcx uses the same 256K ROM as the SE/30 (`se30rom.rom`, checksum
97221136 covers IIx/IIcx/SE30), the same SCSI/ADB/SCC/VIA, so once a card ROM
is available `run-snow.py --model iicx --vrom CARD.ROM` should behave the
same; macfb then gets the card's framebuffer from Penguin's bootinfo.

## Emulation speed

snowdrive at `--speed uncapped` runs the SE/30 (15.67 MHz) at roughly 0.1-0.4x
real time on this Mac when it is loaded with other emulators (load average
>100 during these runs). The ATC fix above is the biggest Linux-specific
win. fbcon on the 1-bit screen redraws the whole screen per scrolled line,
so `console=tty0` costs a lot of emulated time; for log capture use
`console=ttyS0` alone.

## Proposed config/kernel.fragment changes (for 8 MB machines)

Not applied (the fragment belongs to the main build):

```
# INET_TABLE_PERTURB_ORDER=16 allocates 256 KB at boot ("Table-perturb hash
# table entries: 65536"). Applied later as 10 (4 KB), not 8: the table is
# the CVE-2022-32296 source-port anti-tracking fix (config/kernel.fragment).
CONFIG_INET_TABLE_PERTURB_ORDER=10
CONFIG_BASE_SMALL=y          # smaller hash tables / log buffer
CONFIG_LOG_BUF_SHIFT=14
CONFIG_SLUB_TINY=y
CONFIG_KALLSYMS=n            # ~250 KB of rodata; keep a System.map instead
CONFIG_NET_RX_BUSY_POLL=n
CONFIG_INIT_STACK_ALL_ZERO=n # CONFIG_INIT_STACK_NONE=y: no per-call zeroing
CONFIG_BPF=n
# SE/30 + IIcx kernel doesn't need the Quadra/LC/IIfx-only drivers:
# SCSI_MAC_ESP, MACSONIC, MACMACE, ADB_IOP, ADB_CUDA, FB_VALKYRIE, M68KFPU_EMU,
# M68040 (a separate 030-only kernel image for the 8 MB machines).
```

and on the command line for 8 MB: `coherent_pool=32K` (the two 128 KiB DMA
atomic pools preallocated at boot are mostly unused on these machines).
Tested: `DMA: preallocated 32 KiB ... pool` and MemAvailable at the shell
went from 852 kB to 1052 kB (`images/se30/run-8mb-lean/shot-0150000.png`).
The rootfs for 8 MB machines should live on disk (ext2 partition, or a
loop file on the HFS volume) rather than in an initramfs.

## Making Penguin prefs for another base image

```
PREFS=none BASE_HDA=base.hda scripts/snow/make-boot-disk.sh setup.hda
mkfifo D/cmd.fifo; tools/snowdrive/target/linux/target/release/snowdrive --model se30 \
  --rom ~/repo/retro-writer/emulation/se30rom.rom --vrom ~/repo/retro-writer/emulation/se30vrom.uk6 \
  --ram-mb 8 --scsi 0:setup.hda --speed uncapped --fifo D/cmd.fifo --ack D/ack.log &
S=scripts/snow/snowcmd.py
$S D 'wait 45000' 'shot D/1.png'          # Finder up; open the disk and :Linux:, double-click Penguin-19
$S D 'key 36' 'wait 5000'                 # 24-bit warning
$S D 'key 17 cmd' 'wait 3000'             # cmd-T Settings (Options tab)
$S D 'click 300 155' 'type console=ttyS0,38400 console=tty0' 'click 50 184'   # command line, Auto Boot
$S D 'click 90 50' 'click 48 103' 'wait 3000' 'click 375 200'   # Kernel tab, Ram Disk -> initrd.gz, Open
$S D 'click 440 315' 'key 2 cmd' 'wait 5000'                   # OK, cmd-D Save Settings As Default
```

then copy `:System Folder:Preferences:Penguin Prefs` out with
`hcopy -m` (run hfsutils with a private HOME: other sessions share
~/.hcwd). Coordinates are for the 512x342 screen. The System 7.5.3 base is
`wrap-hfs.py "~/repo/retro-writer/System 7.dsk" sys75-base.hda`, prefs in
`scripts/snow/penguin/Penguin-Prefs-753.macbin`
(`BASE_HDA=sys75-base.hda PREFS=scripts/snow/penguin/Penguin-Prefs-753.macbin`).

## Notes

- snowdrive's `--pram FILE` keeps PRAM between runs (256 bytes, Snow's
  mmap'd format). Byte 0x8A |= 0x05 requests 32-bit addressing.
- Snow writes through an mmap of the whole disk image, so each booted
  `cp -c` clone ends up as a full 500 MB copy on APFS. Delete run disks.
- `run-snow.py --at MS:COMMAND` runs any snowdrive command at an emulated
  time (`type ...`, `key 36`, `click X Y`); `--dump-at-end` writes the CPU
  registers + last 10,000 instructions (symbolise against `nm vmlinux`).
