# MAME Quadra 610: a second 68040 emulator

QEMU `q800` is the only 68040 Mac emulator this project boots today. This
page covers MAME's Quadra 610 (`macqd610`) as a second one: how to set it
up, how far it gets, and what it could add. Status on 2026-12-22: **MAME
does not reach the Happy Mac on this host**. Every MAME 68040 Mac needs
a small microcontroller ROM that is not available locally (see
[Blocker](#blocker-the-adb-transceiver-rom)).

## Setup

```sh
brew install mame                 # Homebrew bottle, 0.289 when tested; do not build it
tools/mame/run-quadra.sh --check  # build the ROM path and the disk clone, print the command
tools/mame/run-quadra.sh          # window, 64 MB, out/quadra-hda-main/HD30_512.hda
```

`tools/mame/run-quadra.sh` does the following:

- It finds the Quadra ROM by CRC in `images/quadra.rom` or
  `images/mame/roms/macqd610/`. In a worktree it falls back to the main
  checkout's `images/`. It then links the ROM into a ROM path outside the
  repository, `~/copland-test/mame/roms/macqd800/`. That folder holds the
  parent set of `macqd610`, so MAME looks there for all its clones. Set
  `COPLAND_MAME_WORK` to use another folder.
- It clones the disk copy-on-write (`cp -c`) to
  `~/copland-test/mame/disks/NAME-work.hd` and never writes the original.
  `--keep` reuses the clone. `--chd` converts the clone to CHD with
  `chdman createhd`. MAME's hard disk device also takes the raw image
  (`.hd`), so the conversion is optional.
- It attaches the disk as SCSI ID 0 (`-scsi:0 harddisk -hard1`) and runs
  in a window with sound off.
- Test options: `--seconds N` (`-seconds_to_run`), `--nothrottle`,
  `--snap N` (a PNG every N emulated seconds, in `~/copland-test/mame/snap/`),
  `--pc N` (prints the 68040 PC), and `--serial FILE` (the modem port,
  Linux `ttyS0`, through a null modem to a file).
- `--low-power` runs MAME under `taskpolicy -b` and `nice 20`, for use on
  battery.
- `--machine` takes `macqd650`, `macqd800`, `macct610` or `macct650`, which
  share the ROM. Pass anything after `--` to MAME unchanged.

### Matching the owner's ROM

| file | CRC32 | SHA1 | MAME |
|---|---|---|---|
| `images/quadra.rom` (1 MB) | `4e70e3c0` | `f2a9ce38…942ac5` | `f1acad13.rom`, BIOS `default` ("Version 23F2") of `macqd800` and its clones `macqd610`, `macqd650`, `macct610`, `macct650` |
| `images/mame/roms/macqd610/f1a6f343.rom` | `3318a935` | `031f13bf…77297a79` | BIOS `original` (23F1), same sets |
| `342s0440-b.bin` (1 KB) | `cffb33eb` | | **not present** |

Check with `mame -listroms macqd610` and `mame -rompath … -verifyroms macqd610`.

## Blocker: the ADB transceiver ROM

MAME 0.289 emulates the Quadra 610/650/800 ADB transceiver (`adbmodem`,
`src/mame/apple/adbmodem.cpp`) at the chip level. It is a PIC1654S
running Apple's 1 KB firmware, `342s0440-b.bin`. The other 68040 Macs
need similar dumps: the Quadra 700 needs the same file; the Quadra
900/950 need `344s0100`/`341s0850`/`341s0851`; the 605, 630 and LC 475
need the Cuda ROM `341s0060` and others. None of these is on this host. A
search of the home folder for a 1 KB file with CRC `cffb33eb` found
nothing, and the project does not download Apple firmware. MAME will not
start a machine with a required ROM missing.

If the owner supplies their own dump, put it in
`images/mame/roms/macqd610/342s0440-b.bin` (gitignored) and the script
uses it. This setup has not been run with the real file.

### What the stand-in gets to (`--stub-adb`)

With `--stub-adb` the script puts a blank 1 KB file in a second ROM
folder. MAME warns "WRONG CHECKSUMS" and runs. The PIC then executes
NOPs and never clocks the VIA shift register. Results with
`out/quadra-hda-main/HD30_512.hda` (a clone), 8 MB and 64 MB, about 85-92%
of real time on battery:

| step | result |
|---|---|
| ROM runs, video up | yes: black, then the grey desktop pattern by 10 s with 8 MB, by 30 s with 64 MB |
| RAM test | passes. With 64 MB it is still in the ROM's march test (`$408477E6`-`$40847890`) at 12 s; with 8 MB it is done before 15 s |
| ADB start-up | hangs at `$4080A870`, waiting on bit 5 of `$15D(A3)` (ADB busy) for a transaction the transceiver never completes |
| with the Lua release (`ADB_KICK=1`) | gets past that loop, then hangs at `$4080AB2E` in the ADB device-table set-up after `_ADBOp` (`$A07C`), at 90 s |
| chime, Happy Mac, Mac OS, Penguin, Linux, Copland desktop, MacBox | **not reached**; the screen stays grey with no cursor |

Releasing every ADB wait from Lua is not worth doing: Mac OS uses ADB
throughout. Without the real dump, the way forward is a small GPL
firmware for the PIC1654S that clocks the VIA shift register and answers
every command with "no device". The protocol is the one in Linux's
`drivers/macintosh/via-macii.c` and in the pin notes in MAME's
`adbmodem.cpp`. That is a separate project of perhaps a day, and it would
also leave the emulated Mac with no keyboard or mouse.

## What MAME's 68040 is and is not

From MAME's `src/devices/cpu/m68000/m68kcpu.cpp` (Musashi-derived), as
read on 2026-12-22:

- **Timing.** The 040 has its own per-opcode cycle table (`m68ki_cycles[5]`).
  The exception table's 040 entry is marked "TODO: these values are not
  correct", and a MAME wiki note says MAME's 040 opcode timing is close
  to the 030's, while the real 040 is much faster. It is
  instruction-count timing with no pipeline, no bus timing and no cache
  hits or misses. It is not cycle-accurate.
- **Caches.** There is no 040 data cache and no model of the 4 KB
  instruction cache's contents. `CACR`/`CAAR` are stored, and `CINV`/`CPUSH`
  do not need to act on anything. A stale-instruction bug of the kind seen
  on the real Quadra (code written through the data side and run before a
  `CPUSH`/`CINV`) **cannot reproduce in MAME**, just as in QEMU.
- **MMU.** The 040 PMMU is modelled: table walks, ATC, the transparent
  translation registers `ITT`/`DTT`, which are consulted even with the
  MMU off. This is a separate implementation from QEMU's, so it is useful
  as a second opinion on MMU and fault-frame behaviour. Examples are
  access-error frames, `MOVES`, `PTEST`/`PFLUSH`, and the Linux 040 page
  tables.
- **Machine.** The emulation is chip-level: DAFB video, the IOSB/PrimeTime
  I/O, the NCR 53C96 SCSI, SWIM2 floppy, a real ROM boot, the ADB
  transceiver as a PIC, and NuBus slots C-E. This is closer to the real
  Quadra than QEMU's `q800`, whose devices were written partly to match
  what Linux and Mac OS do. MAME rates the machine "imperfect, good
  emulation".

## Compared with QEMU and Snow

| | QEMU `q800` | MAME `macqd610` | Snow |
|---|---|---|---|
| CPU | 68040, TCG (JIT); no cycle timing, no caches | 68040 interpreter; table timing, no caches; PMMU modelled | 68000/68020/68030; cycle timing matches a real SE/30 to about 5% (snow-bench.md). **No 68040** as of v1.3 |
| Mac model | Quadra 800-like, devices partly written to fit Linux | Quadra 610/650/800, Centris, chip-level | Plus, SE, Classic, II, IIx, IIcx, SE/30 |
| Speed on this Mac | many times real time | about 90% of real time with throttling on | about real time for an SE/30 |
| Boots Copland here | yes (ROM boot and `-kernel`) | no: ADB ROM missing | SE/30 images, yes |
| Useful for | everyday 040 tests, the overnight runs | a second opinion on MMU, SCSI, DAFB and ROM behaviour once the ADB ROM is there | 030 timing and benchmarks |

In short, no emulator in 2026 is cycle-accurate or cache-accurate for the
68040 on a Mac. WinUAE, and Previous (a NeXT emulator built on WinUAE's
CPU core), model 040 caches and the MMU more closely than MAME or QEMU,
but they emulate Amigas and NeXTs, not Macs. Moira is cycle-exact on the
68000/010 only. For cache-coherency bugs such as the stale-instruction
crash, the real Quadra 610 is still the only test.

## Running heavier tests (M1 or mains power)

On battery, keep runs short and use `--low-power` (MAME uses a whole core).
On the M1 or on mains power, after the ADB ROM is in place:

```sh
tools/mame/run-quadra.sh --nothrottle --seconds 600 --snap 30 \
    --serial out/mame-quadra/serial.txt
```

Only one emulator benchmark may run on a machine at a time (CLAUDE.md).
MAME timings are emulated time. They are not measurements of a real
Quadra.
