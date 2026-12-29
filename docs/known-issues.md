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
exited with status 0" on the console. macbox-supervise then starts a fresh
Mac (docs/crash-handling.md).

- The Restart button of a system error box: sometimes Mac OS's own restart
  procedure hangs in a File Manager call (the error hit while the File
  Manager was busy) with the button highlighted. macbox notices this
  (`$BFF` bit 7 still set 10 s after a press on the box's button row) and
  restarts the Mac itself (exit 81). See docs/crash-handling.md.
- An illegal instruction injected with `MACBOX_USR2_OPCODE` while the Finder
  is idle lands inside the Process Manager. Its handler's ExitToShell
  follows a bad handle. The bad read now goes to Mac OS as a bus error,
  which faults again, and after 100 repeats macbox exits 3 and the
  supervisor starts a fresh Mac. An application's own illegal instruction
  gives the normal "unexpectedly quit" alert. Details in
  docs/crash-handling.md.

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
`MACBOX_TRACE` and `MACBOX_USR2_OPCODE` turn the kernel fast path off for
that run (they work on the SIGILL path, which the fast path bypasses).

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

## Fixed: MacBox OOM-killed with 3-4 MB free (watermark boost)

Symptom: in QEMU q800 with 32 MB and `mac_ram=16M` the kernel killed
macbox once or twice in every run, 15-70 s after boot, at both 60 and
100 Hz. Every report showed the same zone line:

    DMA free:3748kB boost:4096kB min:4672kB ... unevictable:16932kB managed:28432kB

Cause: when an allocation falls back to a pageblock of another migrate
type, `boost_watermark()` (mm/page_alloc.c) raises the zone's watermarks
by one pageblock, and its cap is never below one pageblock. m68k has no
huge pages, so a pageblock is `PAGE_BLOCK_MAX_ORDER` = 10: 1024 pages,
4 MB. One fallback lifts the min watermark from 576 kB to 4672 kB, which
`min_wmark_pages()` and the OOM retry test both include. With the Mac's
RAM locked, no swap and these kernels built without `CONFIG_COMPACTION`,
reclaim finds nothing and the allocator kills the biggest task with
3-4 MB still free. kswapd drops the boost at the end of each pass, but
the next fallback raises it again, and after 16 failed passes kswapd is
no longer woken at all.

Machines below 16 MB managed (SE/30 up to 16 MB, LC II, Duo 230) never
boost: `boost_watermark()` skips zones smaller than four pageblocks. A
20 MB IIcx, a 32 MB machine and the 128 MB Quadra do.

Fix: patches/kernel/0170 makes `vm.watermark_boost_factor` default to 0
on Mac kernels. The pageblock size, `MAX_PAGE_ORDER` and grouping by
mobility do not change. A smaller pageblock (`PAGE_BLOCK_MAX_ORDER=8`)
would still reserve about 1.3 MB (the cap is 1.5 times the high
watermark), and it would turn on boosting and grouping by mobility on
every 8-16 MB Mac, because both thresholds scale with the pageblock. Off
switch: `sysctl.vm.watermark_boost_factor=15000` on the kernel command
line, or `echo 15000 > /proc/sys/vm/watermark_boost_factor` at run time.

32 MB with a 16 MB Mac is still tight. Without the boost the page cache
shrinks to about 1 MB, and free memory stays near the high watermark.

Tested in QEMU q800 only (no real Mac yet), 32 MB, `mac_ram=16M`, with
out/mac-oom/qemu-check.py. Boost on (main's kernel, or 0170 with the off
switch): macbox OOM-killed in 4 of 4 runs. Boost off: no OOM kill in 6 of
6 runs at 32 MB that booted, each about 95 s of guest uptime, past the
38-56 s at which the boosted runs were killed. The Mac's Ticks ran at
60.13-60.16 a second. A 128 MB boot also works (60.18 Ticks a second).

A separate boot panic at 32 MB, from the initramfs size, is described in
the next section.

## Fixed: 32 MB q800 panicked while unpacking the initramfs

With main's bench initramfs (7.99 MB compressed, 16.0 MB unpacked, in
December 2026) a 32 MB q800 panicked during boot 3 times in 5 ("System is
deadlocked on memory", DMA free 520-572 kB = min). The kernel kept the
whole compressed copy reserved until the last file was written, so the
compressed copy, the unpacked files and the drivers that probe while
the archive unpacks all had to fit together. With `root=` on the command
line (the bench kernels, and Penguin's rescue ramdisk) the rootfs is
ramfs, and there each of the 419 BusyBox symlinks takes a 4 KB page:
17.5 MB of ramfs pages for 16.0 MB of archive.

Which boots unpack an initramfs:

- **Real Macs booting from disk (SE/30, Duo, IIcx, Quadra): none.**
  `make-hda.sh` writes Penguin prefs with the Ram Disk option off, and the
  kernel has no built-in initramfs (`CONFIG_INITRAMFS_SOURCE=""`). The
  Snow SE/30 bench serial log has no `initrd:` or `Unpacking initramfs`
  line. An 8 MB SE/30 or a 12 MB Duo cannot hit this panic on its normal
  boot.
- **The rescue ramdisk `initrd.gz` on Linux Boot**: it is the full
  initramfs (7.7 MB compressed now), loaded only if someone turns Ram
  Disk on in Penguin. Its unpacked files alone need about 17 MB, so it
  cannot boot an 8 MB SE/30, a 12 MB Duo or a 20 MB IIcx, with or without
  this fix.
- **QEMU `-kernel -initrd`** (`scripts/run-qemu.sh`, 32 MB by default,
  `scripts/qemu-test.py`, the bench harnesses). This is where it failed.

Fix:

- patches/kernel/0175 frees the pages of each finished compressed member
  of the external initrd while the next member unpacks (Mac kernels only;
  not with `retain_initrd`, `CONFIG_BLK_DEV_RAM`, `CONFIG_CRASH_RESERVE`
  or `CONFIG_ARCH_KEEP_MEMBLOCK`). The kernel prints `Freed NK of initrd
  memory while unpacking`.
- `scripts/initramfs-pack.py` writes the initramfs as gzip members of
  about 512 KB of archive each, cut between cpio records. `gzip -dc` gives
  back one archive byte for byte, so `make-hda.sh`, the bench and every
  `gzip -dc | cpio -i` reader are unchanged. The size does not change (7728042 bytes in 31 members,
  the largest 1.05 MB, against 7729569 as one member). `build-in-container.sh` and
  `tools/speed/snow-bench.py` use it.
- The 13 native tools built from `macbox/*.c` are linked with `-s`
  (they were the only unstripped programs): 0.77 MB less unpacked and
  0.26 MB less compressed, on the ext2 root too.

Peak at the end of the unpack is now the unpacked files plus one member
(at most about 1 MB) instead of plus the whole 7.7 MB copy.

Not chosen: xz (`--lzma2=dict=1MiB` makes the archive 4.2 MB) needs
`CONFIG_RD_XZ`, whose decoder stays resident in every kernel, also on
an 8 MB SE/30 that never unpacks an initramfs; BusyBox hard links
instead of symlinks would save 1.7 MB on ramfs but every tool that
copies the root without keeping hard links would then copy BusyBox 419
times.

Tested in QEMU q800 only (not on a real Mac), with the bench kernel of
this branch (`root=` built in, `mac_ram=16M`, so ramfs) and
out/030-round3/initramfs/boot-check.py (boot, then wait for macbox):

| initramfs | 32 MB | 28 MB | 24 MB |
|---|---|---|---|
| main's (7.99 MB, one member, unstripped tools) | panic 5 of 5 | | |
| this branch, one member (stripped tools only) | boots 3 of 3 | panic | |
| this branch, 31 members (freed member by member) | boots 5 of 5 | boots | panic |

Every 32 MB boot that came up started macbox with no OOM kill. At 28 MB
the unpack fits but a 16 MB Mac does not (two OOM kills later); at 24 MB
the unpacked files themselves no longer fit. The kernel reported `Freed
7544K of initrd memory while unpacking`. Stripping alone was enough for
3 of 3 at 32 MB, but only freeing member by member also boots at 28 MB,
so it is the part that leaves room for the initramfs to grow. Disk-root boots load no initrd and are unchanged: this
branch's bench disk booted to the shell from ext2 at 16 MB in QEMU
without any initrd line in the log.

## Fixed: 32 MB q800 stopped unpacking the initramfs with "write error"

By late December 2026 every `-kernel -initrd` boot at 32 MB without
`root=` (`scripts/run-qemu.sh`, `scripts/qemu-test.py --ram 32`) stopped
with `Initramfs unpacking failed: write error` and came up without
`/sbin/init`, always at the same file. The test above used the bench
kernel, whose built-in `root=` makes the rootfs ramfs. Without `root=`
the kernel makes it tmpfs, and tmpfs caps itself at half of the RAM
managed when it is mounted, with the initrd still reserved: 19592K on a
32 MB q800 with main's 8.6 MB initramfs, so a 9.6 MB cap. The files need
17.0 MB on tmpfs (`Shmem` after boot; short symlinks live in the inode
there and take no page), so the write past the cap got ENOSPC. It was not
a shortage of RAM: the failure point did not move between boots, and
`initramfs_options=size=50%` reproduces it on the fixed kernel.

Fix: patches/kernel/0216 mounts the rootfs of Mac kernels with
`size=100%` unless `initramfs_options=` is given. That is 100% of the RAM
managed at mount, so the initrd pages freed after the unpack (8.4 MB
here) stay outside the cap, and a runaway writer to `/` still gets ENOSPC
first. ramfs ignores the option, so `root=` boots are unchanged, and
disk-root boots on real Macs load no initrd.

`build-in-container.sh` now prints the initramfs's file pages and the
estimated 32 MB cap (32768K, less the compressed initrd, less about 4765K
for the kernel and its tables), and warns when the files come within
1 MB of it:

    initramfs: 8411 KB compressed, 16964 KB of file pages unpacked, rootfs cap at 32 MB about 19592 KB

Tested in QEMU q800 only, with `scripts/qemu-test.py` (no `root=`):

| kernel and initramfs | 28 MB | 32 MB | 64 MB |
|---|---|---|---|
| main (no 0216), 8.6 MB initramfs | | write error 2 of 2 | boots |
| main, developer probes left out (7.2 MB) | | write error 5 of 5 | |
| 0216 at `size=90%` | write error | boots 6 of 6 | boots |
| 0216 at `size=90%`, `initramfs_options=size=50%` | | write error | |
| 0216 (`size=100%`) | | boots 3 of 3 | boots |

At 32 MB the booted system had 7.6 MB free (`MemFree`) and no OOM kill
in `dmesg`. 28 MB still fails on the cap: 15548K managed is less than the
files, even at 100%. Not run on a real Mac: real Macs boot
from disk and unpack no initramfs, and the rescue ramdisk on Linux Boot
needs more RAM than the 8 to 20 MB Macs have, with or without this fix.

Room left: the files leave about 2.6 MB under the cap at 32 MB. The
developer probes built from `macbox/*.c` (fbprobe, futextest,
mountgrant-probe, personality_test, speedprobe: 2.9 MB unpacked, 1.4 MB
compressed) are the largest things in the initramfs that no boot needs.

## Kernel BUG in tmpfs directories on the Quadra profile

Seen on a Quadra 610 at 17111 s of uptime (kernel 6.18.68 #31,
`M68K_PROFILE=quadra`):

    *** TRAP #7 ***   FORMAT=0
    BAD KERNEL TRAP: 00000000
    PC: [<003ec2dc>] 0x003ec2dc
    Process sh (pid: 3712, ...)

The shell was running a script that looped over `/proc/[0-9]*` and
redirected `cat`, `grep` and `awk` output to files in `/tmp`. Afterwards
every process that touched `/tmp` blocked in D state until the reboot.

**Cause: the compiler.** Debian GCC 14.2.0-19 for m68k miscompiles
`mas_wr_append()` in `lib/maple_tree.c` at `-O2`. The RTL pass
`-ffold-mem-offsets`, new in GCC 14, folds an `addq #4` into the memory
references that use the register and misses a memory-to-memory move.
`wr_mas->pivots[end + 1] = mas->last` is stored to `pivots[end]`:

    3f6460: movel %a3@(8),%a0@(0,%d1:l)    | #31: d1 is end * 4

    3f6514: movel %d1,%d0                  | with patch 0090
    3f6516: addql #4,%d0
    3f651c: movel %a3@(8),%a0@(0,%d0:l)

tmpfs and devtmpfs keep each directory's offsets in a maple tree
(`simple_offset_add()`). Creating a file after deleting the newest one,
in a directory whose leaf holds 14 or more entries, leaves an entry
with a zero pivot and uses two slots. The leaf fills with such entries
until a split finds a leaf where it expects a parent
(`MAS_BUG_ON(p_type == maple_leaf_64)` in `mas_set_parent()`, inlined
in `mas_split_final_node()`; that is PC 003ec2dc) or the create fails
with "No space left on device". The trap kills the task inside the
directory operation. The directory's lock is then presumably never
released, which would explain the D-state tasks.

It is not a fault in the maple tree, in this repository's kernel patches
or in the hardware. The kernel source is correct, no patch touches
`lib/`, `mm/` or `fs/libfs.c`, and the fault reproduces in QEMU. The
portable `-Os` kernel is not miscompiled at this place. The Quadra
profile exposed it by building the kernel with `-O2`.

**Reproducer.** As root, on a tmpfs. On a kernel without the fix this
kills the shell within the 12 passes and leaves the directory
unusable until the reboot:

```sh
mkdir /tmp/u; cd /tmp/u
for i in $(seq 1 40); do : > keep$i; done
for i in $(seq 1 12); do : > tmp$i; rm tmp$i; : > new$i || break; done
ls | wc -l        # 52 when the kernel is sound
```

**Fix.** `patches/kernel/0090-m68k-build-without-gcc-fold-mem-offsets.patch`
adds `-fno-fold-mem-offsets` to every m68k kernel object. Checked on the
build host:

* The Quadra-profile kernel was rebuilt with the patch (#32). All 901
  of its C objects were compiled with the flag, and the store in
  `mas_wr_append()` is now the correct one shown above.
* In QEMU q800 with 48 MB, kernel #31 hits the same TRAP #7 at PC
  003ec2dc on the reproducer, 4.4 s after boot. Kernel #32 ends with 52
  entries in `/tmp` and in `/run`, runs a 300,000-operation
  create/delete test in one tmpfs directory, and logs no trap, warning
  or BUG. The portable `-Os` kernel (#25, without the patch) also
  passes the reproducer there.

Not checked:

* The patched kernel has not booted on a Mac.
* The same pass also changes `splice_to_socket()` in `fs/splice.c` in
  kernel #31 (a store lands 304 bytes below an on-stack array). In
  kernel #32 the three stores are at consecutive offsets again. That
  was found by comparing assembly and was not exercised. An earlier
  comparison of every kernel object with and without the pass confirmed
  these two places and cleared about 15 other differences by hand. The
  rest were only screened by a script.
* Userland is built by the same compiler with the pass on (musl,
  BusyBox, MacBox, the desktop). It has not been compared. Consider
  `-fno-fold-mem-offsets` there too.
* The fault has not been reported to GCC or Debian. Small test cases
  did not show it. The preprocessed `lib/maple_tree.c` does.

Until a Mac runs a kernel with the patch: avoid scripts that create a
file in `/tmp` or `/run` right after deleting the newest one (temporary
files, `mktemp`, the file `speedprobe` maps unless it is given
`-d /var/tmp` or `-s`). Reboot after a TRAP #7 or after "No space left
on device" from a tmpfs that is not full.

The same boot logged `mac_esp: PDMA timeout (sreg 02)` and SCSI aborts
at 11695 to 11708 s. That is a separate, open problem: the driver's
masked wait for the target ran its full course
([Quadra speed](quadra-speed.md#what-takes-time-from-a-computing-process)).

## QEMU q800: SCSI reads over 128 KiB stall (root on disk)

On QEMU 11.1.2 q800 a READ larger than 128 KiB (QEMU's scsi-disk buffer)
stalls in the ESP pseudo-DMA; Linux aborts and resets the bus every 30 s.
It shows up as soon as the root filesystem is on the SCSI disk (page-cache
readahead makes requests of up to 4 MB). Workaround in rootfs/init:
`max_sectors_kb` = 128 for every sd disk. Details in docs/disk-boot.md.

## Fixed: QEMU q800 Linux froze in hrtimer / VIA1 clock code

Was: 3 of 6 real-ROM second boots froze, CPU at IPL 7 in
`__hrtimer_run_queues` / `ktime_get` / `mac_read_clk`. Same cause as the
Ticks stall above (backwards VIA clocksource read -> +5482.7 s). With
patches/kernel/0002: 18 real-ROM boots (10 first, 5 second, a dirty boot and
its fsck reboot), 0 freezes (docs/disk-boot.md).

## Open minor items (round 2 integration)

Known, not fixed; none blocks the QEMU desktop or the .hda boot.

- **Kernel fast path, `mac_fast` and switch_stack**: `mac_fast` takes
  `(struct switch_stack *)regs - 1`. On the TRAP #0 path (`mac_syscall`)
  there is no switch_stack there; it is safe only because that path never
  touches d6/d7/a3-a6. Pass the switch_stack explicitly (NULL for TRAP #0)
  before extending it.
- **Kernel fast path, semantics**: with Mac TRAPs redirected, a gdb
  breakpoint (TRAP #15) in Mac RAM/ROM goes to Mac vector 47 (macbox's
  SIGTRAP handler covers only TRAP #15 the kernel hands back); stepping a
  guest TRAP #0 gives SIGILL. The kernel swaps A7 with `alt_sp` when the
  virtual S bit changes, the SIGILL path does not: Mac code that drops to
  virtual user mode sees different stacks on the two paths.
- **Kernel option off**: a build with `CONFIG_M68K_MACOS_PERSONALITY=n` was
  not re-run after round 2 (macbox falls back to SIGILL at run time; the
  `nomacpers` path was tested).
- **Receive gate**: frames are classified by the head of the socketpair
  queue only (TCP vs everything else); a TCP segment queued behind an ICMP
  reply waits for the strict gate. Without the kernel counters
  (`MACBOX_PERSONALITY=nostats`) the strict gate falls back to tick counts.
- **LC II-speed networking**: at QEMU `-icount shift=7/8` MacTCP's
  OpenDriver(.IPP) never completes; not investigated (docs/networking.md).
- **Mac Ticks under host load**. Several timer periods may pass while a
  level-1 interrupt is pending. MacBox advances Ticks for the elapsed
  periods when it services the interrupt and runs callbacks once. This
  preserves elapsed time without replaying missed frames. The diagnostic
  setting `MACBOX_ELAPSED_TICKS=0` restores the old one-tick-per-service
  behavior. Record the setting when comparing timed workloads.
- **Real-Mac boot, Mac volumes**: Boot Linux does not FlushVol the Mac
  volumes before Penguin jumps into Linux; Mac OS cache contents not yet
  written are lost. In the QEMU real-ROM runs S50macbox found sda3 clean
  with no Shutdown Check (warning off), so neither of its messages appears.
- **SCSI 128 KiB cap**: set in `/init`, i.e. after the kernel mounted the
  root and ran `/init`; a kernel-side cap (mac_esp `max_sectors`) would be
  safe from the first read. QEMU-only bug, not reported upstream.
- **BlueSCSI ID**: `root=/dev/sda5` and `disk /dev/sda3` assume the BlueSCSI
  is the lowest SCSI ID with a disk. A Quadra with its internal disk at ID 0
  needs CMDLINE and the prefs changed.
- **.hda reproducibility**: hformat dates, the mke2fs UUID/hash seed and
  MacBinary dates differ per build (no `-U`, `-E hash_seed=`,
  `E2FSPROGS_FAKE_TIME` yet).
- **Colour script**: 640x480 and 800x600 boot-tested; 512x384 and
  `--grays` not; 24 bpp shows a 1-bit desktop pattern (cosmetic, not
  investigated).
- **system753.dsk counts**: the shipped image's MDB file/folder counts are
  one short of its catalog (MountCheck fixes them on a dirty boot);
  `hfsclean -d` marks every Apple_HFS partition dirty, not only the ones it
  cleaned.
- **Small machines**: macbox does not fit at 10 MB (docs/disk-boot.md);
  68030 paths (MOVEC CACR read, 030 cache flushes) are emulated but not run
  on a 68030; SE/30 evidence `out/se30/run2/` was not kept.
- **Robustness helpers**: the exception-injection runs in
  docs/macbox-robustness.md used ad-hoc scripts that are not committed
  (the colour counter is: `scripts/count-colours.py`).

## Fixed: a poll's bounding rectangle cost a visible 1-bit Mac about 3%

Measured in Snow (SE/30, 1-bit screen), not on a real Mac. On `main`
e1a64d8 the visible Speedometer CPU score was 0.213, 0.206, 0.208, 0.211,
0.212, 0.212 and 0.207 (mean 0.210). Desk's `display_present` took 0.01 to 2.8%
of the run, and the low scores came with the high figures.

The cause was the bounding rectangle that a poll presented. During the
CPU test itself quiet polling shows the Mac every 2 s and finds almost
nothing to copy. The cost sits in the polls just before and after the
timed part, when Speedometer redraws its window and a dialog. A poll
merged all its changes into one rectangle, and on a shadow screen
presenting converts every pixel of it to 1 bit. The display share spaces
these polls 1 s apart instead of 0.5 to 0.65 s, so each gathered changes
from places further apart. Desk's poll log (`out/030-round3/pr92/`, image
`dbg2`) shows one poll that changed 6,096 pixels and presented 90,916;
without the share the same poll presented 20,880 for 348 changed. Whether
one such poll, 0.2 to 0.7 s on the SE/30, fell inside Speedometer's 6 to
9 s timed window made the scatter between runs of one image.

A poll now presents each part it changed on its own (docs/desktop.md,
"Changed rectangles"). With that change the score was 0.215, 0.219 and
0.213 (mean 0.216), desk took 2.8 to 3.9% instead of 3.6 to 7.1%, and
`display_present` 0.03 to 0.06%. The share itself is unchanged, and it
was not shown to cost anything by itself: with it switched off (debug
image with serial logging) the score was 0.210, 0.209 and 0.212, against
0.210, 0.207 and 0.209 for the same image with it on, a difference well
under Snow's noise. The gain of about 0.006 is below the ~0.015 noise of
one run; the direction held in every run. The
write-only copy was never involved: it needs `wm_direct_fb`, which a
1-bit screen does not have.

## Open: a 1-bit console Mac freezes when it draws directly

With `/etc/desk/direct-fb`, a console Mac on the SE/30's 1-bit screen that
is full screen in its own Space and set to 1 bit takes the frame buffer,
draws a screen or two, and then neither its screen nor the pointer changes
again (Snow, 5 of 5 runs, branch `desktop/fullscreen-direct`). Direct
drawing is off by default and main's console Mac never gets a Space, so
the default setup is not affected. Details and next steps:
[desktop.md](desktop.md), "The console Mac full screen at 1 bit".

## Open: the Mac's Standard File dialog keeps the processor busy

Seen on the real Quadra 610 on 28 December 2026 (Speedometer 4.02's drive
dialog, main 38f975c): while a foreground MacBox shows the Mac's own Open
dialog and waits for a click, the MacBox takes 98 to 100% of the processor.
On 22 December the same dialog went idle. Everything else on the machine
slows down meanwhile, and a benchmark harness that waits for the Mac to go
idle never sees the dialog (docs/quadra-speed.md, "28 December 2026").
Not investigated: whether the dialog's event loop now polls without
WaitNextEvent sleeping, or the wait pacing no longer applies to it.

## Lower screen depths (docs/desktop.md)

Black & White, 4 and 16 colours (and 256 on a Thousands or Millions screen)
go through a shadow screen that a thread copies to the real one.

- Not measured on a Quadra. The thread limits itself to a tenth of the
  processor, so a full-screen change at a lower depth can take several
  passes to show. MacBox logs the cost when the Mac leaves the depth.
  Speedometer's low-depth tests were not run; Monitors was.
- The pointer moves at the thread's rate (at most 30 times a second), not
  the screen's.
- 256 colours on a Millions screen converts every pixel through the colour
  table. Use a 256-colour desktop for programs that want 256 colours.
- No snapshot is taken at a lower depth. An app Mac in a desktop window
  is set back to its window's depth when it starts and again when its
  snapshot is due, so its snapshot is not held up. This also undoes a
  depth the application set itself before the snapshot (a game that asks
  for 256 colours on a Thousands desktop); its clones start at the
  window's depth.
- An app Mac on the full screen (`--screen`) or without a screen
  (`--headless`) is not set back. At a lower depth, saved in its System
  Folder or set by the application, it gives the snapshot up and every
  launch boots from cold.
- Not offered: Thousands on a 256-colour screen, and any lower depth on a
  frame buffer below 8 bits or on an 8-bit one without a palette driver
  (known, or probable: "Generic NuBus" on a kernel without patch 0040).
  A driver that reports a palette and refuses it only when it is loaded
  still gets the lower depths, with the card's own colours.
- Mode numbers are not in order of depth (the screen's own depth is 0x80).
  Monitors and the Display Manager find depths by their size. A program
  that sets mode 0x80 through the driver and expects black and white gets
  the screen's own depth.
- Tested under QEMU only. With Monitors in framed 256-colour and Millions
  windows: each depth and back, a Restart with 16 colours saved, a
  snapshot after returning to 256 colours and its clone. With a test
  application that calls SetDepth (the app disks have no Monitors): an app
  Mac's integrated window at 256 colours and Millions, and `--headless`.
  On the full screen: Monitors, a start at 16 colours saved, and Linux's
  question before a shell at that depth. Not exercised: a Thousands
  window, a real frame buffer, an 8-bit frame buffer without a palette
  driver, and the three corrections an application undoes.
- While an app Mac changes depth, its window's area shows the Mac's
  desktop pattern for a moment.

## System components in the clean 7.5.3 disks (docs/system753.md)

Open. Found by reading the built disks, not yet tried on a Mac.

- **No printer is chosen.** Neither Apple System file has the `STR `
  resource -8192 that names the current printer driver. Until someone
  picks a printer in the Chooser, an application that opens the Printing
  Manager gets an error. Survey application 084 (YOOZ) asked for exactly
  this. Every guest disk now has the Chooser, but only `printing.dsk`
  holds a driver (ImageWriter) for it to list. On the other disks the
  Chooser shows nothing to choose, and an app Mac's clone discards a
  choice made on `printing.dsk` on exit.
  A preset would have to be written into the base disk's System file
  before the first snapshot.
- **MacTCP has factory settings.** `build753.sh` copies the control panel
  from the Easy Install disk as Apple shipped it: no name server, and no
  MacTCP DNR file. Survey applications 075 (NCSA Telnet, resolver
  unavailable), 047 (MacCVSClient) and probably 091 (Fetch, error -98)
  met this. MacTCP keeps its settings in the control panel file, so
  choosing Ethernet and Server in MacTCP on the Easy Install disk before
  running the builder should carry over. `compat753.sh` in `classic`
  mode copies a configured MacTCP and MacTCP DNR from another donor.
- **The Mac's location is not set.** Survey applications 024 (Eudora
  Light) and 080 (Vremya) warned that Map has no location. The Map
  control panel is now on the Finder disks, but the setting lives in
  parameter RAM, which a private Mac does not keep between launches.
- **Minimal System file.** Compared with Easy Install, the Minimal System
  file lacks the colour versions of the standard icons (`cicn`, `icl4`,
  `icl8`, `ics4`, `ics8`), six alert sounds and the Ethernet card
  resources (`enet`, `ecfg`, `ecf2`). It also lacks a few resources in
  types both files have: `ADBS` 7 and 1794, `KCAP` 14, 16 and 17, `card`
  -4077, `vm  ` 42 and `STR#` -16512. No other resource is missing. No
  application failure has been traced to this.

## Accounts (docs/accounts.md)

- **Fixed in round 3: the Mac could change the kernel command line (hda
  boot).** Penguin reads its prefs, including the kernel command line, from
  the Mac boot volume, and that volume was also macbox's disk, so the user's
  Mac could get root at the next boot (`init=/bin/sh`, or a Startup Item or
  INIT that runs on the bare machine). `make-hda.sh` now gives macbox its own
  volume (`sda6`, type `Linux_macbox`, which the real Mac never mounts);
  `macbox-start` refuses the boot volume; rcS compares the command line with
  `/etc/boot-cmdline` and turns off autologin, `rootshell` and the Mac when
  it differs; `rootshell` needs `/etc/rootshell`. **Remaining:** whoever can
  boot Mac OS on the machine (physical access) can still change the boot
  volume, and an `init=` boot never reaches the rcS check. Details in
  docs/accounts.md, "Boot volume".
- **Root mounts the Mac's disk.** macbox-start (root) marks the user's HFS
  volume clean and mounts it to delete "Shutdown Check". The volume is written
  by the Mac, that is by the user, and the kernel's HFS driver is not hardened
  against crafted volumes. Doing the check without a mount, in
  hfsclean (user space), would remove this.
- **"login: bad salt" when someone tries to log in as root.** BusyBox login
  cannot hash with root's locked "!" entry and exits; getty starts a new
  prompt. The login is refused, but the message is not "Login incorrect" and
  there is no delay after the failure.
- **doas does not work in the Linux Terminal app** (no new privileges for
  macbox and its children). That is on purpose: see docs/accounts.md.
- **Serial autologin before the first password.** `/etc/inittab` logs
  `mac` in automatically on ttyS0 as well as tty1, and `mac` starts with
  no password and in `admin`. Since the first-password step
  (docs/accounts.md, "First password, and doas") the serial login can no
  longer choose that password: `passwd` sets a first password only in the
  foreground of tty1, and doas refuses while there is none. It still logs
  in without a password until one is set, and runs anything `mac` may; on
  a real Mac the port may be wired to a modem or a terminal server. The
  same holds for a `login:` prompt (autologin off), which BusyBox lets an
  empty password through. Physical access is root in any case.
- **Fixed: any program running as `mac` could choose its first password
  and become root** (security audit 2026-12-23: accounts, platform and
  isolation). The desktop now asks for the password, full screen, before
  it starts anything as an account that has none, and `passwd` refuses a
  first password outside tty1's foreground. **Remaining:** the full-screen
  Mac boot (`macbox` without `desktop`) has no step; the first password is
  set at tty1 after quitting the Mac, or at the next desktop boot. Disks
  meant to boot unattended need `MAC_PASSWORD_HASH` (make-hda.sh) or
  someone at the screen on the first boot.
- **The first-password step on a root that stayed read-only.** When `/init`
  could not mount the root read-write (it only says so on the console;
  docs/universal-image.md), `chpasswd` cannot save the password. The step
  then says "The system disk is read-only, so no password can be saved."
  and offers only Restart and Shut Down, and the console login on tty1
  keeps waiting. Before the step such a machine reached the desktop with
  no password. Fix the disk (e2fsck from another system) or make it with
  `MAC_PASSWORD_HASH`. Not seen on a real Mac.
- **desk ending during the first-password step** (a crash, an
  out-of-memory kill, a screen smaller than 412 x 254) leaves the screen at
  a text prompt on tty1 that asks for the password as root (autologin);
  the desktop does not come back until the next boot. Seen only in QEMU,
  with desk killed on purpose.
- **macbox keeps an fd to `/dev/tty0`** (video_fbdev's `console_graphics`,
  opened while root). Without capabilities the VT ioctls and TIOCSTI only
  work on the controlling tty, and only tty1 has a getty, so nothing found
  to abuse; revisit with more VTs or per-user boxes (open the caller's tty
  instead). (Accounts review, minor.)
- **sha256-crypt cost on a 68030 not measured** (0.07 s in QEMU). If a
  16 MHz LC II or IIcx takes seconds per `doas`/login, lower the rounds with
  an explicit `$5$rounds=`. (Accounts review, minor.)

## Sandbox (docs/sandbox.md)

- **m68k seccomp sees the system-call number as args[0].** In 6.18.68
  `arch/m68k/include/asm/syscall.h` `syscall_get_arguments()` stores
  `regs->orig_d0` in `args[0]` and d1-d5 in `args[1..5]`; every other
  architecture puts the first argument in `args[0]` (and the sixth, a0 on
  m68k, is lost). seccomp filters, `PTRACE_GET_SYSCALL_INFO` and audit see
  the shifted layout. macbox detects it at start (a forked child filters
  `getppid(7)` and looks at the errno it gets) and indexes arguments
  accordingly, so a fixed kernel works too. Found when the first filter
  refused macbox's own `ioctl(FBIOPUTCMAP)` and slirp's `socket(AF_INET)`.
  Not reported upstream yet; the fix is
  `memcpy(args, &regs->d1, 5 * sizeof(args[0])); args[5] = regs->a0;`.
- **The Mac can reach Linux's loopback services** through slirp
  (10.0.2.2 = 127.0.0.1; NetTest relies on it) and connect anywhere the
  user can. No network namespace: slirp needs the host's sockets
  (sandbox.md 2.4).
- **No disk quota**: a Mac (or its shell) can fill the file system its
  share is on. `/tmp` in a box is its own size-limited tmpfs.
- **Active FTP from the Mac fails**: Landlock refuses TCP bind, which slirp
  needs for the data connection. Passive FTP works.
- **`pidof macbox` lists four processes per Mac** with the sandbox on
  (`macbox-ns`, `macbox-init`, `macbox`, `macbox-pty`: busybox also
  matches the executable). Use `macbox-pid`. The `mb*` tools, shutdown and
  the tests do.
- **seccomp costs about 2 % idle CPU and 12 % boot time** on an emulated
  68040 (sandbox.md section 5, measured before patches 0113/0124): every system
  call took the slow entry path, and m68k glibc makes one for each
  thread-pointer read. Patch 0124 gives cached system calls a short entry
  path, and macbox reads its threads' pointers without a system call
  (performance-030.md, "System calls under the sandbox"). Other programs
  still make the call. `sandbox all -seccomp` turns just that layer off.
- **`ls /` fails in a sandboxed Linux Terminal** (no Landlock rule on `/`,
  which would cover the whole tree); `ls /bin`, `/etc`, `/usr` work.
- **The Mac's share moved to `~/Mac`, its XPRAM to
  `/var/lib/macbox/main/USER`** (sandbox review B1/B2). Files a Mac saved in
  the home folder before stay there (move them into `~/Mac`); XPRAM in an
  old `~/.macbox` is not read (Mac settings start from the defaults once).
- **A sandbox layer the kernel cannot apply stops the Mac** (`REFUSING to
  start the Mac without it` in the log and on the console). `sandbox all
  besteffort` in `/etc/macbox/prefs` runs it anyway.
- **With the Linux Terminal on, Mac code has the shells' domain too**: any
  Mac program can open `.LinuxPTY` and drive a shell itself. The console
  Mac asks on the screen before the first shell of each session (Return
  allows until the Mac quits, Esc denies); `macbox-run` Macs have no
  Terminal by default; in the desktop's window mode the Terminal is off
  unless `linuxterminalconfirm false` is in the prefs. A Mac program can
  draw a look-alike of the question (sandbox.md 2.6, 6).
- **Shells can reach some pathname Unix sockets** (Landlock ABI 7 has no
  right for `connect()`): their `/run` is private (only their own Mac's
  Remote Toolbox), but `/dev/log` and sockets in the home folder are
  reachable. Mac code cannot make Unix sockets (seccomp). UDP `bind()` is
  not restricted.
- **`doas macbox-run NAME` says "Authentication required"**: doas matches
  the command as typed; use `doas /usr/sbin/macbox-run NAME`.
- **`macbox-run` instances need `#@user LOGIN`**, and refuse a `state/` or
  `share/` folder that belongs to another uid (sandbox review E4).
- **The Remote Toolbox socket is per Mac** now,
  `/run/macbox/UID/INSTANCE/toolbox`; `mactool` picks it from
  `MACBOX_INSTANCE`, or the only Mac that runs, or `main`.
- **The kernel HFS driver parses Mac-written volumes as root** when
  macbox-start/macbox-run delete "Shutdown Check" (`shutdownwarn` skips it).

## Round 3 integration: open items (docs/integration-round3.md)

Cards (docs/cards.md):
- **0041 matches the frame buffer by address alone.** On DAFB Quadras the
  onboard frame buffer (0xF9000E00) is inside slot 9's standard space; a
  slot-9 declaration ROM on such a machine would make Linux call DAFB
  "Generic NuBus" and lose its palette. NuBus Quadras have no physical slot
  9 and the Q610's card is in slot E, so no target machine is affected.
- **No-CLUT warnings in desktop mode**: video_desk does not check the card;
  only S10cards' boot line warns (cards-runbook.md says so).

Remote Toolbox (docs/remote-toolbox.md):
- **Memory peaks for large clipboards**: a 256 KB Mac clipboard costs about
  1-2.3 MB of transient heap in macbox (UTF-8 copy, frame, output buffer).
  On 8-10 MB machines lower the clipboard limit or build replies in place.
- **maccopy can lose to a lazily exported scrap**: when the agent comes to
  the front for a CLIP_SYNC, an application that exports its private scrap
  on suspend (ZeroScrap + PutScrap) overwrites the Linux text, and maccopy
  still exits 0. Note Pad and the Linux Terminal export at once, so the test
  does not see it.
- **The agent shows a modal alert when it is started outside macbox.** On
  the .hda the agent is only on macbox's own volume (sda6) since round 3, so
  a native boot never runs it; any other disk that boots natively and has
  the agent in Startup Items shows the alert at every start.
- **macask prints the typed text even when Cancel is clicked** (the exit
  status says which button). **macfile** prints raw MacRoman bytes for
  non-ASCII names (ExtFS passes names through unchanged).
- **Test gaps**: no test for the "agent not running" (60 s, exit 69) and
  agent Quit paths; selftest case 13 (truncated frame) prints "ok" without
  a check (the PING after it is the real check).

Desktop (docs/desktop.md):
- **desk itself still runs as root** (frame buffer and input devices); its
  programs and the windowed Mac run as the session user. A privileged
  starter that hands the descriptors to an unprivileged desk is the plan
  (section 8).
- **send_msg drops messages on EAGAIN**, including a DESK_WINDOW reply (the
  client then waits forever) and key-up events (a key stays down in the
  Mac). Unlikely with the 32 KB send buffer. No cap on the total size of
  window buffers (16 clients x 8 windows x 768 KB would exhaust a 10 MB
  machine; clients are the session user's programs).
- **desk is a 666 KB static glibc binary** in the initramfs: about 650 KB
  of RAM on every RAM-disk boot, also without "desktop". `--gc-sections`
  saves 24 bytes; a musl build (as doas has) is the way to shrink it.
- **1-bit path untested** (the SE/30 is a target); polling cost measured on
  QEMU, where reading VRAM costs as much as reading RAM.
- **Mac in a window and the desktop going away**: the Mac keeps running
  without a screen (the watchdog stays fed) until macbox is stopped; it is
  not shut down cleanly.

## Snapshots and clones (prototype)

`macbox --snapshot-save` / `--restore` / `--overlay` (docs/snapshots.md)
work in QEMU q800: a clone is at the Finder 1.8 s after start against
13.9 s for a cold boot. Not done: snapshot of a clone (chained deltas),
CD-ROM media, sound, serial I/O, UDP tunnel and open `.LinuxPTY` sessions
at snapshot time (the snapshot waits), S50macbox integration, real
hardware. The ExtFS directory is shared by all clones (not copy-on-write).
`pwrite()` from Mac memory at address 0 returns EFAULT on this kernel;
macbox copies page 0 through a buffer and writes the rest directly (the
kernel cause was not investigated). Snapshot files and deltas are
created 0600 and only trusted snapshots are loaded (docs/snapshots.md
section 10); writable floppies make the snapshot wait. The base-disk
identity is sampled, not a full hash. Snapshots have no signature: trust
is by file ownership.
