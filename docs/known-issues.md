# Known issues

## A boot volume marked "not unmounted cleanly" crashes macbox

Mac OS clears the HFS "unmounted cleanly" bit (drAtrb bit 8) while a volume is
mounted and sets it again on a proper Shut Down. macbox is usually killed with
the machine, so the bit stays clear. Booting such a volume crashes macbox early
in the ROM, before the Happy Mac:

    macbox: SIGSEGV at pc 0200dc0c (Mac code), fault address 0xffffff00
      a6 fffffec4  a7 0100fb58   code at pc: 202e 003c 6010 200e

Reproduced with `shutdownwarn` on the kernel command line (S50macbox leaves the
disk alone) on a copy of system753.dsk with the bit cleared; the same build
boots the unmodified image. On a real Mac the File Manager would run its
consistency check (MountCheck) on such a volume.

Workaround in rootfs/etc/init.d/S50macbox: mark the volume clean (hfsclean)
before macbox starts. This hides an unclean shutdown from Mac OS.

## "This computer may not have been shut down properly"

Not a bug in macbox: General Controls keeps an invisible "Shutdown Check" file
in the startup volume's root while Mac OS runs and deletes it on Shut Down.
S50macbox deletes it before macbox starts. The persistent alternative is the
General Controls "Warn me if computer was shut down improperly" checkbox,
stored as bit 0x40 of the 'Smrt' 0 resource in
System Folder:Preferences:General Controls Prefs; scripts/mac-shutdown-warning.py
DISK --off clears it in a raw disk image (use it on images we build).

## QEMU q800: SCSI reads over 128 KiB stall (root on disk)

On QEMU 11.1.2 q800 a READ larger than 128 KiB (QEMU's scsi-disk buffer)
stalls in the ESP pseudo-DMA; Linux aborts and resets the bus every 30 s.
It shows up as soon as the root filesystem is on the SCSI disk (page-cache
readahead makes requests of up to 4 MB). Workaround in rootfs/init:
`max_sectors_kb` = 128 for every sd disk. Details in docs/disk-boot.md.

## QEMU q800: Linux sometimes freezes in hrtimer / VIA1 clock code

Seen in 3 of 6 real-ROM boots of an already-used disk (docs/disk-boot.md):
no serial echo, CPU at IPL 7 in `__hrtimer_run_queues` / `ktime_get` /
`mac_read_clk` for minutes. Probably the same VIA1 clocksource glitch that
made CLOCK_MONOTONIC jump ~5480 s for the macbox tick thread. Not root-caused.
