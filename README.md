# Copland OS

An A/UX-style OS for 68k Macs: a current Linux kernel underneath, with classic
Mac OS (System 7) running natively on the 68k CPU in one or more sandboxed
"macbox" processes. The desktop boot option runs a [Linux Finder](docs/desktop.md#linux-finder)
alongside the original Mac Finder. Linux
provides memory protection between boxes, restart on crash, real networking
(TCP/IP, TLS proxy, SSH, file sharing) and drivers.

The [PowerPC development build](docs/powerpc.md) boots the same Linux
desktop on QEMU's mac99 G4. The intended physical target is the 800 MHz
Power Mac G4 Quicksilver. MacBox is currently 68k-only.

**68k target hardware: the SE/30, the Mac II series and the Quadras** (a 68030
or 68040 with an MMU; the LC II is optional). See
[docs/hardware-support.md](docs/hardware-support.md). Primary dev target:
Quadra 800 (QEMU `q800`). Snow emulates the SE/30 and IIcx with a PMMU, for
testing at the minimum spec.

See [Linux applications and the local repository](docs/linux-apps.md) to
use nano and tree, install Git, Python 3 or Lua, and check the status of APT.

## Installing classic Mac OS (planned)

Copland OS will ship without Apple's system software. On first setup, the
user will choose one of three sources for the Mac OS installation in macbox.

- **Download System 7.5.3 from Apple.** With the user's approval, fetch all
  19 parts of the US English installer directly from Apple over HTTPS.
  Verify each part against a known checksum, reassemble the installer image
  and launch Apple's installer. If the download fails, offer a retry or
  either offline option.
- **Insert an installation CD.** Use the user's own compatible Mac OS CD,
  such as Mac OS 7.6. Compatibility with 7.6 still needs testing.
- **Insert installation floppies.** Start with the first disk of a compatible
  set and prompt for each subsequent disk by name.

All three paths should install to a new local Mac disk image and leave the
source media untouched. Before release, review Apple's licence terms and
test each installation path.

The current [BlueSCSI boot process](docs/disk-boot.md) already needs a Mac OS
volume to start Penguin and load Linux. Setup on a blank disk will therefore
need a separate way to start the installer before the first Linux boot.

The design for that is [docs/installer.md](docs/installer.md): a System 7
application that the user runs under their own Mac OS. Its first stage exists
(`tools/installer`): it checks the Macintosh, saves the ROM where MacBox can
use it and lists the SCSI disks Copland could be installed on. It installs
nothing yet.

## Test hardware

| machine | CPU / FPU | RAM max | video | network | soft power | emulator stand-in | what it tests |
|---|---|---|---|---|---|---|---|
| Quadra 610 | 68040 25 MHz (check: LC040 = no FPU) | 68 MB | DAFB onboard | SONIC onboard (AAUI) | check | QEMU `q800` (same DAFB/SONIC/ESP family) | primary dev box |
| IIcx | 68030 16 MHz + 68882 | 128 MB | NuBus card | NuBus card or BlueSCSI DaynaPORT | yes (ADB power key) | Snow `MacIIcx` | minimum-spec 030, NuBus, 5380 SCSI, 32-bit-dirty ROM |
| LC II | 68030 16 MHz, **no FPU**, 16-bit bus | **10 MB** | V8 onboard | LC PDS card or BlueSCSI DaynaPORT | no (rocker) | MAME `maclc2` | optional (may be dropped): 10 MB, FPU emulation, Egret ADB |

Real-hardware loop: serial console (SCC, `console=ttyS0`) to the dev Mac, then
SSH and `kexec` once networking works. Power control: ADB pin 2 to ground is the
power key (IIcx, maybe Q610); a smart plug for the LC II.

## Layout

| path | what |
|---|---|
| `docker/` | build image: Debian + `m68k-linux-gnu` cross toolchain |
| `config/kernel.fragment` | merged over `mac_defconfig` (030+040, small, initramfs) |
| `config/busybox.fragment` | static BusyBox |
| `rootfs/` | initramfs overlay (`/init`, inittab, rcS) |
| `macbox/` | native m68k Linux programs for the Mac OS sandbox (currently `trapbench`) |
| `desktop/` | native System 7-inspired Linux desktop on the frame buffer; Macs as windows (`docs/desktop.md`; kernel command line `desktop`) |
| `scripts/build.sh` | builds `out/vmlinux` and `out/initramfs.cpio.gz` in docker |
| `scripts/run-qemu.sh` | boots them on QEMU's Quadra 800 |
| `scripts/make-hda.sh` | `out/HD00_512.hda`: bootable disk for real Macs / BlueSCSI (Mac OS 7.5.3 + Penguin + ext2 root), see docs/disk-boot.md |
| `scripts/qemu-rom-boot.py` | boots a disk image on q800 with the real Quadra ROM |
| `scripts/make-universal.sh` | one image for the Quadra 610, IIcx and PowerBook Duo 230, written once per SD card (`docs/universal-image.md`) |
| `tools/overnight/` | unattended overnight tests on real Macs, a listener for their results, and their QEMU check (`docs/overnight-tests.md`) |
| `tools/installer/` | Copland Installer, a System 7 app (Retro68): stage 1 checks and reports only (`docs/installer.md`; `build.sh`, host test `test_core.c`, emulator tests `qemu-test.py` and `snow-test.py`) |

```
scripts/build.sh                       # first build takes ~15-20 min (kernel)
SKIP_KERNEL=1 scripts/build.sh         # userland only, ~1 min
scripts/run-qemu.sh                    # window + serial console here
scripts/run-qemu.sh --headless         # serial only; Ctrl-A X quits
RAM=8 scripts/run-qemu.sh --headless   # test small-RAM configs
```

Toolchains: the Linux side uses the cross compiler in docker (it needs a
Linux libc). Mac-side pieces such as driver shims and INITs that run inside
System 7 will use Retro68 from `~/repo/toolchain`.

## Plan

1. **Linux boots** on q800, then on SE/30/IIcx (Snow, via a bootloader), then real hardware.
2. **macbox, slow path**: a user process maps low memory at 0, loads a
   32-bit-clean ROM and System 7, and runs them in user mode. A-line traps and
   privileged instructions are handled through SIGILL. `trapbench` measures that cost.
3. **Kernel "Mac personality"** (m68k patch): a virtual SR kept per process,
   with A-line traps sent straight to the process's own handler, skipping signal delivery.
4. **Driver shims** (Retro68, inside System 7) that call Linux: disk, video (fbdev mmap),
   ADB/evdev, Ethernet/AppleTalk (tap), SCSI passthrough (SG_IO), serial, sound.
5. **Host integration**: Linux volume on the Mac desktop, clipboard, terminal app,
   local TLS proxy for classic browsers.
6. Multiple macboxes and a window server. Sandboxing and several Macs at
   once (one on the screen, others without one): done, docs/sandbox.md.
   The Mac's "Unix" volume is the folder `~/Mac`, not the whole home
   folder: Mac programs cannot change the user's settings or startup files.
   Any Mac program can use the Linux Terminal while it is on, so Linux asks
   on the screen before the first shell of each session, and extra Macs
   (`macbox-run`) have no Terminal by default.

## Status and roadmap

What is built, the design decisions and the open items (one app per Mac,
printing through a Linux AppleTalk LaserWriter, serial passthrough, the OS
X-style filesystem, real-hardware testing) are in
[docs/roadmap.md](docs/roadmap.md).

## Open design questions

- **24-bit ROMs.** The SE/30 and IIcx ROMs are not 32-bit clean. A macbox
  probably uses a 32-bit-clean ROM (IIci or Quadra) no matter what the host
  machine is, as Basilisk II does. The other option is a 24-bit-mode address
  space set up by the kernel.
- ~~`vm.mmap_min_addr=0` system-wide~~: done. macbox maps page 0 as root and
  then runs as the logged-in user; `vm.mmap_min_addr` keeps its default
  (docs/accounts.md).
- Filesystem: an OS X-style top level (`/Applications`, `/Library`,
  `/System`, `/Users`, `/Volumes`) with the Unix folders hidden from the Mac,
  case-insensitive user folders and an ext4 root with journaling. Planned; see
  [docs/filesystem.md](docs/filesystem.md).
