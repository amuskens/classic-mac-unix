# Macintosh IIcx test disk

Use the 68030 image for a IIcx with a 68882, a NuBus video card and
32 MB or more for this trial. The actual minimum for this build is
unmeasured. Use one display, preferably 640 × 480 at 256 colours on an
Apple card with a Linux palette driver. See [the card setup
guide](cards-runbook.md) for other cards and for avoiding slot interrupt
problems during boot.

## First boot

1. Put the IIcx version of `HD30_512.hda` on BlueSCSI if SCSI ID 3 is
   free across the bus. Keep the Quadra version separate. Never attach
   both as ID 3.
2. The stock IIcx ROM needs **MODE32 7.5** and 32-bit addressing.
   When the Mac starts in 24-bit mode, the launcher stops in the Mac OS
   Finder and displays an explanation. Install a local copy of MODE32 7.5
   on **Copland System**, the System 7.5.3 startup disk, following its
   installer directions. The separate Linux Boot volume holds Penguin.
   Turn on 32-bit addressing in the Memory control panel and restart.
   The build does not distribute MODE32. A compatible 32-bit-clean ROM
   with 32-bit addressing already active can proceed directly.
3. Use Monitors to choose the main screen and depth before Linux starts.
   On subsequent boots, cancel Penguin during the countdown to return to
   Mac OS for setup. Avoid manually running Penguin in 24-bit mode. Its
   memory map can include NuBus addresses on machines with over 8 MB.
4. Linux starts the native desktop first. Check pointer, menus and typing
   in Finder. Launch SimpleText, wait for the first start, quit and launch
   again. Compare the second launch with the first. Snapshots are specific
   to the CPU, so this disk builds its own 68030 snapshot. A prebuilt
   Quadra snapshot would be rejected. Check
   `/var/log/macbox-app-mac-SimpleText-1.log` for `restore: first idle`.

For comparison, run `deskperf 12` from Terminal after the desktop settles
and leave the Bench window in front. Collect `free`, `deskstat` and
`nubus-report` before and during the MacBox run. A quick
CPU check is `personality_test --asm 200`. The cache tests skip when
the kernel refuses the privileged cache flag.

The first IIcx run (build 9057aef) lost both Macs soon after the Linux
drivers were installed: "bus error at pc 0028502a, address 20080020",
then a SIGSEGV at 0x50f14800 in the ROM's diagnostics. The Mac's
interrupt arrived on the frame of a 68030 page fault, where a moved PC is
ignored ([crash handling](crash-handling.md#interrupts-on-a-68030-page-fault-frame)).
With the fix the Mac log says once "interrupt on a format $A (or $B)
frame left pending". `tools/crashtest/irq-frame-test.c` checks the CPU
itself without a Mac (build command in the file): on a real 68030 its
"keep" line should report lost moves and its "fix" line none.

## Reproduce the build

Build the standard 030/040 kernel and userland with `scripts/build.sh`.
Prepare the [clean System 7.5.3 disks](system753.md) including
`minimal.dsk`. The normal HDA build tools, Retro68 and your local
32-bit-clean Quadra ROM for MacBox are required. The physical IIcx
boots from its own ROM.

```sh
scripts/make-iicx.sh out/iicx/phase2/HD30_512.hda
```

The wrapper compiles a boot launcher that checks the active addressing
mode. It restores Memory and Monitors from Control Panels (Disabled)
on a private copy of the clean boot volume and leaves Extensions enabled.
Set `BOOTVOL` to a bare bootable HFS System 7.5.3 volume already prepared
for this IIcx to include your local installer setup. Set `RETRO68` if
the toolchain prefix differs from `$HOME/repo/toolchain/Retro68-build/toolchain`.
The defaults use a 320 MB Linux partition, the minimal SimpleText profile
and 6 MB for standalone Mac OS. Remote access is optional and disabled
unless a test public key is explicitly supplied through `REMOTE_KEY`.

## What can be tested without the IIcx

`tools/speed/snow-traps.sh` tests 68030 trap handling and shared display
page tracking on the [Snow SE/30](se30-boot.md) with an 8 MB disk-root
configuration. It saves logs and screenshots in a new `out/snow-traps.*`
directory and removes the temporary SCSI copies. Set `SKIP_DIRTY=1` for a
baseline kernel without the display tracking patch. The SE/30 check does
not exercise IIcx NuBus hardware. Snow needs a local 8•24 ROM for
`--model iicx --vrom FILE`, or a Toby ROM with `--toby`.
