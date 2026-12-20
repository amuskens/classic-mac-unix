# Copland PowerPC development build

The first target is a 32-bit big-endian QEMU mac99 with a G4 CPU, 256 MB
of RAM, an 800 × 600 Open Firmware framebuffer and USB input. It boots
directly into the shared Copland desktop. Finder and Terminal run as
`mac`. No Apple ROM or Mac OS installation is needed.

## Build and run

Use Docker and a local `qemu-system-ppc`. From the repository root run

```sh
scripts/build-powerpc.sh
scripts/run-powerpc.sh
```

The desktop appears in QEMU. Click the Terminal icon in the Dock and run
`uname -a`. Expect `ppc GNU/Linux`. Press Ctrl-A then X in the launching
terminal to quit. Use `scripts/run-powerpc.sh --headless` for serial only.
Press Return there for an unauthenticated root development shell. This
image has no network interface or persistent disk. All guest files vanish
when QEMU exits.

The Docker build uses the existing Debian tool image plus the PowerPC
Linux cross-compiler. A separate volume, `copland-ppc-work`, holds pristine
upstream sources and target objects. The first build downloads the Linux
and BusyBox archives if absent. The Quadra kernel patches and rootfs extras
are excluded. Both targets use the same BusyBox fragment and desktop code.
The default desktop Makefile still targets the 68030. See the
[optimization policy](desktop-portability.md).

- Build outputs are `out/powerpc/vmlinux`, `kernel.config` and
  `initramfs.cpio.gz`.
- Repeat with `SKIP_KERNEL=1 scripts/build-powerpc.sh` after desktop edits.
- Run `scripts/test-powerpc.py` with Python 3 for a headless smoke test.
  It waits for Finder, clicks Terminal using the default screen geometry,
  sends a command via keyboard and verifies its recorded output over serial.
  See `out/powerpc/smoke.log`, `finder.ppm` and `terminal.ppm`.

## Bring-up notes

The server reads each client's cgroup membership. Keep CGROUPS enabled
even without MacBox so Finder can connect without bypassing the check.
The desktop enumerates input once. Startup waits briefly for the QEMU USB
mouse, which enumerates after the keyboard. Use the launcher’s explicit
USB devices. The emulated ADB mouse produced incorrect button reports.

## Live CD for the Quicksilver 800 MHz

Build and exercise the optical image with the following commands.

```sh
scripts/make-powerpc-cd.sh
(cd out/powerpc && shasum -a 256 -c copland-g4.iso.sha256)
scripts/run-powerpc.sh --cd
```

The CD launcher attaches only the ISO. Open Firmware loads GRUB from
the blessed HFS+ tree. GRUB loads the kernel and initramfs before handing
off to Linux. The build checks for an Apple partition map entry and BootX,
and rejects kernels with ATA, SCSI, NVMe or USB storage support. The
desktop runs from RAM. There is no installer and changes vanish at shutdown.

1. Burn `out/powerpc/copland-g4.iso` as a disc image on a blank CD-R.
   Verify the burn. A data CD containing the ISO file won't boot.
2. Connect a wired USB keyboard and mouse directly to the G4. Insert
   the disc and hold **C** while starting up. Release it at the GRUB menu.
3. Let the six-second countdown start the desktop. Open Terminal and try
   `uname -a`. Use the desktop shutdown command to finish.
4. For troubleshooting, select the second menu entry for a local root
   shell. Try `cat /proc/cpuinfo`, `cat /proc/fb`, `dmesg | tail` and
   `poweroff`. Photograph boot messages if the machine stops.

QEMU mac99 is a development check. Physical optical boot, the graphics
card's firmware framebuffer and USB input still need verification on the
Quicksilver. Classic app execution, MacBox integration, audio and network
services remain outside this build.
