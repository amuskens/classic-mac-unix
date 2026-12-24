# Supported hardware

Decided 2026-12-17. The target is the **higher-end 68k Macs: the SE/30, the
Mac II series and the Quadras**. The LC II (10 MB maximum) is optional: it is
kept in mind, but it no longer blocks features, and it may end up unsupported.
Stability and security features win over fitting the smallest machine. The
ext4 root (about +380 KB of kernel, see [filesystem.md](filesystem.md)) is the
first decision made under this rule.

Nothing has run on real hardware yet. "Emulated" means QEMU `q800`, Snow
(SE/30, IIcx) or MAME, as noted.

## Requirements

- **A 68030 or 68040 with an MMU.** Linux needs paged memory. A 68020 is
  enough only with a 68851 PMMU fitted.
- **32-bit addressing.** The SE/30, II, IIx and IIcx ROMs are not 32-bit
  clean, so Mac OS on those machines needs MODE32 or the 32-bit System
  Enabler before Penguin starts Linux. macbox runs its own 32-bit-clean ROM
  whatever the host machine is, so this affects only the boot path.
- **An FPU is expected.** The 68030 machines have a 68881/68882. On machines
  without one (68LC040 Quadras, a IIsi without the FPU card, the LC II) Linux
  programs that use floating point rely on the kernel's FPU emulation
  (`CONFIG_M68KFPU_EMU`). That path is not tested yet. Mac programs are
  affected too: MacBox tells its Mac that an FPU is present, so on these
  hosts the Mac's FPU instructions also go to the kernel emulator, which
  does not implement sine, cosine, tangent, log or exp. See "FPU" in
  [duo-230.md](duo-230.md).
- **RAM.** The kernel is about 3.3 MB today (3.7 MB with ext4). The full
  minimum has not been measured. Plan on 16 MB or more for one Mac, and 32 MB
  or more for several Macs or snapshots. The SE/30 and most of the II series
  take up to 128 MB.
- **Storage:** a SCSI disk or a BlueSCSI. The boot disk holds a Mac OS
  partition with Penguin and a Linux partition (see `docs/disk-boot.md`).

## Machines

| machine | CPU / FPU | max RAM | built-in video | notes | status |
|---|---|---|---|---|---|
| Quadra 610 | 68040 or 68LC040, 25 MHz | 68 MB | DAFB | same chip family as QEMU `q800` (DAFB, SONIC, ESP) | **primary dev box**; emulated in QEMU |
| IIcx | 68030 16 MHz + 68882 | 128 MB | none (NuBus card) | 3 NuBus slots; needs MODE32 | **030 reference machine**; kernel boots in Snow |
| SE/30 | 68030 16 MHz + 68882 | 128 MB | 1-bit 512×342 | one 030 PDS slot; needs MODE32; the desktop must work in 1-bit | target; kernel boots in Snow |
| IIx | 68030 16 MHz + 68882 | 128 MB | none (NuBus card) | IIcx board family; needs MODE32 | target, untested |
| IIci | 68030 25 MHz + 68882 | 128 MB | onboard (RBV) | 32-bit-clean ROM | target, untested |
| IIfx | 68030 40 MHz + 68882 | 128 MB | none (NuBus card) | serial, floppy and ADB sit behind I/O processors (IOPs); check Linux support before promising it | target, untested |
| IIsi | 68030 20 MHz, FPU optional | 65 MB | onboard | FPU only via the PDS adapter card | target, untested |
| IIvx | 68030 32 MHz + 68882 | 68 MB | onboard | | target, untested |
| Other Quadras and Centris (605, 650, 700, 800, 900, 950, Centris 610/650) | 68040 or 68LC040 | varies | onboard | the 900/950 use IOPs like the IIfx; the 660AV/840AV have extra AV hardware not covered yet | target, untested |
| Mac II | 68020 + 68881 | 8 MB (68 MB with the FDHD upgrade) | none (NuBus card) | **only with a 68851 PMMU or a 68030 upgrade card**; needs MODE32 | conditional |
| LC II, Classic II | 68030 16 MHz, no FPU | 10 MB | onboard | 10 MB limits what fits; no FPU | optional, may be dropped |
| PowerBook Duo 230 | 68030 33 MHz, no FPU | 24 MB | 640×400 grey LCD, up to 16 greys | keyboard and trackball go through the power manager and need `CONFIG_ADB_PMU`, which the build leaves out; no sound, battery reading, sleep or backlight control; see [duo-230.md](duo-230.md) | experimental; studied from source only, untested |
| Mac Plus, SE, Classic, LC, PowerBook 100 | 68000 or 68020 without an MMU | | | no MMU, so no Linux | not supported |

The 68000 PowerBooks are not a target. Of the 68030 PowerBooks, only the
Duo 230 has been studied, and only from source: see [duo-230.md](duo-230.md)
for what is expected to work and a first-boot checklist. Its figures in the
table above are from memory and not checked against Apple documentation.
The other Duos have the same kernel model entry and were not studied
further. The PowerBook 140, 145, 160, 165, 170 and 180 families (not the
150) use an older power manager type that the 6.18 kernel's driver does
not handle.

## Test machines

The real test machines are a Quadra 610, a IIcx and an LC II. Emulators stand
in until real-hardware testing starts: QEMU `q800` for the Quadra, Snow for
the SE/30 and IIcx (`docs/se30-boot.md`), and MAME `maciicx` / `macqd610` for
card tests (`docs/cards.md`; needs ROM dumps the user supplies).

## What this means for the design

- **Memory is no longer the main limit; speed on the 68030 machines is.** The
  paravirtual speed-ups for the 68030 (hot SR sequences, a fast A-line path)
  matter more than squeezing the kernel.
- **1-bit and 8-bit screens both matter.** The SE/30 is 1-bit, and the
  native desktop (`docs/desktop.md`, in progress) must handle 1-bit as
  well as 8-bit.
- **Built-in video** (RBV on the IIci, the IIsi/IIvx onboard video, DAFB on
  the Quadras) and NuBus cards are covered in `docs/cards.md`.
- **RAM with built-in video on the IIci and IIsi.** The RBV frame buffer
  sits at physical 0 in bank A, so Penguin loads the kernel at the start
  of bank B and Linux cannot use bank A at all (it maps RAM only from
  the kernel up). `patches/kernel/0202` says so in one boot line:
  `Mac: 4096K of RAM below the kernel at 0x04000000 cannot be used. ...`
  On a IIci put the smaller SIMMs in bank A, or use a NuBus video card
  with no monitor on the built-in port; on a IIsi expect to lose bank A.
  Not yet seen on a real IIci or IIsi.
- **A frame buffer in main RAM** (Classic II): 0202 reserves the pages of
  the screen when Penguin's frame buffer address lies inside a RAM chunk
  (`Mac: frame buffer at ... is in RAM, ... reserved`), so the page
  allocator never hands them out. Whether Penguin already leaves the
  screen out of its chunks is not known; then the check does nothing.
- **`mac_ram=`** is capped at the RAM Mac OS reports when that is more
  than what Penguin mapped at 0 (`Mac: mac_ram=...K is more than the ...K
  Mac OS reports`), so a mistyped size cannot point the kernel at missing
  RAM.
