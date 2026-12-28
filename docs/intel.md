# Copland on Intel: MacBox as an app on a Linux PC

Status: idea and design only, not scheduled. No code has been written and
nothing has been built or tested for x86. This page records the design
discussion of 2026-12-22 so the work can start from it later.

Goal: an app that installs from a package on an ordinary x86-64 Linux
desktop (first target: pearOS, which is Arch Linux with a customised KDE
Plasma 6). It opens a Mac running System 7.5.3 in a window. The Mac reads
and writes the user's own files through the shared folder, as MacBox does
on a 68k Mac. Copland's own kernel, Linux and desktop are not part of it:
the host's desktop is. Modern Linux apps run beside the Macs.

## 1. What changes from the 68k MacBox

On a 68k Mac, MacBox runs Mac OS on the real CPU, and the kernel personality
([kernel-personality.md](kernel-personality.md)) handles A-line traps and
privileged instructions. On x86-64 the 68k CPU has to be emulated. Basilisk
II, which our core came from (`third_party/basilisk/`, imported from
kanjitalk755/macemu at d93287b5), has an interpreter (`uae_cpu`) and an x86
JIT for it. Both are GPL version 2 or later. Our copy dropped `uae_cpu`; it
would be imported again from the same commit and recorded in
[COPYRIGHT.md](../COPYRIGHT.md).

Our changes to the Basilisk core (about 1,800 changed lines against
d93287b5, most in `ether_unix.cpp`, `extfs.cpp` and `audio.cpp`) are
host-neutral or behind `#ifdef MACBOX`, so the same core files should serve
both builds. That is read from the diff, not yet compiled for x86.

| part | 68k MacBox | Intel MacBox |
|---|---|---|
| CPU | native, kernel personality | `uae_cpu` interpreter, then its x86-64 JIT |
| Basilisk core (`third_party/basilisk/src/*.cpp`) | ours | the same files |
| video, input | `video_fbdev.cpp` (frame buffer, evdev) or `video_desk.cpp` (Copland desktop) | SDL2 (upstream `video_sdl2.cpp`): a window under Wayland or X11 |
| sound | `audio_macbox.cpp` | SDL2 audio, which reaches PipeWire |
| shared folder | ExtFS on `~/Mac` | the same ExtFS code on a folder the user picks (default `~/Mac`) |
| clipboard | Remote Toolbox (`rtb_macbox.cpp`) | upstream `clip_unix.cpp` first; later Remote Toolbox over the desktop clipboard |
| printing | `print_macbox.cpp` to PDF | the same, saving into the shared folder |
| file dialogs | native dialogs over Remote Toolbox | the desktop's file chooser through the XDG desktop portal |
| snapshots, App Macs | `snapshot_macbox.cpp` saves native registers (`snapshot_asm.S`) | the CPU state is a C struct in `uae_cpu`, so saving it should be simpler; the snapshot format needs a CPU-kind field |
| sandbox | starts as root, then namespaces, Landlock, seccomp ([sandbox.md](sandbox.md)) | never root: Flatpak's sandbox or bubblewrap, plus Landlock and seccomp, which need no privilege. Same threat model, new set-up |
| NuBus passthrough | `nubus_pt.cpp` | see section 6 |

The kernel patches, `asm_support.S`, `fast_tp`, `pvsr`, the m68k assembly
fast paths and the Copland desktop stay 68k-only.

## 2. Stages

**Stage 1: a Mac in a window.** One `macbox` binary for x86-64 Linux:
Basilisk core, `uae_cpu`, SDL2 video and sound, and the shared folder.
Built by a plain Makefile in `macbox/x86/`, beside the m68k one in
`macbox/basilisk/`, from the same core sources. `uae_cpu` needs its
generated tables (`build68k`, `gencpu`; `gencomp` for the JIT) as build
steps. Start with the interpreter, then turn on the JIT. Package it as an
Arch PKGBUILD, which installs on pearOS directly.

**Stage 2: Copland's features.** Printing, Remote Toolbox and the shared
clipboard, snapshots and App Macs. Each App Mac gets a `.desktop` entry, so
it shows in the launcher and dock and starts from its snapshot in about a
second. Also the unprivileged sandbox, and a Flatpak beside the PKGBUILD
(a JIT runs inside Flatpak).

**Stage 3: Mac apps among Linux apps.** A "rootless" MacBox: track the
Mac's window list (by patching Window Manager traps) and give each Mac
window its own Wayland surface instead of one Mac screen. Export the Mac
menu bar to Plasma's global menu (DBus appmenu), so the menu bar at the top
switches between Linux and Mac apps. The Classic environment in Mac OS X is
the model. This is the most work and gives the most integrated result.

PowerPC (Mac OS 8.5 to 9) is a second engine, SheepShaver, which has its
own x86 JIT. It comes after stage 1 works with the 68k engine.

## 3. Desktop: KDE Plasma

pearOS is Arch Linux with a customised Plasma 6 and its own global menu, so
Plasma (KWin) is the desktop to integrate with. The Copland desktop stays
the desktop on 68k and PowerPC Macs, where Plasma is far too heavy.

## 4. What the user supplies

A Mac ROM file (the Quadra 650/800 ROM suits System 7.5.3 and later) and a
System disk image. The package contains neither, and nothing downloads
them. A first-run dialog asks for both. For most users this step will
matter more than installing the package.

## 5. Hardware

Any x86-64 Linux PC. Among Intel Macs the 2011-2015 MacBook Pro fits best:
Linux supports it well, it has Thunderbolt, and it has no T2 chip (2018 and
later need the t2linux patches). Earlier white MacBooks work for emulation
but have no fast external bus (section 6).

## 6. Hardware cards on Intel

NuBus passthrough ([nubus-passthrough.md](nubus-passthrough.md)) needs
memory-mapped card access and real interrupts.

- **USB3 is the wrong bus.** Every uncached read becomes a request and a
  reply over USB, roughly 100 µs, against about 1 µs on NuBus. Drivers that
  poll status registers would crawl, and interrupts would arrive late
  through an interrupt endpoint. Batched writes and a mirrored frame buffer
  could make a video or serial card usable; audio and DSP cards
  (Digidesign) would not be.
- **PCIe is the right bus**: Thunderbolt (2011 and later Intel Macs) or
  ExpressCard (2008-2011 MacBook Pros; the 17-inch kept it until 2011).
  The card's address window is mapped into the emulator and VFIO passes
  its interrupts, at about 1 µs.
- **PCI cards** from PCI Power Macs: off-the-shelf parts (a Thunderbolt
  PCIe enclosure and a PCIe-to-PCI bridge card), plus a slot layer in
  SheepShaver.
- **NuBus cards**: no bridge exists. It would be our own FPGA board on PCIe
  with 5 V level shifters presenting one or two slots; 10 MHz NuBus is easy
  for an FPGA. The slot-space and interrupt design of
  nubus-passthrough.md would carry over with the card behind a PCIe
  window instead of the Quadra's slot space.

## 7. Intel Mac OS X apps

- **Darling** (a Wine-like layer for macOS programs) runs command-line
  programs well; its GUI support is experimental. It is GPL version 3 (and
  APSL for the Darwin parts), so its code cannot be copied into Copland; it
  could only be started as a separate program.
- **A macOS VM under KVM** is the realistic route. Apple's licence for 10.7
  and later allows macOS VMs on Apple-branded hardware, which an Intel
  MacBook is; the 10.5 and 10.6 client licences did not (the Server
  editions did). The user supplies the installer. Separate windows would
  need an agent inside the guest that captures each window and sends it
  out, as Parallels Coherence does. 10.6 still has Rosetta, which would
  cover PowerPC OS X apps too; whether Rosetta works in a VM is unchecked.

## 8. Testing

Stage 1 can be developed in an x86-64 Linux VM or container; a QEMU or
Rosetta timing there is not a measurement of a real PC. The first real
target would be a 2011-2015 MacBook Pro running pearOS.
