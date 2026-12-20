# G4 private live CD

Use the snapshot ISO in out/powerpc-lab. Burn it as a disc image. Start the
Quicksilver with C held down and allow time for GRUB to read the entire
initramfs. The default opens Mac OS 9.2.1. The next two entries select
Mac OS 8.1 and System 7.5.3. Desktop only and a diagnostic shell are
available if a guest fails. This build targets 768 MiB and New World boot.
The PM 7100 has a different boot path and hardware.

The G4 runs PowerPC Linux. GRUB loads the kernel and initramfs into RAM.
The live kernel build excludes internal disk drivers. Each window uses a
new copy of its QCOW2 disk in /dev/shm. Closing the window discards the
copy. Run one guest at a time. After closing the window use one of these
commands in the Copland terminal or as mac over SSH.

    classic 92
    classic 81
    classic 753

The SSH service belongs to the outer Copland system. The guests have no
network connection. The viewer speaks RFB over a private Unix socket.
The desktop's Classic Apps files are outside each guest. There is no
shared folder, clipboard bridge, sound setup or automatic app transfer.
Keep this image private. It includes local system software, saved RAM,
ROM data and the lab login configuration.

## What gets restored

* 92 restores a 128 MiB mac99 G4 machine running the boot environment
  from the user's Mac OS 9.2.1 CD. The read-only CD image was trimmed
  to its System Folder and desktop metadata. The VM state lives on a
  separate IDE image. This is a limited CD system. A full hard disk
  installation and persistent storage remain future work.
* 81 and 753 restore a 96 MiB Q800 running the 68k Linux kernel and
  MacBox with the matching ROM and HFS disk. The 8.1 image retains
  its original welcome notes. Their references to web features and
  persistent storage do not apply here.

These are QEMU 7.2.20 whole-machine snapshots named ready. The 9.2.1
guest bypasses the 68k MacBox executable. A native PowerPC MacBox
backend and direct import of .msnap files are separate work.

## Repack the local image

Run scripts/make-powerpc-snapshots.sh from this worktree with Docker
and qemu-img installed. It uses the existing private lab build, the
copland-ppc-work desktop objects, copland-ppc-build and copland-ppc-cd
images and the private out/powerpc-lab/classic directory. This is a
repack step. It does not download Apple media or create new snapshots.
Keep the emulators, firmware, libraries and guest disks together.
To check the result run the following in out/powerpc-lab.

    shasum -a 256 -c copland-g4-snapshots.iso.sha256
    qemu-system-ppc -M mac99 -cpu G4 -m 768 -g 800x600x32 \
      -boot d -cdrom copland-g4-snapshots.iso -device usb-kbd \
      -device usb-mouse -device virtio-rng-pci -nic none

## Photoshop 5 upgrade disc

Run PHOTOSHOP5=1 scripts/make-powerpc-snapshots.sh to package
out/powerpc-lab/copland-g4-photoshop5.iso. This preserves the other
ISOs and uses the paired 92 and cd92 files in out/powerpc-lab/photoshop5.
The two Quadra sessions load from a separate boot archive on this CD.
Reboot to move between PowerPC and Quadra sessions.

On the default 9.2.1 desktop, use Command-O on Install Adobe Photoshop.
Choose the automatic search for a prior installation. The Studio volume
contains the existing Photoshop 3.0.4 application. Adobe requires a
license decision, registered name and Photoshop 5 serial number. Use
Switch Disk to change the locked CD destination to Studio. The separate Update 5.0.2 folder on
the Mac OS 9.2.1 disc is for use after the base installation.

The Mac volume was initialized with Drive Setup and formatted as HFS.
The installer and updater come from aps-502-sit.bin with both Macintosh
forks preserved. The snapshot opens before installation. Anything you
install in the guest is lost on closing Classic or restarting Copland.

## Quicksilver lab runs without another disc

The 7450 build is experimental. Keep the CD launcher and the current guest
as a fallback. Build from the repository root with the existing private
g4-qbuild image, copland-ppc-work volume (Linux 6.18.68, QEMU 7.2.20,
PowerPC sysroot, build-arm) and out/powerpc-lab media. Run separately
from conventional kernel builds since both use the same source directory.

    docker run --rm -v copland-ppc-work:/work -v "$PWD":/src \
        g4-qbuild bash /src/scripts/build-g4-experimental.sh

The script writes out/powerpc-lab/experimental. To stage the user-space
build, set G4 to an SSH destination with the test key and verified host
key configured. Run from the repository root.

    cd out/powerpc-lab/experimental
    tar czf - ppc viewer classic fast | ssh "$G4" \
      'set -e; umask 077; d=$(mktemp -d /dev/shm/g4test.XXXXXX); cd "$d"; tar xzf -; echo "$d/fast"'

Run the printed path in the G4 terminal after saving your work and closing
Classic. Closing Classic discards guest changes. This starts a fresh 9.2.1
session using the existing CD disk and firmware and the new binaries.
The ordinary classic command continues to use the CD build. All staged
files disappear on reboot. CLASSIC_PPC and CLASSIC_VIEWER accept absolute
paths in the updated launcher.

### Performance on the physical 800 MHz G4

Same 128 MiB writable 9.2.1 test snapshot, QEMU 7.2.20, single-thread TCG
with 16 MiB translation cache. The original guest was paused. One run per
build, with normal guest timing.

| MacBench 5 | CD | 7450 build |
|---|---:|---:|
| Processor | 58 | 72 |
| Floating point | 20 | 28 |

A separate Linux guest running identical PPC code in both builds took
5.20 versus 3.65 seconds for dependent floating-point operations, 0.309
versus 0.325 seconds for integer shifts and XOR and 1.661 versus 1.656
seconds for frame conversion. These are medians after one warm-up and
three timed runs. The mixed results warrant keeping the stock option.

A 640×480 Finder replay at 10 Hz for four seconds used 239 versus 57
combined desktop and viewer CPU ticks at 100 Hz. Mean time to the next
RFB request rose from 27 to 51 ms. Both met all 40 sender deadlines.
The indexed viewer saves CPU but this test does not establish lower input
latency. There is no GPU acceleration on the current CD.

### Optional hardware floating point under TCG

Add `-e G4_FP=1` to the Docker build above. The additional ppcfp binary
uses the 7450 for double-precision add, subtract, multiply, divide and
fused multiply-add for normal operands in round-to-nearest-even mode.
It saves and restores the host FPSCR, propagates inexact and falls back
to QEMU for exceptional results, other rounding modes and special values.
This still translates guest instructions. Keep the unmodified arithmetic
implementation available.

On the same Quicksilver, MacBench 5 scored 74 for Processor and 33 for
Floating Point with ppcfp. The earlier tuned build scored 72 and 28.
These are single observations. The dependent FMADD loop took a median
2.835 seconds over three warm runs, down from 3.646. The separate integer
and frame conversion loops took 0.309 and 1.658 seconds.

Stage the two builds from out/powerpc-lab/experimental. Use portable
ustar archives for BusyBox. Sparse tar extensions can change file names
on this CD. The tar command below uses macOS bsdtar.

    COPYFILE_DISABLE=1 tar --format ustar -czf - ppc ppcfp viewer classic fast fastfp \
        test-fp check-fp.gz vmlinux | ssh "$G4" \
        'set -e; umask 077; d=$(mktemp -d /dev/shm/g4test.XXXXXX); cd "$d"; tar xzf -; echo "$d"'

In the printed directory, run `./test-fp` to compare builds, `./fastfp`
for the new guest or `./fast` for the previous control. Run one guest at
a time. The check boots a disposable Linux guest with each emulator and
compares per-operation checksums of raw results and FPSCR. Each operation
covers 8,192 cases across four rounding modes, including zeros, infinities,
denormals and NaNs. Agreement with the control is a regression check.
It does not prove complete floating-point conformance.

### Experimental KVM boot

Linux 6.18.68 called __ffs on an empty pending interrupt mask. On this
32-bit build that could select priority zero and inject a system reset.
The Book3S patch uses find_first_bit so the empty case returns the word
size. The regression probe starts at 0x1000 with no trampoline at 0x100.
It checks a guest multiply and an MMIO write of 42.

After the experimental build, create and check the private RAM image.

    docker run --rm -v copland-ppc-work:/work -v "$PWD":/src g4-qbuild \
        bash -ec 'bash /src/scripts/pack-g4-experimental.sh; bash /src/scripts/test-g4-kvm.sh'

This uses the existing private root and Classic 9.2.1 media. It leaves
the ISO untouched. Keep live.gz private because it contains local media
and SSH configuration. The test boots the kernel and RAM archive with a
temporary init that exercises early setup, skips networking and runs the
probe as uid 501. It checks access to the emulator and guest media.

For a future hardware test, boot the matching experimental vmlinux and
live.gz with `console=ttyS0,38400 console=tty0 copland_live copland_kvm=1 classic=off`.
Only this opt-in grants the desktop account access to /dev/kvm.
Run `kvm-smoke`, then `classic kvm` for a cold boot from the read-only CD.
It uses only KVM, requests the host CPU and skips saved TCG state.
Use `classic 92` for the existing TCG snapshot. The experimental RAM
archive contains the PPC profile only. The current physical CD cannot
activate KVM or load a replacement kernel over SSH.

The local nested KVM test progressed through OpenBIOS into Linux kernel
initialization. OS 9 remained at the firmware CD boot message across
five captures. A working OS 9 desktop and KVM throughput on the physical
G4 remain unverified.

The separate platform/powerpc/offb-bluestone-rv200.patch is a candidate
for the inverted palette on the ATY,BlueStone_A display. It applies to
Linux 6.18.68 with patch -p1 from the kernel tree. It has not been tested
on hardware or enabled by the experimental build.
