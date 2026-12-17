# apple-linux (working name)

An A/UX-style OS for 68k Macs: a current Linux kernel underneath, with classic
Mac OS (System 7) running natively on the 68k CPU in one or more sandboxed
"macbox" processes. The Finder in the first macbox is the desktop. Linux
provides memory protection between boxes, restart on crash, real networking
(TCP/IP, TLS proxy, SSH, file sharing) and drivers.

**Target hardware: the SE/30, the Mac II series and the Quadras** (a 68030
or 68040 with an MMU; the LC II is optional). See
[docs/hardware-support.md](docs/hardware-support.md). Primary dev target:
Quadra 800 (QEMU `q800`). Snow emulates the SE/30 and IIcx with a PMMU, for
testing at the minimum spec.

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
6. Multiple macboxes and a window server.

## Next step (open): one app per Mac

Goal: each Mac program runs in its own macbox, so Linux schedules them
preemptively and protects their memory from each other. A long Photoshop
filter must not freeze the Finder, and a crashed app takes down only its own
Mac. Inside one Mac, System 7 stays cooperative; the preemption comes from
running separate Macs.

The pieces exist but are not joined up:

| piece | status |
|---|---|
| Several Macs at once, each its own Linux process with its own disk, memory, sandbox and supervisor (`macbox-run NAME`) | built on the sandbox branch, merging next ([docs/sandbox.md](docs/sandbox.md)) |
| Instant start: clone a Mac from a snapshot of a booted System, with unchanged memory shared between clones | on main ([docs/snapshots.md](docs/snapshots.md)) |
| A Mac shown in a window of the native desktop | on main, one Mac window ([docs/desktop.md](docs/desktop.md)) |
| Clipboard and files between Linux and each Mac | on main ([docs/remote-toolbox.md](docs/remote-toolbox.md), shared folder) |

Still to build:

- **Several Mac windows** on the native desktop at once. Extra Macs run
  offscreen today (screenshots only).
- **App launching:** opening an app (e.g. Photoshop) clones a snapshot, starts
  the app in that Mac, and gives it a window on the desktop; quitting the app
  ends its Mac.
- **Working across Macs:** clipboard between Macs, one menu bar or app
  switcher across them, a shared way to open each other's documents (two Macs
  cannot open the same Mac disk read-write; files go through the shared
  folder).
- **Stripped app Macs:** today every macbox boots a complete System 7.5.3
  with the Finder. An app Mac would instead boot straight into its app (the
  boot blocks name the startup application; write it from Linux), from a
  minimal per-app System Folder (only the extensions that app needs). It
  reads the frozen base System disk through its own copy-on-write delta, and
  is cloned from a snapshot taken just after the app launched. Unchanged
  memory pages are shared between clones, so each app Mac mainly costs the
  memory its app changes. One ordinary Mac with the Finder stays for browsing
  files and installing software; an "open document" from it must start the
  right app Mac.
- **Extensions in app Macs:** Color QuickDraw (32-bit) is in the Quadra ROM
  macbox uses, so every Mac has it. Rather than stripping hard, all app Macs
  share one standard System Folder (printing, QuickTime, ATM, fonts); because
  clones start from one snapshot, those pages are shared and an extra
  extension costs almost nothing per Mac. Only per-session things go
  (Finder, file sharing). Apps with special needs get a profile with extra
  extensions. Chooser and page-setup choices live in the base and need an
  "update all app Macs" tool when changed.
- **Printing, including network printers (also needed with one Mac):**
  macbox cannot reach a printer today. Plan: make Linux look like an
  AppleTalk LaserWriter, so the Mac needs nothing new. macbox gets a private
  virtual Ethernet link to Linux (next to slirp) carrying AppleTalk; Linux
  runs AppleTalk (`CONFIG_ATALK`) and netatalk's `papd` (netatalk 4 has
  AppleTalk again), which appears in the Chooser as e.g. "Linux Printer" for
  the stock LaserWriter 8 driver and receives its PostScript. Linux forwards
  the job to a PostScript network printer (IPP, LPD or port 9100), to a
  CUPS/print server on the network (which also converts for non-PostScript
  printers), or saves it as a file in the shared folder. Ghostscript-class
  conversion is too heavy for a 68030 and belongs on the server. Bonus:
  netatalk can also serve AppleShare volumes to the Macs. Needs: the virtual
  AppleTalk link in macbox, the sandbox rules for it, and netatalk sized for
  68k.
- **Serial passthrough (also needed with one Mac):** macbox builds with
  Basilisk's `serial_dummy`, so the Mac's modem and printer ports go nowhere.
  Linux already drives the real SCC ports (`pmac_zilog`, ttyS0/ttyS1; ttyS0 is
  the serial console during development). Step 1: plain asynchronous serial,
  Basilisk's `serial_unix.cpp` (from macemu) mapping the Mac's .AIn/.AOut and
  .BIn/.BOut drivers to a Linux tty chosen in the prefs (e.g. the printer port
  ttyS1, a USB serial adapter, or a pseudo-terminal). That covers ImageWriter
  and StyleWriter printers, modems, and serial terminals. It needs a Landlock
  rule and the termios ioctls in the sandbox, and one Mac per port. Step 2,
  harder: LocalTalk (SDLC at 230.4 kbit/s) and MIDI interfaces (external SCC
  clock) need the SCC's synchronous and clock modes, which a tty does not
  offer: a kernel SCC passthrough (like the NuBus one) or a LocalTalk driver.
- **Limits:** on a 68030 the CPU is shared, so two busy Macs each run at about
  half speed; each Mac has its own System 7 and memory partition.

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
