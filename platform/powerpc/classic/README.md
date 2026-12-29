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
Nothing mounts or writes to the Mac's own disks. Each window uses a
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

The default is Mac OS 9.2.1 with the Photoshop 5 installer under KVM.
`classic kvm-92` runs the KVM check, then starts the same disks as the TCG
session. Without a machine state saved under KVM it boots them cold, which
takes about two and a half minutes. If the check fails it restores the TCG
snapshot instead. The second menu entry starts that snapshot directly. It
uses the 7450-tuned TCG build, including the floating-point helpers and a
32 MiB translation cache. The `kvm` and `kvm-hd` test profiles never switch
to TCG, so the two can be benchmarked separately. If their check or the
guest fails, the desktop stays available.

| Loaded archive | Commands available after closing the guest |
|---|---|
| Photoshop | `classic kvm-92` KVM session, `classic 92` fast TCG snapshot, `classic control` 16 MiB control, `classic kvm` read-only OS 9 CD |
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

### Loading test kernels without another disc

**KVM, lab root SSH on port 2222** adds `copland_root=1`. The init script
then starts a second SSH server on port 2222 that accepts the lab key for
root and refuses passwords. No other entry allows a root login. The RAM
image carries a static kexec 2.0.31 when `/work/kexec-ppc` exists in the
build volume. Build it from the kernel.org tarball (SHA-256 8a8f350d…22c31)
with `--host=powerpc-linux-gnu LDFLAGS=-static` and
`CFLAGS="-O2 -Wno-incompatible-pointer-types"`. Copy a kernel and a RAM
archive to /dev/shm, then run `kexec -l vmlinux --initrd=archive.gz
--command-line="$(cat /proc/cmdline)"` and `kexec -e`. This restarts Linux
and ends any Classic session. kexec has not yet been tried on the
Quicksilver. Mind the 768 MiB: the archive is held twice until the new
kernel starts, so close Classic first and prefer the small live.gz.

### Native video drivers

**9.2.1 + Photoshop 5 (KVM, native video drivers)** boots a third kernel,
`vmlinux-video`. It adds radeonfb, aty128fb, atyfb and nvidiafb to the
same configuration, for the Rage, Rage 128, Radeon and GeForce cards that
Apple fitted to AGP Power Macs. A native driver programs the card's own
palette registers, so it may show the Mac colours where offb does not.
offb remains for a card that none of them claims. This kernel has only
booted on QEMU mac99, whose VGA uses offb. No native driver has run on
a real card. It may choose another mode or leave the screen blank. SSH
still works in that case. DRM and AGP remain disabled, so there is still
no accelerated drawing. The **KVM, console palette fallback** entry
combines the default session with the option described above.

### Test sequence on the Quicksilver

1. Boot the default once. Check colours, USB input and the OS 9 window.
   Use `g4-info` to confirm the address and new SSH host key.
2. Close Classic, run `kvm-smoke` as mac and look for `ok` on every line,
   `KVM PASS` and `MAGIC PASS`. Then run `classic kvm-92` or `classic
   kvm` and check OpenBIOS, OS 9 startup, keyboard and mouse.
   This profile uses the locked CD. The kernel grants only the desktop
   user access to /dev/kvm when `copland_kvm=1` is on the command line.
3. For the installed system choose the MacBench desktop-only option.
   Run one guest at a time. Both cold launchers use the same clean disks
   with temporary writes. The `kvm` and `kvm-hd` launches never restore a saved CPU state.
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
For KVM see [Mac OS 9 under KVM](#mac-os-9-under-kvm). Native OS 9
performance on this hardware remains unmeasured.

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
It checks a guest multiply and an MMIO write of 42. Four more guests
cover the faults listed under [Mac OS 9 under KVM](#mac-os-9-under-kvm).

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

### FireWire disk

`G4_FIREWIRE=1` builds QEMU with the PCI card in
[platform/powerpc/firewire](../firewire/README.md). It needs
`g++-powerpc-linux-gnu` in the build image. Then, for a session that
starts cold:

    CLASSIC_FIREWIRE=/path/disk.img classic tcg-hd

`CLASSIC_FIREWIRE_BUS=auto` gives it the first device on this Mac's own
FireWire bus instead (`/dev/fw1` that one; root must first
`chown mac /dev/fw1`). `CLASSIC_FIREWIRE_DELAY` is the reserve of audio on
the way to the device in ms, 6 unless given.

`CLASSIC_FIREWIRE_WRITABLE=on` lets the Mac write to it. The saved states
cannot take the card. No PowerPC build has been made with it yet: the
sysroot was not in the build volume on 24 December 2026.

### Mac OS 9 under KVM

Mac OS 9.2.1 reached the Finder under KVM on the physical Quicksilver and
ran MacBench 5. Same 128 MiB test guest and disks as the TCG rows above,
`-accel kvm -cpu host`, one run each, with the original guest paused.

| MacBench 5 | Combined FP helper, TCG | KVM |
|---|---:|---:|
| Processor | 72 to 75 | 1028 |
| Floating Point | 36 | 1517 |

The kernel on the current disc cannot run that guest unaided. Four faults
in Linux 6.18.68 Book3S PR stopped or corrupted it. `kvm-classic-guest.patch`
corrects them and `kvm-smoke` has one small guest for each.

* The nanokernel loads a positive and then a negative count into the
  decrementer to interrupt at once. A real 7450 raises the exception when
  the top bit goes from 0 to 1. KVM armed a timer for up to 129 seconds.
  The guest sat in the idle task after the grey screen.
* Reads of THRM1 and THRM2 returned zero. A loop that waits for a finished
  temperature comparison never ended, with interrupts off, late in startup.
  KVM now completes each comparison against a fixed 40 degrees.
* KVM treats a supervisor whose r1 equals the critical word of the magic
  page as being in a critical section and holds back interrupts. The word
  is zero for a guest that never mapped the page. The idle task rotates
  its registers, so r1 is often zero.
* On an alignment interrupt the 32-bit host rebuilt DAR by hand for four
  opcodes. Others, such as stmw and lfdu, got DAR 0. The nanokernel then
  emulated the access at the wrong address and the Finder hung. KVM now
  passes on the address the CPU recorded.

The scores come from the unpatched kernel on the current disc. A private
development build of QEMU rewrote the two decrementer sequences and the
thermal loop in guest memory while it booted. It had no remedy for the
alignment fault, which hung a later session. With the patched kernel
`kvm-smoke` passes on an emulated G4. An emulated host completes the
unaligned store without a fault, so that case only tests a real G4.
On the Quicksilver with the current kernel `kvm-smoke` fails the four
new cases, as expected. The patched kernel has not yet run on the
Quicksilver. Boot the rebuilt disc and run `kvm-smoke` first.

`kvm-pr-fewer-exits.patch` goes on top and removes exits that need no
work from the host.

* KVM cleared all 16 shadow segment registers whenever the guest changed
  MSR PR, IR or DR, which the nanokernel does on every exception and rfi.
  Each segment touched afterwards cost an exit. KVM now keeps one set for
  each of the eight modes and swaps them. A guest mtsr or mtsrin drops
  that segment from every set, and a flush of the VSID pool drops them
  all. A guest with the magic page still starts each mode empty. When KVM
  maps a page it now also points the segment at the host VSID it mapped
  under. Without that, a segment left on a host VSID that the sid map had
  given to another guest VSID faulted on the same page forever; the
  unpatched kernel hangs that way in the sid map collision case below.
* Every BAT write flushed all shadow pages and all segments, so the guest
  refaulted its whole working set after each address space switch. KVM
  now notes the BATs at the first write and compares them at the next
  guest entry with translation on. Only a BAT that ended up different is
  flushed, and only the pages in its old and new block. Shadow pages are
  kept in lists by 1 MB of effective address, so that flush visits only
  the pages cached in the block, not the whole cache.
* After an emulated instruction that cannot write r14 to r31, KVM no
  longer reloads them: rfi, mtmsr, mtsr, mtsrin, mtspr, tlbie, tlbsync,
  eieio, dcba and dcbz, and mfmsr, mfspr, mfsr and mfsrin into r0 to r13.
  Only on 32-bit hosts without paired singles. This saves loads, not
  exits.

What a BAT change costs depends on how the nanokernel switches address
spaces. A QEMU TCG plugin followed its BAT writes while Mac OS 9 booted
to the Finder, sat idle and then opened a Finder window (about 290 s,
not committed). It saw 19,078 write sequences, all with IR and DR off,
each BAT written as upper 0, lower, upper. 6,761 of them (35%) left
every BAT as it was and now flush nothing. The others changed 4 BATs
each on average; the first 114 sequences, the ones the plugin logged in
full, each turned IBAT and DBAT 0 and 1 on or off together: 4 MB at
0xffc00000 and 1 MB at 0x68000000. Such a switch now makes four range
flushes over 10 of the 1 MB lists and drops only the shadow pages cached
in those 5 MB; the DBAT flush finds the lists the IBAT flush has already
emptied. The old code flushed on each of the 12 BAT writes of a switch,
changed or not: 12 walks of the cache, the first of which dropped every
shadow page, and 12 flushes of all segments. A BAT the guest writes with
translation on is flushed at the next guest entry, before the next
instruction runs. The lists cost 16 KB per vCPU and 8 bytes per cached
page on a 32-bit host, and one list insert and delete per mapping.

The G4's kvmstat logs of the unpatched kernel show 33,000 to 35,000
shadow page faults a second (`sp_storage` plus `sp_instruc`) in the
phases at about 425,000 exits a second, and none in the quiet phases.
A TCG plugin counted about 2,600 address space switches a second with
the MacBench window idle. If the faults all come from the BAT flushes,
that is about 13 per switch. Neither plugin run is the load the G4
figures come from, and host CPU time on the G4 has not been measured.

`kvm-smoke` checks values read through the page table and BATs while it
switches modes, writes segment registers in one mode and uses them in
another, rewrites DBATs and an IBAT as the nanokernel does (in real
mode, and with translation on while running translated code), runs user
mode with a segment the supervisor rewrites, wraps the 2048-entry host
VSID pool, and gives two segments one VSID after a sid map collision. It
prints KVM exit counters per loop iteration, or in all for the last two
cases. Nested on Homebrew QEMU 11.1.2 (`-M mac99,via=pmu -cpu G4`), all
cases pass with the patch. Without it the sid map collision case hangs
until the 120 s timeout and every other case passes:

| Exits per iteration | Without | With |
|---|---:|---:|
| Mode switches: all / storage faults | 10.0 / 4 | 6.0 / 0 |
| Segment register in another mode: all / storage faults | 6.1 / 2 | 5.0 / 1 |
| BAT rewrites: all / storage / instruction faults | 98.5 / 21 / 50 | 33.1 / 4 / 2 |
| User and supervisor segments: all / storage faults | 11.1 / 4 | 9.0 / 2 |

Kernels with one part of the patch taken out each fail a case:

| Taken out | Fails |
|---|---|
| VSID pool flush of the other modes' segments | host VSID pool wrap |
| Segment write in map page | sid map collision (hangs) |
| mtsr dropping the segment from the other modes | segment register in another mode, user and supervisor segments |
| BAT flush at guest entry | BAT rewrites (with translation on) |
| BAT flush after a change made in real mode | BAT rewrites (in real mode) |
| r14 to r31 reloaded after an mfspr into them | mode switches |

Exit counts carry over to the G4; nested timings do not. The patch has
not yet run on the Quicksilver, so its effect on MacBench and on host CPU
time is unmeasured.

A machine state saved by QEMU under KVM restored in 12 seconds on the
Quicksilver and the guest carried on. The launcher restores a state named
`kvm` from `out/powerpc-lab/photoshop5/92kvm` when the build finds that
file. Save it on the Quicksilver itself with the patched kernel, since
the state records the host CPU. Start from a copy of `92` without its
TCG state (`qemu-img convert -O qcow2 92 92kvm`). Boot it with every
machine option that `classic kvm-92` passes, including `-nic none`, and
add only a monitor. Use `-cpu host` without the magic page, as
`CLASSIC_MAGIC=0 classic kvm-92` runs, so that one state serves sessions
with and without it. Check that `CLASSIC_MAGIC=0 classic kvm-92` restores
it without the warning `magic-page is off, but the state has a live
page`; with that warning the state was saved with the page on and the
comparisons below are not valid. A state saved with other devices does
not load. Open
the Photoshop 5 folder and issue `savevm kvm`. Restore it once with the
launcher before packing it, since a failed restore has no TCG fallback.
A guest that idles in the Finder keeps one host CPU busy under KVM, as it
does under TCG.

A second cold boot scored 1010 on Processor. One run from a restored state
scored 578 on Processor and 996 on Floating Point. That run also used a
later development build of QEMU, which failed to cold-boot the same disk,
so the cause is open. Run MacBench in a restored guest and compare it with
a cold boot before a saved state goes on a disc.

The nested test still cannot show an OS 9 desktop. Each firmware disk
read leaves the emulated KVM guest, and OpenBIOS did not finish loading
the system within ten minutes.

The CD build pairs the same kernel configuration with two offb variants.
The nested check of the installed OS 9 disk launched KVM from the desktop
and showed OpenBIOS. A separate instrumented run recorded increasing disk
reads.

### The KVM PR magic page

`kvm-pr-magic-page.patch` lets QEMU set the KVM PR magic page for a guest
with no paravirtual code. It is a page of the vCPU's registers that the
guest reads and writes without leaving the guest. On their first trap
KVM rewrites the nanokernel's `mfmsr`, and its `mfspr` and `mtspr` of
SPRG0-3, SRR0/1, DAR and DSISR, into loads and stores from the page.
`qemu-kvm-magic-page.patch` gives every QEMU that the build makes the CPU
property for it:

    -cpu host,magic-page=0xffffc000

`magic-patch` lists the real-mode ranges KVM may patch, in hex. The
default `f10000-f28000+:0-3000` fits Mac OS 9.2.1 with 128 MB; `+` marks
the range whose first patch turns the page on, and `none` patches
nothing. At a reset QEMU turns the patched words in the ranges back into
the original instructions before the firmware runs; a part of a range
that is not RAM holds none and is skipped. If it cannot undo them, or
cannot make a loaded page live again, QEMU stops with a message rather
than run patched code without the page. The property takes one vCPU, as
mac99 has. A state saved while the page is on carries it and loads only
under KVM with a kernel that has the page. TCG refuses that state, and
the property, with a message. A state saved without the page loads
anywhere, as before.

The undo finds patched words by their encoding, so an original word in
a range that equals a replacement would be changed too. The scan of a
Mac OS 9.2.1 boot found no such word for pages 0xffff8000 and 0xffffd000
in either default range; 0xffffc000 has not been checked that way, so
this remains a small risk until a dump of the ranges is checked for its
encodings (`lwz` or `stw` with displacement 0xc0xx and RA = 0).

`classic kvm`, `kvm-hd` and `kvm-92` start with the page. The launcher
first runs `kvm-smoke --magic`. A kernel that fails only those cases
starts KVM without the page and prints one line that says so; only a
failure of the core cases means no KVM. `CLASSIC_MAGIC=0` leaves the page
off, for comparisons, but a state saved with the page on still restores
it: QEMU then warns `magic-page is off, but the state has a live page`.
The launcher never gives a state saved under KVM to TCG.
`CLASSIC_PROBE_TIMEOUT` bounds each probe, 20 seconds unless given. An
emulated G4 needs several minutes. The probe tests the kernel, not QEMU:
with `CLASSIC_PPC` set to a QEMU without `qemu-kvm-magic-page.patch`,
QEMU rejects the property and the session fails, so set
`CLASSIC_MAGIC=0` with such a QEMU.

`kvm-smoke` runs the core cases and then the magic page cases. It exits
1 if a core case fails and 2 if only magic page cases fail. `--core` and
`--magic` run one group. `kvm-smoke time [N]` is not a test. It times N
(10^6 unless given) trapped and N patched `mfsprg` in timebase ticks.

`test-g4-kvm.sh` also runs `kvm-magic-test` with the firmware
`kvm-magic-fw.S`. It checks patching, a save and restore into the same
page, into another page and into a QEMU without the property, the reset
after each, the undo in the vectors' range after a range that runs past
the end of RAM (a second build of the firmware, `kvm-magic-fw-low.elf`),
a decoy word outside the ranges that no reset may change, the
`magic-patch` ranges, and TCG refusing the state and the property. Any
`KVM PR magic page:` error from QEMU fails it. An archive without
`/opt/classic/ppc` skips it. Give the script a kernel without the patch
as a third argument for a second boot, in which the property must stop
QEMU.

Nested on the M1 (Homebrew QEMU 11.1.3, `-M mac99,via=pmu -cpu G4`),
`kvm-smoke` passes every case. Its old cases keep their exits per
iteration. A loop of the 17 patched forms compares the page with
trapping:

| Exits per iteration | Without patching | With |
|---|---:|---:|
| 17 SPRG, SRR, DAR, DSISR and MSR accesses: all / emulated | 17.31 / 17.00 | 0.00 / 0.00 |

Mode switches with the page on still take 6.0 emulated exits and no
storage fault. Kernels with one part of the patch taken out each fail:

| Taken out | Fails |
|---|---|
| No critical section for a host page | timer interrupt with r1 = 0 and the page |
| Segment sets kept with a host page | mode switches with the page (4 storage faults) |
| Map hypercall refused | map hypercall refused |
| Flush when QEMU sets the page | turning the page off (both cases), RAM under the page dropped at SET |
| Flush when a trap turns the page on | RAM under the page dropped at activation |
| Data translation test (split real mode) | allow list bounds |
| Range test | allow list bounds and five other cases |
| Word comparison | changed word is not patched |
| Page off until the first patch | armed page, a range without ACTIVATES |
| Activation only by a patchable trap | armed page |

Taking out the PR test of the patch path fails nothing. A user-mode trap
never reaches that path, so the test is a second guard. The rows come
from the kernel of the commit that added each part.

The next checks used QEMU 7.2.20 for PowerPC inside the nested guest,
with stand-in empty disks and no Apple software:

| Check | Kernel with the page | Kernel without it |
|---|---|---|
| `kvm-magic-test` | 15 checks pass | both checks pass |
| `classic kvm` | KVM, `magic-page=0xffffc000` | KVM, no page, one warning |
| `CLASSIC_MAGIC=0 classic kvm` | KVM, no page | KVM, no page, no warning |
| `classic kvm-92`, KVM probe failing | TCG with `92` and its TCG state | not run |
| TCG forced with `92kvm` (an edited copy of the launcher) | refused | not run |

`kvm-smoke time 20000` measured 19,000 to 42,000 timebase ticks (25 MHz)
per trapped `mfsprg` and 8 to 9 per patched one in two nested runs on a
busy host. That shows the patch at work, not what a G4 gains.

The G4 sequence is in
[Queued G4 runs](../../../docs/powerpc-kvm-profile.md#queued-g4-runs).
Nothing here has run on the G4, and Mac OS 9 has never run with the page.

### Where the time goes under KVM

The 1028 against an unmeasured native score is analysed in
[docs/powerpc-kvm-profile.md](../../../docs/powerpc-kvm-profile.md): an
instruction profile of Mac OS 9 and MacBench under QEMU TCG
([tools/ppc-privprof](../../../tools/ppc-privprof/README.md)), how it
matches the G4 kvmstat counters, ranked candidates (magic-page
paravirtualisation of the nanokernel first), what QEMU can and cannot
predict, and the experiments to run when the G4 is available again. Those
figures are estimates until measured on the G4.
