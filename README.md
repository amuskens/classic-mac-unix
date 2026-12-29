<p align="center">
  <img src="docs/branding/concepts/moonrise-spruce.png" width="180" alt="The Copland OS emblem: two spruces in silhouette before a rising moon over blue ridges.">
</p>

# Copland OS

**Protected memory and pre-emptive multitasking for System 7, on real 68k
Macintoshes.**

Copland OS runs a current Linux kernel (6.18) natively on a 68030 or 68040
Mac. Classic Mac OS runs on top of it, with each copy in its own ordinary
Linux process, called a **MacBox**. Linux schedules the MacBoxes
pre-emptively and keeps their memory apart. A crash in one Mac shows the
familiar bomb, writes a crash report and restarts that Mac alone. The
others carry on.

## Why

In 1994 Apple announced Copland, the next-generation Mac OS. A new
microkernel would give the Mac pre-emptive scheduling, protected memory
and a modern driver model. The existing Mac OS and its applications would
live on in one compatibility environment, the Blue Box. Copland was
cancelled in August 1996 without ever shipping. The Blue Box idea
survived as the Classic environment of Mac OS X. Classic was still one
box, though: a crash inside it took every old application down with it.
It also only ever ran on PowerPC. The 68k Macs, where System 7 was at its
best, never got protected memory at all.

Copland OS takes the Blue Box one step further. Each application gets its
own complete Macintosh: its own copy of System 7, its own memory and its
own process.

The name lives on, too. In Copland OS the **Bluebox** is the shared System 7
that starts with the desktop and keeps running behind it, with its own
Finder: choose **Bluebox** in the Apple menu to bring it forward. An
application can run in the Bluebox, beside the others, or in a MacBox of
its own.

- **MacBoxes.** A MacBox is not an emulator in the usual sense. The Mac's
  ROM, System 7.5.3 and its applications execute directly on the CPU, in
  user mode, with Mac memory mapped at address zero. MacBox started from
  [Basilisk II](https://basilisk.cebix.net/)'s native-CPU mode, moved to
  Linux on 68k.
- **A Mac personality in the kernel.** A process can declare itself to be
  a Macintosh. The kernel then keeps a virtual status register for it and
  sends A-line (Toolbox) traps straight to the Mac's own handler, on a path
  written in 68k assembly. On an emulated 68030 a trap fell from 205 to
  54 µs. See [kernel-personality.md](docs/kernel-personality.md) and
  [performance-030.md](docs/performance-030.md).
- **Snapshots.** Copland OS boots a Mac once, freezes it at a quiet moment,
  and starts new MacBoxes from that file in 0.1 to 2 seconds. Clones share
  memory and disk copy-on-write, so one Mac per application fits on
  thirty-year-old hardware. See [snapshots.md](docs/snapshots.md).
- **Mediated access.** Disk, screen, keyboard and mouse, sound and Ethernet
  are virtual devices, and every request passes through Linux. Each MacBox
  drops its privileges and is confined with Landlock, seccomp, namespaces
  and resource limits ([sandbox.md](docs/sandbox.md)). Mac programs get
  real TCP/IP, one shared clipboard, and a Linux Terminal in the Apple
  menu. A NuBus card can be handed to a single MacBox so that its original
  Mac driver runs the real hardware ([nubus-passthrough.md](docs/nubus-passthrough.md)).
- **A native desktop.** A small System 7-style desktop, written in C for
  the frame buffer, holds the MacBoxes together as windows, with a menu
  bar, a Dock and a [Linux Finder](docs/desktop.md#linux-finder). It
  uses integer arithmetic and no off-screen buffer, and is idle when
  nothing happens.

The full story is in the blog post *Copland, thirty years late*.

## Status

Copland OS runs on a real Quadra 610. It boots Linux, then the desktop,
then System 7.5.3 in a MacBox, from a BlueSCSI. Photoshop 3 runs there from
a prepared snapshot ([photoshop-quadra.md](docs/photoshop-quadra.md)).
A Power Mac G4 Quicksilver runs an experimental lab CD with the desktop and
Mac OS 9.2.1 in a virtual machine
([PowerPC lab notes](platform/powerpc/classic/README.md)).
Most other testing so far has been under emulation: QEMU `q800`, and Snow
for the SE/30 and IIcx.

Speed is the current focus. Measured with Speedometer, a Mac in a MacBox
runs at about 53% of native Mac OS on the same Quadra 610 with its window
visible, and about 70% minimised with the newest fixes. The aim is to come as
close to native as the hardware allows, up to about 95% for a full-screen Mac
([performance-goals.md](docs/performance-goals.md),
[quadra-speed.md](docs/quadra-speed.md)).

Not yet done:

- Inside any one MacBox, System 7 is still System 7. The protection is
  between boxes.
- Two busy MacBoxes share one processor.
- The 68030 machines have not yet run Copland OS on real hardware.
- MacBox is 68k-only. The public PowerPC build runs the native desktop only.
  Mac OS 9 on the G4 is a separate experiment in QEMU, on a private lab CD.

What is built, the design decisions and the open items are in
[docs/roadmap.md](docs/roadmap.md). Known problems are in
[docs/known-issues.md](docs/known-issues.md).

## Hardware

The target is the **SE/30, the Mac II series and the Quadras**: a 68030 or
68040 with an MMU. The LC II is optional and may be dropped. Details,
requirements and the full model list are in
[docs/hardware-support.md](docs/hardware-support.md).

### Test machines

| machine | CPU / FPU | memory | storage and video | what it tests | status |
|---|---|---|---|---|---|
| Quadra 610 | 68040 25 MHz | 48 MB | BlueSCSI v2; DAFB onboard | primary development machine; same chip family as QEMU `q800` | **runs Copland OS**; Speedometer and Photoshop measurements |
| Mac IIcx | 68030 16 MHz + 68882 | 20 MB | BlueSCSI v2; RasterOps TrueColor 24 NuBus card | the 68030 reference machine: NuBus, 5380 SCSI, a ROM that is not 32-bit clean | universal image ready; not yet booted on the machine ([iicx-test.md](docs/iicx-test.md)) |
| PowerBook Duo 230 | 68030 33 MHz, no FPU | 12 MB | BlueSCSI v2; 640×400 grey LCD; Duo MiniDock | a laptop, the power manager, no FPU, little memory | experimental; studied from source only ([duo-230.md](docs/duo-230.md)) |
| Power Mac G4 Quicksilver | PowerPC G4 800 MHz | | live CD | the PowerPC build of the desktop | **private lab CD runs on the machine**: the desktop, and Mac OS 9.2.1 in a virtual machine ([lab CD](platform/powerpc/classic/README.md)). The public, desktop-only live CD has run only in QEMU `mac99` ([powerpc.md](docs/powerpc.md)) |
| LC II | 68030 16 MHz, no FPU | 10 MB | onboard V8 video | optional: the memory floor and FPU emulation | may be dropped |
| SE/30 | 68030 16 MHz + 68882 | | 1-bit built-in screen | the 1-bit desktop | next in line for real hardware; kernel boots in Snow ([se30-boot.md](docs/se30-boot.md)) |

One image boots the Quadra 610, the IIcx and the Duo 230; see
[universal-image.md](docs/universal-image.md). Unattended overnight tests
on the real Macs are described in [overnight-tests.md](docs/overnight-tests.md).

## Building

```
scripts/build.sh                       # first build takes ~15-20 min (kernel)
SKIP_KERNEL=1 scripts/build.sh         # userland only, ~1 min
M68K_PROFILE=quadra scripts/build.sh   # 68040-only speed build
scripts/run-qemu.sh                    # QEMU Quadra 800: window + serial console
scripts/run-qemu.sh --headless         # serial only; Ctrl-A X quits
RAM=8 scripts/run-qemu.sh --headless   # test small-RAM configs
scripts/build-powerpc.sh               # PowerPC desktop build
scripts/run-powerpc.sh                 # ... on QEMU mac99
```

The Linux side uses the cross compiler in Docker, because it needs a Linux
libc. Mac-side pieces, such as driver shims and INITs that run inside
System 7, use Retro68.

See [Linux applications and the local repository](docs/linux-apps.md) to
use nano and tree, install Git, Python 3 or Lua, and check the status of APT.

## Layout

| path | what |
|---|---|
| `docker/` | build image: Debian with the `m68k-linux-gnu` cross toolchain |
| `config/` | kernel and BusyBox configuration fragments |
| `patches/` | numbered Linux kernel patches, including the Mac personality |
| `rootfs/` | initramfs overlay (`/init`, inittab, rcS) |
| `macbox/` | MacBox and the native m68k Linux tools around it |
| `third_party/basilisk/` | the Basilisk II sources MacBox builds on |
| `desktop/` | the native System 7-style desktop on the frame buffer ([desktop.md](docs/desktop.md)) |
| `desktop/sdk/` | the SDK for desktop applications outside this tree: `libdesk`, headers and an example ([sdk.md](docs/sdk.md)) |
| `platform/powerpc/` | the PowerPC build |
| `scripts/build.sh` | builds `out/vmlinux` and `out/initramfs.cpio.gz` in Docker |
| `scripts/make-hda.sh` | a bootable disk for real Macs and BlueSCSI: Mac OS 7.5.3, Penguin and the Linux root ([disk-boot.md](docs/disk-boot.md)) |
| `scripts/make-universal.sh` | one image for the Quadra 610, IIcx and Duo 230, written once per SD card ([universal-image.md](docs/universal-image.md)) |
| `scripts/qemu-rom-boot.py` | boots a disk image on `q800` with the real Quadra ROM |
| `tools/overnight/` | unattended overnight tests on real Macs ([overnight-tests.md](docs/overnight-tests.md)) |
| `tools/update/` | the update repository: build, sign and check it on the build machine ([update-repo.md](docs/update-repo.md)) |
| `tools/installer/` | Copland Installer, a System 7 application ([installer.md](docs/installer.md)) |

## Installing classic Mac OS

Copland OS will ship without any of Apple's software. You will install
System 7 from your own media. The Copland Installer is a System 7
application that you run under your own Mac OS. Its first stage exists:
it checks the Macintosh, saves the ROM where MacBox can use it and lists
the SCSI disks Copland OS could be installed on. It installs nothing yet.
The design is in [docs/installer.md](docs/installer.md).

## Contributors

- **Anders Muskens**: creator, lead developer and maintainer. Architecture,
  priorities, real-hardware testing and every decision.
- **Claude** (Anthropic) and **Codex** (OpenAI): AI assistants throughout
  the project. They read, draft, measure and review, often each other's
  work.

Contributions are welcome, especially from people with these machines who
want to try Copland OS, test it or work on it. Read
[CONTRIBUTING.md](CONTRIBUTING.md) first. Contributions are accepted
under a [Contributor Licence Agreement](CLA.md); you keep the copyright
in your work.

If you would like to support the project in another way, you can
[make a donation](https://andersmuskens.art/donate/). Old Macintosh
hardware is not as cheap as it once was, and contributions go towards the
machines, cards and parts needed for testing.

## Licence

Copland OS is free software under the GNU General Public License,
version 2 or later. Copyright © 2026 Anders Muskens. Parts by others
(Basilisk II, a Linux font, a font derived from Liberation Sans) and the
kernel patches (GPL version 2 only) are listed in
[COPYRIGHT.md](COPYRIGHT.md). The full licence text is in
[LICENSE](LICENSE).

The Copland OS name and emblem are trademarks of Anders Muskens and are
not covered by the GPL; see [TRADEMARKS.md](TRADEMARKS.md).

Copland OS contains no Apple ROMs or system software, and none should
be added to this repository. "Macintosh", "Mac OS" and related names are
trademarks of Apple Inc. Copland OS is an independent project, not
affiliated with or endorsed by Apple.
