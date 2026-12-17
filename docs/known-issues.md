# Known issues

## Fixed: a boot volume marked "not unmounted cleanly" crashed macbox

Mac OS clears the HFS "unmounted cleanly" bit (drAtrb bit 8) while a volume is
mounted and sets it again on a proper Shut Down. macbox is usually killed with
the machine, so the bit stays clear. Booting such a volume used to crash
macbox early in the ROM, before the Happy Mac:

    macbox: SIGSEGV at pc 0200dc0c (Mac code), fault address 0xffffff00
      a6 fffffec4  a7 0100fb58   code at pc: 202e 003c 6010 200e

Two ROM problems, both fixed by patches in
third_party/basilisk/src/rom_patches.cpp (found by byte pattern, so they apply
to any ROM that has the code; offsets below are for the Quadra 650/800 ROM):

1. **MountCheck fails on this volume.** The File Manager runs MountCheck on a
   volume that was not unmounted cleanly. It bounds its walk of the extents
   B-tree by ceil(PEOF / 12) records, computed by a helper at ROM+0xf456
   (`divu.w d1,d0`). The extents file of system753.dsk is 1 MB, so the
   quotient (87382) overflows 16 bits; divu.w then leaves d0 alone and the
   helper returns 1. The walk stops after one record, MountCheck returns
   badMDBErr (-60), MountVol fails and the boot code gives up on the disk.
   A real Mac with this ROM does the same with this disk (it is the ROM's
   code, not an emulation difference). Patch: the helper becomes a 32-bit
   `divu.l` with the same interface (d1.w divisor, d1 preserved). Every
   extents file of 768 KB or more hit this.
2. **The boot retry path crashed macbox.** When the boot volume cannot be
   mounted, the boot code ejects it and restarts the Start Manager at its
   re-entry point (ROM+0x130a -> 0x1a6). That path does not refill low memory
   with -1, so the setup of the hardware dispatch table (ROM+0x6d60) calls
   DisposePtr on its previous table, a pointer into the system heap that was
   just rebuilt. The Memory Manager reads a junk block header and then
   0xffffff00, which is unmapped in a macbox process. Patch: never dispose
   the old table (the heap it was in is gone anyway). With only this patch,
   the dirty disk now ends at the flashing "?" disk, as on a real Mac, instead
   of a crash.

Found with `MACBOX_TRACE=1` (trap trace) and `MACBOX_BREAK` (ROM breakpoints),
see "Debugging Mac code" below.

S50macbox now puts the dirty bit back after deleting "Shutdown Check"
(`hfsclean -d`), so Mac OS sees the unclean shutdown and runs MountCheck,
which repairs the volume's counts. Verified on QEMU q800, 128 MB:

| disk | kernel cmdline | result |
|---|---|---|
| system753.dsk with drAtrb bit 8 cleared | `macbox shutdownwarn` | Finder + "may not have been shut down properly" alert (expected with shutdownwarn); MDB file count 445 -> 446 and root file count 3 -> 4 (MountCheck repaired them: the catalog has 446 file records) |
| same | `macbox` | S50macbox: "removed Shutdown Check", "was not unmounted cleanly; Mac OS will check it"; Finder, no alert; MDB counts corrected from Linux's 444/2 to 445/3 |
| system753.dsk unmodified | `macbox` | Finder, no alert; counts left at 444/2 (no MountCheck on a clean volume) |
| dirty disk, MountCheck patch disabled | (manual run) | flashing "?" disk, macbox alive (boot retry path) |

`hfsclean -d` marks every HFS partition on the disk dirty, including ones
that were clean before; on a multi-partition disk Mac OS then checks all of
them. Harmless, but slower.

## Mac "Restart" ends macbox (it used to hang)

Special -> Restart, and the Restart button of a system error box, reset the
Mac. Re-running the ROM in the same process hung (no A-traps, Ticks stuck at
0xffffffff, the CPU looping in the ROM's exception code). Now any reset after
the boot ends macbox with exit status 0 ("macbox: Mac restart requested;
exiting"), as docs/macbox-design.md specifies; S50macbox prints "macbox
exited with status 0" on the console. Nothing restarts the box yet (a
supervisor is planned).

## "This computer may not have been shut down properly"

Not a bug in macbox: General Controls keeps an invisible "Shutdown Check" file
in the startup volume's root while Mac OS runs and deletes it on Shut Down.
S50macbox deletes it before macbox starts. The persistent alternative is the
General Controls "Warn me if computer was shut down improperly" checkbox,
stored as bit 0x40 of the 'Smrt' 0 resource in
System Folder:Preferences:General Controls Prefs; scripts/mac-shutdown-warning.py
DISK --off clears it in a raw disk image (use it on images we build).

## Debugging Mac code

macbox has two environment switches for chasing crashes in Mac code (run it
by hand from the serial shell, without `macbox` on the kernel command line):

    MACBOX_TRACE=1 macbox --config /etc/macbox/prefs > /var/log/macbox.log 2>&1

records the first 65536 SIGILLs (A-traps, EMUL_OPs, privileged instructions;
not cache flushes) with pc, opcode, SR, d0/d1/a0/a1/a7 and the top 8 stack
longs, and writes them to /var/log/macbox.trace when macbox crashes or gets
SIGUSR2. `MACBOX_BREAK=f970,fb3c` puts an ILLEGAL instruction at those ROM
offsets; reaching one prints the registers and 48 stack longs, writes the
trace and exits. `MACBOX_BREAK=f456:fe00` writes that opcode instead of
ILLEGAL (no breakpoint), and with `MACBOX_USR2_OPCODE=4afc` the first A-line
trap after a SIGUSR2 is taken as that opcode instead; both test how macbox hands
illegal, F-line and privileged instructions to Mac OS (docs/macbox-robustness.md).
The SIGSEGV report now includes the Mac stack, the trap
counters and the recent-trap ring. Disassemble the ROM with
`m68k-linux-gnu-objdump -D -b binary -m m68k:68040 --start-address=... images/quadra.rom`
in the build image (ROM offset = Mac address - 0x02000000 with 32 MB RAM).

## Kernel Mac personality (fast trap path)

macbox uses the kernel's A-line/SR fast path when the kernel has it
(docs/kernel-personality.md). `nomacpers` on the kernel command line (or
`MACBOX_PERSONALITY=0`) goes back to the SIGILL path. `mbwatch 600 10` on the
serial console prints Mac Ticks every 10 s and samples macbox if they stop.

## Fixed: Mac Ticks stall ("glitches 1 (last 5483 s)")

Symptom: the desktop stays drawn but the Mac's Ticks stop; the SIGUSR2
sample shows the tick thread's heartbeat frozen at `step 1` (in its sleep)
with `glitches 1 (last 5483 s)`, irq/s 0 and InterruptFlags 0, while A-line
counters keep rising. Seen on both trap paths; it was first blamed on the
fast path's interrupt injection, which was wrong.

Cause: the kernel's VIA1 clocksource (`mac_read_clk`, arch/m68k/mac/via.c)
can step back by up to one timer period (10 ms) when the timer interrupt is
held off for more than a period: two counter wraps collapse into one
interrupt flag and one `clk_total` increment, and a read between the wraps
and the late handler has already counted the period that the handler does
not add again. QEMU makes this likely under host load (its 6522 sets the
flag on a register read without raising the interrupt); on real hardware it
takes a >10 ms interrupts-off section. The timekeeping core only notices
negative clock motion when the delta exceeds the clocksource's `max_cycles`
(`timekeeping_cycles_to_ns`), but `clocks_calc_max_nsecs()` caps
`max_cycles` at the mask, and for this 32-bit 783360 Hz clock
`max_cycles == mask`. A read slightly behind `cycle_last` therefore becomes
a delta of almost 2^32 cycles: CLOCK_MONOTONIC 2^32 / 783360 = 5482.7 s in
the future for that reader. A sleep armed from such a read parks for 91
minutes. The same bogus reads inside the kernel's hrtimer code are the
likely cause of the "Linux freezes in hrtimer / VIA1 clock code" entry
below.

Fix: patches/kernel/0002 makes `mac_read_clk` monotonic (it returns the
last value instead of going backwards; the clock then holds still for at
most one period). macbox's tick thread no longer trusts a single read: it
sleeps in steps of at most 20 ms (absolute deadlines: m68k is
CONFIG_TIME_LOW_RES, which adds a jiffy to every relative sleep and cut the
Mac's Ticks rate by a fifth), re-reads the clock after every step and after
EINTR, drops a deadline more than two periods away, and the
input thread kicks it (SIGURG, no-op handler) if its heartbeat has not moved
for 500 ms. The sampler shows `kicks N`. Results: docs/integration-round2.md.

The generic weakness stays in the kernel: any clocksource whose
`max_cycles` equals its mask turns a small backwards step into a huge
forward jump. Upstream relies on clocksources being monotonic, which this
one was not.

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
