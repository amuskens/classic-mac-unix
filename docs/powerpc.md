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

The physical target is the 800 MHz Power Mac G4 Quicksilver. This direct
kernel boot does not test its Open Firmware boot path, graphics card, USB
controller or IDE disk. The next hardware milestone is a removable boot
test with a usable console and framebuffer. Do not write these files to
the Mac's disk as a disk image. Classic app execution, MacBox integration,
audio and network services remain outside this build.
