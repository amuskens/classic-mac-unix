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

At 8 bits per pixel the desktop draws in the cache-inhibited frame buffer.
Its fills there avoid `dcbz`, which traps on a G4 (see
[frame buffer fills](desktop-portability.md#frame-buffer-fills-on-powerpc)).

## Live CD for the Quicksilver 800 MHz

Build and exercise the optical image with the following commands.

```sh
scripts/make-powerpc-cd.sh
(cd out/powerpc && shasum -a 256 -c copland-g4.iso.sha256)
scripts/run-powerpc.sh --cd
```

The CD launcher attaches only the ISO. Open Firmware loads GRUB from
the blessed HFS+ tree. GRUB loads the kernel and initramfs before handing
off to Linux. The build checks for an Apple partition map entry and BootX.
The desktop runs from RAM. There is no installer and changes vanish at
shutdown. The kernel can see the Mac's own disks; see [Drivers](#drivers).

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

## Drivers

One kernel carries the drivers for what Apple put into or sold with G4
Macs, and for common cards and USB devices. They are built in, since the live
system has no modules. The list is the second half of
`config/powerpc.fragment`. The build stops if the kernel drops one of them.

| | |
|---|---|
| Disks | built-in ATA, ATA/SATA cards (CMD, Silicon Image, Promise, ACARD, HighPoint), SCSI cards (Adaptec, LSI/Symbios and Fusion, QLogic, ACARD, Apple MESH), FireWire and USB disks, CD and tape |
| File systems | HFS, HFS+, ISO 9660, UDF, ext4, FAT |
| Network | GEM, Tigon3, BMAC and MACE; 3Com, Intel, Tulip, Realtek, Marvell and National cards; USB Ethernet |
| Sound | every built-in Apple codec (`powermac`, `aoa`), USB sound |
| Graphics | Rage, Rage 128, Radeon, GeForce, Voodoo and Matrox, off unless chosen |
| PowerBook and power | fans and temperature, CPU speed, battery, backlight, trackpad, CardBus, media bay |
| Other | USB 2.0, FireWire, Bluetooth, USB serial and printers |

**FireWire devices.** `fw-probe` in the root shell of the diagnostic entry
lists what is plugged in, and for a Digi 002 or 003 a few of its registers.
It writes nothing to a device. Passing such a device on to Mac OS 9 is
described in
[platform/powerpc/firewire](../platform/powerpc/firewire/README.md).

**The Mac's own disks.** Nothing in the live system mounts a disk or writes
to one, and only root can open them. The root shell on the diagnostic entry
and on the serial port can: treat it with the care a Mac with data on it
deserves. `scripts/test-powerpc-drivers.py` starts the system in QEMU with
three disks attached and checks that they are found, not mounted, closed to
the desktop user and unchanged afterwards.

**Graphics.** The first menu entry passes `video=ofonly`, which keeps the
picture the firmware set up. "Graphics card's own driver" lets the card's
driver set the mode. It can give the Mac palette where the first does not,
or a blank screen; restart and choose the first entry then.

**What is still missing**

- AirPort: the driver for the original AirPort card is no longer in Linux.
  AirPort Extreme (`b43`) needs Broadcom's firmware in `/lib/firmware/b43`,
  which may not be passed on, and the live system has no tool to join a
  protected network.
- The second processor of a dual G4 stays idle. KVM on these CPUs cannot be
  built with SMP.
- Accelerated graphics (DRM). The Radeon driver needs firmware files, and it
  and the drivers above claim the same cards.
- Memory above 768 MB is not used (no HIGHMEM).
- Sleep.

In QEMU the built-in ATA port, an LSI SCSI card, USB storage and GEM
Ethernet were found, and the Rage 128 driver ran the desktop at 1024 × 768.
Everything else has been compiled, not tried on the hardware it is for.

## Private Ethernet test CD

The PowerPC desktop selects Platinum-style menus, title bars and buttons
through `DESK_PLATINUM=1`. Omit that variable to use the original theme.
For a private build, use OpenSSL with SHA-256 crypt support, OpenSSH and
the usual Docker build environment.

```sh
scripts/prepare-g4-access.sh
G4_LAB=1 scripts/make-powerpc-cd.sh
(cd out/powerpc-lab && shasum -a 256 -c copland-g4.iso.sha256)
G4_LAB=1 scripts/run-powerpc.sh --cd
```

Only the opt-in build includes Dropbear, an SSH public key and local
password hash. Keep the CD private. Files placed in `out/g4-access/apps/`
also go into the guest's `~/Classic Apps/` folder. Only put test copies
there. They use RAM and any changes disappear at shutdown. There is no
PowerPC guest runtime on this CD.

Connect the onboard Ethernet port to a trusted DHCP network. The desktop
still starts automatically as `mac`. The console login and desktop lock
use the password stored on the build Mac in `~/.ssh/copland_g4_test.password`.
Physical access allows booting the unauthenticated diagnostic root shell.
The local password is not an SSH credential. Screen sharing and remote
input start off. SSH can be switched off in Control Panels > Remote Access.

Run `g4-info` in the G4 Terminal. Note the IPv4 address and the public
host key. Each RAM boot generates a fresh host key after the kernel has
collected entropy. If it is pending, move the mouse and retry. Compare
the displayed key with the key received by the client before trusting it.
Use the address in place of HOST on the development Mac.

```sh
ssh -i ~/.ssh/copland_g4_test -o IdentitiesOnly=yes mac@HOST g4-info
```

QEMU uses an emulated RTL8139C+ and forwards 127.0.0.1 port 2224 to
guest port 22. Physical hardware uses the Sun GEM driver. Its link and
DHCP still need to be tested. The ordinary CD stays offline.
