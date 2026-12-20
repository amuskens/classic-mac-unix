# G4 private live CD

For the current private build, see [G4 KVM and performance CD](#g4-kvm-and-performance-cd).

## Earlier snapshot-only CD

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

## G4 KVM and performance CD

Run `scripts/make-g4-kvm-cd.sh` with the local g4-qbuild image, build volume,
qemu-img and private inputs below. It builds and tests the two kernels
and three RAM archives, then writes `out/powerpc-lab/copland-g4-kvm.iso`
and its SHA-256 file. Only the selected archive enters RAM. Keep all media,
ROMs, saved memory and credentials out of Git. The CD boots the Quicksilver
with C held down. Give GRUB time to load the selected archive.

The default is Mac OS 9.2.1 with the Photoshop 5 installer. It uses the
7450-tuned TCG build, including the floating-point helpers and a 32 MiB
translation cache. KVM is a separate cold boot choice. Its launcher runs
the reset-vector and MMIO check before starting QEMU. If the check or
the guest fails, the desktop stays available. There is no automatic switch
from KVM into TCG, so the two can be benchmarked separately.

| Loaded archive | Commands available after closing the guest |
|---|---|
| Photoshop | `classic 92` fast snapshot, `classic control` 16 MiB control, `classic kvm` read-only OS 9 CD |
| MacBench | `classic quick` Finder snapshot, `classic kvm-hd`, `classic tcg-hd` and `classic control-hd` cold boots |
| Quadra | `classic 81` and `classic 753` |

Both desktop-only choices load the MacBench archive. The default kernel
includes the experimental ATY,BlueStone_A palette patch for the RV200.
Select an original-video option to use the previous offb driver.

### Quicksilver display fallback

On the 800 MHz Quicksilver the RV200 kernel reported the BAR2 mapping
at 1920×1080, 8 bpp, with 2048 bytes per row. A photographed chart of
the 256 indices still showed the 16 console colors followed by a gray
ramp. Index 0 was black and 255 was white, so reversing the indices
alone cannot recover the Mac colors. The reason the hardware kept this
palette is still open.

If the Photoshop folder has a black background, select **9.2.1 +
Photoshop 5 (console palette fallback)** on a rebuilt CD. For another
profile, add `copland_palette=console` to its GRUB `linux` line. The init
script passes `DESK_CONSOLE_PALETTE=1` to the desktop. This option only
affects indexed 8-bit color. It skips palette writes and translates
changed pixels from a shadow buffer as the CPU copies them to the screen.
The buffer costs about 2 MiB at 1920×1080. Text and grays stay neutral.
Other colors use ordered dithering and are unsuitable for judging photo
color. Omit the option for a display with a working Mac palette.

For a local check, boot the RV200 kernel and the rebuilt `photo.gz` on
QEMU mac99 with `-g 800x600x8` and the fallback entry's kernel arguments.
Check the desktop, the OS 9 menu bar and the white Photoshop folder.
The tested OpenBIOS VGA reports a fixed palette and leaves index 255
black. The fallback uses white at index 15 on both systems. This checks
the software path only. On the G4, the shared OS 9 preview was visually
confirmed and the desktop conversion passed offscreen tests. A full
physical boot with the new option remains to be checked.

### Test sequence on the Quicksilver

1. Boot the default once. Check colours, USB input and the OS 9 window.
   Use `g4-info` to confirm the address and new SSH host key.
2. Close Classic, run `kvm-smoke` as mac and look for `KVM PASS`. Then
   run `classic kvm` and check OpenBIOS, OS 9 startup, keyboard and mouse.
   This profile uses the locked CD. The kernel grants only the desktop
   user access to /dev/kvm when `copland_kvm=1` is on the command line.
3. For the installed system choose the MacBench desktop-only option.
   Run one guest at a time. Both cold launchers use the same clean disks
   with temporary writes. No KVM launch restores a saved CPU state.
   Run Processor and Floating Point from MacBench 5 with the same settings
   under both accelerators. Use `classic quick` to skip a long TCG boot.
4. From a terminal with Classic closed, run `classic-time quick`,
   `classic-time tcg-hd` or `classic-time kvm-hd` for a disposable,
   headless Finder test. It sends fixed 90 ms keypresses, closes the
   MacBench Tools window, selects the volume with M and opens it again.
   It times four pairs using a known white area in the 640×480 RFB stream
   before compositing. Detection depends on this exact saved desktop.
   It reports a timeout if the window fails to change. These measurements
   exclude physical scanout and have a 90 ms lower bound.
5. A separate boot into native Mac OS 9 on the same G4 is needed for an
   actual native comparison. Record the OS revision, display mode, cache
   settings and extensions alongside the scores.

### Private inputs

Keep the existing `initramfs.cpio.gz`, `kernel.config`, `classic/` and
`photoshop5/` under `out/powerpc-lab`. The additional inputs are in
`experimental/cold/`. Export standalone copies of the installed OS 9.2.1
and MacBench Tools disks with `qemu-img convert -c -O qcow2`. Name them
`cold.qcow2` and `tools.qcow2`. Boot the copies once in QEMU 7.2.20 and
shut down cleanly in Finder. Retain the original snapshot pair separately.

Create the following overlays from inside that directory.

    qemu-img create -f qcow2 -F qcow2 -b cold.qcow2 quick.qcow2
    qemu-img create -f qcow2 -F qcow2 -b tools.qcow2 quicktools.qcow2
    qemu-system-ppc -L ../../classic -M mac99,via=pmu -cpu G4 -m 128 \
        -g 640x480x32 -boot c -nic none -serial null -monitor stdio \
        -drive file=quick.qcow2,if=ide,format=qcow2 \
        -drive file=quicktools.qcow2,if=ide,index=2,format=qcow2

With MacBench Tools open at the upper left and no application running,
issue `savevm finder`, check `info snapshots` and quit QEMU. The build
checks the relative backing paths and snapshot names. The launcher copies
only the overlays to the private session directory for a quick restore.
Never change the clean base images after creating those overlays.

### Measurements on the 800 MHz 7450

Same 128 MiB MacBench 5 test guest. The original guest was paused.
Single observations, with the control repeated at both cache sizes.

| TCG build | Cache | Processor | Floating Point |
|---|---:|---:|---:|
| Original disc | 16 MiB | 58 | 20 |
| 7450 hardware FP helpers | 16 MiB | 73 | 32 |
| 7450 hardware FP helpers | 32 MiB | 73 | 33 |
| Combined FP helper | 32 MiB | 75 | 36 |

The larger cache reduced translation flushes from five to one for this
workload. The combined helper performs the arithmetic and status work in
one call per eligible instruction. Its results, FPSCR and CR1 checksums
matched the control for 40,960 cases and their overlapping-destination
record forms. The separate `check-indexed` program compared all 24-bit
RGB colours against scalar C and checked short spans and guard bytes.

The AltiVec viewer replayed a 640×480 Finder frame at 10 Hz for four
seconds, two trials each in scalar/vector/vector/scalar order. At 100 Hz,
combined desktop and viewer CPU time fell from 57 to 28 ticks. Mean time
to the next request fell from 31.7 ms to 16.1 ms. Neither build missed a
100 ms deadline. This measures a CPU display path, independently of OS 9.

The quick snapshot reached the Tools window detector in 0.17 seconds
after the RFB handshake on the physical G4. Close times were 1.664, 1.967,
0.368 and 0.258 seconds. Open times were 2.379, 1.493, 1.563 and 1.400
seconds. The TCG cold boot was still loading extensions after five minutes.
KVM and native OS 9 performance on this hardware remain unmeasured.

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

Stage the three builds from out/powerpc-lab/experimental. Use portable
ustar archives for BusyBox. Sparse tar extensions can change file names
on this CD. The tar command below uses macOS bsdtar.

    COPYFILE_DISABLE=1 tar --format ustar -czf - ppc ppcfp ppcfuse viewer classic fast fastfp fastfuse \
        test-fp check-fp.gz vmlinux | ssh "$G4" \
        'set -e; umask 077; d=$(mktemp -d /dev/shm/g4test.XXXXXX); cd "$d"; tar xzf -; echo "$d"'

In the printed directory, run `./test-fp` to compare builds, `./fastfp`
for the hardware helpers, `./fastfuse` for the combined helpers or `./fast`
for the previous control. Run one guest at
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

For a standalone hardware test, boot the matching experimental vmlinux and
live.gz with `console=ttyS0,38400 console=tty0 copland_live copland_kvm=1 classic=off`.
Only this opt-in grants the desktop account access to /dev/kvm.
Run `kvm-smoke`, then `classic kvm` for a cold boot from the read-only CD.
It uses only KVM, requests the host CPU and skips saved TCG state.
Use `classic 92` for the existing TCG snapshot. The experimental RAM
archive contains the PPC profile only. The earlier Photoshop-only CD cannot
activate KVM or load a replacement kernel over SSH.

The local nested KVM test progressed through OpenBIOS into Linux kernel
initialization. OS 9 remained at the firmware CD boot message across
five captures. A working OS 9 desktop and KVM throughput on the physical
G4 remain unverified.

The CD build pairs the same kernel configuration with two offb variants.
The nested check of the installed OS 9 disk launched KVM from the desktop
and showed OpenBIOS. A separate instrumented run recorded increasing disk
reads. No KVM OS 9 desktop result has yet been obtained.
