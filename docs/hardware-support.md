# Supported hardware

The target, decided on 2026-12-17, is the higher-end 68k Macs: the SE/30,
the Mac II series and the Quadras. Stability and security win over fitting
the smallest machine.

This page was rewritten on 2026-12-24 for a 68030 beta. It follows an
audit of the source, the docs and the emulator runs (saved on the build
Mac as `out/hw-030-audit.json`, which git does not track). Each model has
an evidence level and a date.

**State on 2026-12-24.** No 68030 Mac has run Copland on real hardware.
The portable kernel (68030 and 68040 in one image) has never booted on any
real Mac. The Quadra 610 runs the separate quadra profile, which leaves
68030 support out. The only 68030 runs are in Snow's SE/30. Until one real
68030 Mac reaches the desktop, call the 68030 work an experiment, not a
beta.

## Fixes on open branches

The audit found problems that can be fixed without hardware. These
branches carry the fixes; the State column says which have merged (as of
2026-12-28). `tools/ram-floor-test` has not been started. Until a branch
merges, its problem is still in the image, and the notes below still
apply.

| Branch | State | What it changes |
|---|---|---|
| `tools/beta-rom-import` | merged (#169) | A beta image without the owner's Mac ROM. At first boot it imports the tester's own ROM file. |
| `kernel/bounded-scc-waits` | merged (#159) | Serial output stops waiting for a serial chip that never empties. Today the boot can hang there (IIfx, Duos, a dead serial chip). |
| `kernel/panic-to-text-console` | merged (#160) | A kernel panic under the desktop shows on the screen. Today the screen just freezes. |
| `kernel/mac-memory-checks` | open (#161) | A clear kernel line when RAM is lost below the first memory chunk, and checks for a frame buffer inside RAM. |
| `kernel/macfb-030-fixes` | open (#162) | macfb fixes for 68030 models from the audit (onboard video, models missing from macfb, bad boot data). The boot console uses the nearest standard colours on cards with no palette writer. |
| `kernel/rtc-class` | merged (#163) | A clock set in Linux is kept; the Mac's time zone is taken into account. |
| `kernel/030-config-gaps` | merged (#164) | Without an FPU, sine, log and the other missing functions stop the program (SIGILL) instead of giving a wrong answer. No NuBus poll on Macs without slots. PDS Ethernet and the PowerBook 150's IDE are not in it. |
| `macbox/030-bus-error-frame` | merged (#149) | On a 68030, a bus error in one Mac program should end that program, not the whole MacBox. |
| `macbox/fbdev-slack-24bpp` | merged (#150) | Full-screen MacBox: room after the frame buffer, and 24-bit screens. |
| `macbox/no-sound-without-pcm` | merged (#151) | Where there is no sound device (every 68030 Mac), MacBox installs no Mac sound driver and spends no time on sound. |
| `desktop/low-depth-and-memory` | merged (#152) | Less desktop memory at Thousands and Millions; screen blanking on fixed palettes. |
| `desktop/grey-display-detect` | merged (#153) | More grey panels get the grey palette, and two boot words choose grey or colour by hand. |
| `desktop/startup-disk-duo-dock` | merged (#154) | Startup Disk works on a docked Duo. |
| `tools/serial-console-38400` | merged (#165) | One serial speed, 38400, for the kernel and the login. Today the login answers at 9600. |
| `tools/trusted-diagnostic-cmdlines` | open (#166) | A few diagnostic command lines that keep the desktop. Today any change to Penguin's line turns the desktop and MacBox off. |
| `tools/empty-cmdline-notice` | merged (#167) | Boot Linux's 24-bit alert names the SE/30, II, IIx and IIcx and says when MODE32 is needed. The on-screen notice for an empty command line is still open. |
| `tools/copland-report` | open (#168) | `copland-report`: one command that writes a hardware report a tester can send back. |
| `tools/ram-floor-test` | not started | Not started. Planned: the RAM floor of the portable image at 10 MB, measured in QEMU and Snow ([universal-image.md](universal-image.md)). |

## Evidence levels

- **Real**: ran on that model, on real hardware.
- **Emulated**: ran in an emulator of that model. Snow's SE/30 is the only
  68030 emulator used so far. QEMU's `q800` is a 68040. An emulator run is
  not a result on a real Mac.
- **Source**: read in the source only. Nothing has run.

## The beta table

"Wave" is the order to invite testers (see "Beta waves" below). "Out"
means keep the model out of the beta.

| Model | CPU and FPU | Evidence | Verdict | Wave | What to know |
|---|---|---|---|---|---|
| Quadra 610 (reference) | 68LC040 or 68040 | real, quadra profile only, 2026-12-22 | works on the quadra profile; the portable kernel has never run on it | 0 | Run one night on the portable card before the beta. The SCSI pseudo-DMA timeout is still open ([known-issues.md](known-issues.md)). |
| SE/30 | 68030 16 MHz, 68882 | emulated (Snow), 2026-12-21 | probably works, desktop only | 1 | Needs MODE32 and 16 MB. At 8 MB it stays on the splash screen. Above 8 MB in 24-bit mode Penguin loses the command line. MODE32 has never run. Its ROM is not 32-bit clean, so no MacBox. The Snow desktop run used a test kernel with the command line built in. |
| IIx, IIcx | 68030 16 MHz, 68882 | source, 2026-12-24 | probably works, desktop only | 0 (owner's IIcx), then 1 | As the SE/30: MODE32, 16 MB, no MacBox. Video from a NuBus card only. Snow has no video card ROM on the build Mac, so the IIcx has never run, even in an emulator. The owner's IIcx and its RasterOps card have never booted Copland. |
| IIci | 68030 25 MHz, 68882 | source, 2026-12-24 | partly broken with built-in video; probably works with a NuBus card | 1 (with a NuBus card) | With built-in video Linux loses all of bank A. Use a NuBus video card, or put small SIMMs in bank A. Its ROM passes MacBox's check but has never run in MacBox. |
| IIsi | 68030 20 MHz; FPU only on a PDS card | source, 2026-12-24 | probably works, with less RAM | 2 | Loses the soldered 1 MB bank A with built-in video. Egret ADB cost not measured. Without an FPU, see "FPU" below. |
| IIfx | 68030 40 MHz, 68882 | source, 2026-12-24 | unknown | 2 | Set the Serial Switch control panel to Compatible and restart before Penguin. Otherwise the boot may hang with a blank screen. Video from a NuBus card only. No floppy driver. |
| IIvx, IIvi, Performa 600 | 68030 32 or 16 MHz; FPU on the IIvx and Performa 600 | source, 2026-12-24 | probably works | 1 | 16 MB or more. Built-in video (VASP) has a palette writer; 16 bits needs 1 MB of VRAM. Never run. Egret ADB cost not measured. |
| LC II, Performa 400 to 430 | 68030 16 MHz, no FPU | source, 2026-12-24 | probably works as a shell or a tight desktop | 0 (owner's), then 2 | 10 MB at most. The desktop floor on a 68030 is not known; the measurement (`tools/ram-floor-test`) has not started. No MacBox at 10 MB. No FPU. The owner's LC II has not booted Copland. |
| LC III, LC III+, Performa 450 to 467 | 68030 25 or 33 MHz, FPU optional | source, 2026-12-24 | probably works | 1 | 12 MB or more. Built-in video (Sonora) has a palette writer. Never run. |
| LC 520, LC 550, Performa 520 to 560 | 68030 25 or 33 MHz, FPU optional | source, 2026-12-24 | probably works | 1 | 12 MB or more. Never run. |
| Macintosh TV | 68030 | source, 2026-12-24 | shell only | out (shell testers only) | 8 MB at most. No palette writer. |
| Color Classic, Color Classic II, Performa 250, 275 | 68030 16 or 33 MHz, FPU optional | source, 2026-12-24 | partly broken | 2 | Fixed palette: the 8-bit boot console is unreadable. The Color Classic gets a palette writer only with `video=macfb:vidtest`; the Color Classic II has none. The Color Classic takes 10 MB at most. |
| Classic II, Performa 200 | 68030 16 MHz, no FPU | source, 2026-12-24 | unknown | out as a desktop | Its frame buffer is probably in main RAM, and nothing keeps Linux out of it. 10 MB at most. |
| PowerBook Duo 210, 230, 250, 270c | 68030 25 or 33 MHz; FPU only on the 270c | source, 2026-12-24 | unknown | 0 (owner's 230), then 2 | Boot from SCSI, on AC power. The PMU handshake and serial power are untested, and their waits have no time limit. The Duo 250's grey panel gets the colour palette. Startup Disk refuses when docked. 12 MB gives a desktop with no MacBox. |
| PowerBook 150 | 68030 33 MHz, no FPU | source, 2026-12-24 | partly broken | 2 | The internal IDE disk is invisible: boot from external SCSI. Scrambled greys at 4 bits. |
| PowerBook 140, 145, 145B, 160, 165, 165c, 170, 180, 180c | 68030 16 to 33 MHz | source, 2026-12-24 | broken | out | No driver for their older power manager, so no keyboard, trackpad or external ADB. No power off; the clock probably reads 0. |
| Mac II | 68020 and 68851, or a 68030 card | source, 2026-12-24 | with a 68030 card: as the IIx; with a 68851: unknown | 1 with a 68030 card; otherwise out | `CONFIG_M68020` is off, but the source shows the 68020 code is still built and chosen at run time. A 68020 with a 68851 has never been tried. The installer stops on a 68020. Needs MODE32. No floppy driver. |
| Other Quadras and Centris (605, 650, 700, 800, 900, 950, Centris 610 and 650, 660AV, 840AV) | 68040 or 68LC040 | QEMU q800 (a Quadra 800) emulated; the rest source | not covered by this audit | not in the 68030 beta | The 900 and 950 use IOPs like the IIfx. The AV models have extra hardware that is not covered. |
| Mac Plus, SE, Classic, LC, PowerBook 100 | 68000 or 68020 without an MMU | | not supported | out | No MMU, so no Linux. |

## Requirements

- **A 68030 or 68040 with an MMU.** Linux needs paged memory. The
  installer stops on a 68020. A 68020 with a 68851 PMMU could run Linux,
  but the kernel is built without `CONFIG_M68020` (see "Kernel options
  that stay off" below).
- **32-bit addressing.** The SE/30, II, IIx and IIcx ROMs are not 32-bit
  clean. Mac OS on those machines needs MODE32 7.5 or the 32-bit System
  Enabler, and 32-bit addressing turned on in the Memory control panel,
  before Penguin starts. In 24-bit mode with more than 8 MB, Penguin
  overwrites its own command line ([se30-boot.md](se30-boot.md)). The
  Boot Linux launcher on the card stays in Mac OS without 32-bit
  addressing.
- **RAM.** Figures so far, all in emulators: an 8 MB SE/30 in Snow did not
  reach the desktop. A 12 MB QEMU Quadra (a 68040) reached the desktop
  with no room for a Mac. A 16 MB SE/30 in Snow, in 24-bit mode with a
  test kernel (`mac_ram=16M` and the command line built in), gave Linux
  12 MB and ran the desktop and one 2 MB Mac. That Mac used the image's
  Quadra ROM, not the SE/30's ROM. A 20 MB QEMU Quadra ran one Mac at a time
  ([universal-image.md](universal-image.md)). Ask wave 1 testers for
  16 MB or more, 12 MB on the LC III class. Plan on 16 MB or more for one
  Mac, and 32 MB or more for several Macs or snapshots (the installer's
  RAM thresholds, [installer.md](installer.md)). The kernel is about
  3.3 MB today (3.7 MB with ext4).
- **Lost RAM.** On a IIci or IIsi with built-in video, Penguin loads Linux
  into bank B, and Linux drops all of bank A. The kernel then prints
  "Ignoring memory chunk ... before the first chunk". Use a NuBus card on
  the IIci, or put small SIMMs in bank A. This is from the source and a
  2021 debian-68k report; the exact loss on a real Mac is not known.
- **IIfx.** Set the Serial Switch control panel to Compatible and restart
  before starting Penguin. Linux does not put the serial I/O processor in
  bypass mode itself.
- **Monitors, before booting.** Choose 256 colours, Thousands or
  Millions. Do not choose Grays. On cards and screens with no palette
  writer, Linux cannot change the colours at 256 colours or fewer: the
  text console is then unreadable, and the desktop is right only if Mac OS
  left its standard palette. Thousands or Millions are the safe choice.
- **FPU.** Without an FPU, Linux emulates one (`CONFIG_M68KFPU_EMU`),
  tested only in QEMU (`tools/fpu-emu-test`). MacBox reads "FPU: none"
  from `/proc/cpuinfo` and tells its Mac there is no FPU
  (`macbox/basilisk/host_fpu.h`), so Mac programs that ask take their
  software path. The kernel's emulator does not compute sine, cosine,
  tangent, log or exp: since kernel patch 0213 those raise SIGILL instead
  of returning the argument, so a glibc program that calls them (BusyBox
  awk's `exp` or `x^y`, for one) stops with "Illegal instruction".
  Copland's own programs do not use them. See "FPU" in
  [duo-230.md](duo-230.md).
- **Sound.** 68030 Macs are silent. The sound driver supports only the
  Quadra 610 and 800.
- **MacBox needs a 32-bit-clean ROM.** The SE/30, II, IIx and IIcx ROMs are
  not, so those Macs get the Linux desktop only. The IIci, IIsi, IIvx and
  LC ROMs pass MacBox's check but have never run in it. A beta image
  built with `NO_ROM=1` carries no ROM: each tester supplies their own,
  imported at first boot ([universal-image.md](universal-image.md)).
- **Storage.** A SCSI disk or a BlueSCSI. The disk holds a Mac OS partition
  with Penguin and a Linux partition ([disk-boot.md](disk-boot.md)).
- **Serial console.** The modem port, 8N1, with a Mac 8-pin mini-DIN
  serial cable, at 38400 baud for both the kernel and the login.
- **The command line.** Until `tools/trusted-diagnostic-cmdlines` merges,
  any change to Penguin's command line marks the boot untrusted: no
  automatic login, no desktop and no MacBox ([accounts.md](accounts.md)).

## Video cards and built-in video

All of this is from the source; none of it has run on a 68030.

| Card or chip | Palette writer | Verdict |
|---|---|---|
| Apple Toby (Macintosh II Video Card) | yes | probably works at 1 to 8 bits |
| Apple Display Card 4•8, 8•24 (MDC) | yes | probably works at 8 bits and Millions; unknown at 2 and 4 bits |
| Apple 8•24 GC | no (it is not JET) | partly broken below Thousands |
| Apple High-Resolution, Portrait, 24AC | no | partly broken below Thousands |
| JET (the DuoDock's built-in video) | yes | unknown; never run |
| RasterOps cards, including the owner's TrueColor 24 | no | probably works at Millions; 256 colours plausible on the desktop, console unreadable |
| SuperMac and Radius cards | no | partly broken below Thousands; untested at any depth |
| SE/30, IIsi and LC PDS video cards | no | unknown |
| RBV (IIci, IIsi built in) | yes | partly broken: bank A RAM is lost |
| VASP (IIvx, IIvi, Performa 600), V8 (LC II), Sonora (LC III, LC 520, 550) | yes | probably works |
| Spice (Color Classic), Color Classic II, Macintosh TV | only the Color Classic, with `vidtest` | partly broken |
| GSC, TIM, CSC, DDC (PowerBooks, Duos) | CSC only | Duo 210 and 230 probably work; PowerBook 150 greys scrambled; CSC unknown |
| SE/30 built-in 1-bit | not needed | works in Snow |

More in [cards.md](cards.md).

With no monitor attached when Mac OS starts there is no usable screen:
the desktop then runs on a 640x480 screen in memory, reached only through
Remote Access, and a monitor plugged in later needs a restart
([desktop.md](desktop.md#no-monitor)).

## Beta waves

**Wave 0, before inviting anyone.** Merge the fixes above. Then boot the
portable kernel on the owner's IIcx (RasterOps at Millions), Duo 230 and
LC II, and run one night on the Quadra 610 with the portable card.

**Wave 1, small and diagnostic.** Linux desktop first. MacBox only with a
32-bit-clean ROM, and reported apart.
- IIvx, IIvi and Performa 600 with 16 MB or more.
- LC III, LC III+, Performa 450 to 467, LC 520 and 550 with 12 MB or more.
- IIci with a NuBus video card, or with small SIMMs in bank A.
- SE/30, IIx and IIcx (and a Mac II with a 68030 card) only with MODE32
  and 16 MB or more.
- Cards: Apple Toby and MDC at 256 colours; any other card at Thousands or
  Millions, plus one photo at 256 colours.

**Wave 2, after wave 1's reports and fixes.**
- IIsi, IIfx (Serial Switch set to Compatible), Color Classic and Color
  Classic II (with `vidtest`), the Duos and the PowerBook 150 (from SCSI).
- 10 MB machines as shell or marginal desktop testers, once the RAM floor
  is measured.
- The 8•24 GC and the other Apple cards with no palette writer, at 2 and
  4 bits.

**Keep out:** the PowerBook 140 to 180c family, a Mac II with a 68851
(unless the tester accepts an untried CPU path), the Classic II as a
desktop, and the Macintosh TV or any 8 MB Mac beyond a shell.

## Only hardware can answer

- Whether the portable kernel boots on any real Mac: the owner's IIcx,
  Duo 230 and LC II, and a Quadra 610 night on the portable card.
- Penguin's memory map on a IIci or IIsi with built-in video, and how much
  RAM is really lost. Whether Penguin keeps the Classic II's frame buffer
  out of its memory chunks.
- MODE32 on the SE/30, IIx and IIcx (Snow could show it if MODE32 were on
  the build Mac).
- The RBV, VASP, V8, Sonora and CSC palettes at 2, 4 and 8 bits; whether
  the MDC and JET need spread colour indices at 2 and 4 bits.
- Whether Mac OS leaves Apple's standard palette in third-party cards, and
  whether Penguin passes 24 or 32 bits for Millions.
- The Egret ADB interrupt cost on the IIvx and LC class under MacBox.
- SCSI pseudo-DMA with BlueSCSI v2, ZuluSCSI and SCSI2SD on each 68030
  board, and on the IIfx's SCSI DMA chip.
- The IIfx serial I/O processor out of bypass, and whether its ADB comes up.
- The Duo and PowerBook 150 power manager handshake and serial power.
- Whether a 68030 really reruns the data cycle after MacBox's bus-error
  hand-off (Snow's SE/30 can show this first).
- The IIci, IIsi, IIvx and LC III ROMs under MacBox.
- A Mac II with a 68851: does it boot, and does restart work.
- Which System Enablers each model needs on the System 7.5.3 boot volume.

## For testers

1. Find your model in the table. Check its wave and its requirements.
2. In Mac OS: turn on 32-bit addressing (MODE32 on an SE/30, II, IIx or
   IIcx), set Monitors to Thousands, Millions or 256 colours, and on a
   IIfx set Serial Switch to Compatible. Restart.
3. Write the card image and boot it as in
   [universal-image.md](universal-image.md). Do not edit Penguin's command
   line unless the runbook tells you to.
4. If you can, log the serial console (modem port) on another computer for
   the whole boot.
5. When `tools/copland-report` is in your image (it is not merged yet, #168):
   run `doas copland-report` in a terminal, or boot once with
   `cardreport` on the command line. Until
   `tools/trusted-diagnostic-cmdlines` merges, that boot has no desktop.
   Then restart into Mac OS and copy "Copland Report" and "Copland Boot
   Log" from the Mac boot volume. Fill in the report's "Tester's notes"
   section.
6. Take photos of the screen: the text console and the desktop, noting
   the depth.

What to send and how to boot with cards:
[cards-runbook.md](cards-runbook.md), sections 5 and 6. Unattended night
runs: [overnight-tests.md](overnight-tests.md), "Owner's runbook".

## Test machines

The owner's Macs are a Quadra 610, a IIcx (about 20 MB, RasterOps
TrueColor 24), a PowerBook Duo 230 (12 MB, Duo MiniDock, no FPU) and an
LC II. Of these, only the Quadra 610 has run Copland, on the quadra
profile.

Emulators: QEMU `q800` (a 68040, for the Quadra path) and Snow's SE/30
(a 68030; [se30-boot.md](se30-boot.md)). Snow has no IIcx video card ROM
on the build Mac. MAME has drivers for the other 68030 models but not
their ROMs here, so nothing from the IIvx class up has run anywhere.

## Kernel options that stay off

Weighed for the 68030 machines on 24 Dec 2026 (kernel 6.18.68, the
portable configuration; `size` of vmlinux, text + data + bss, each step
on top of the one before; logs in the `kernel/030-config-gaps` worktree's
`out/kbuild-*.log`). Each kernel booted to `rcS: done` in QEMU's q800.

| option | for | cost | decision |
|---|---|---|---|
| `CONFIG_M68020` | a Mac II with a 68851 PMMU | +48 bytes | off: the 68851 path has never run under any emulator here, and the installer stops on a 68020 ([installer.md](installer.md)); cheap to turn on once a Mac II with a 68851 can be tested |
| `CONFIG_MAC89x0` (+ `NET_VENDOR_CIRRUS`) | DaynaPort CS / LC-CS cards (CS8900) | +6.5 KB | off until someone has such a card ([cards.md](cards.md)) |
| `CONFIG_ATA`, `ATA_SFF`, `PATA_PLATFORM` | the internal IDE disk of the PowerBook 150 (and the 68LC040 Quadra/Performa 630 family) | +74 KB | off: every machine would pay 74 KB of RAM for two models nobody here has; Copland boots from SCSI |

## What this means for the design

- Speed on the 68030 machines matters more than squeezing the kernel.
- 1-bit and 8-bit screens both matter: the SE/30 is 1-bit.
- Many 68030 screens have no palette writer, so Thousands and Millions are
  the paths to test first.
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
