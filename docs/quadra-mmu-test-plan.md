# Quadra test plan: address translation changes

This plan measures the five address translation changes of
[Quadra address translation](quadra-mmu.md) on the Quadra 610. One kernel
holds all of them; each has its own switch. Nothing in it has run on the
Quadra yet. Install and roll back with the deploy kit's `INSTALL.md`
(`out/quadra-mmu/kit/` on the build machine).

Background, from [Quadra performance builds](quadra-speed.md): in a MacBox,
Speedometer 4.02 rates the Quadra at 88 to 90% of a Centris 610 overall,
with Graphics at 84 to 86%, but CPU only 0.52 to 0.53 against the
Centris's 0.80 (65 to 66%). Plain user loops run at the full 68040 cycle
count, so the loss is not in plain instruction execution. Native Mac OS
on a 68040 maps its memory through the transparent translation (TT)
registers and never misses in the address translation cache (ATC). Under
Linux each 4 KB user page needs one of the 64 data and 64 instruction ATC
entries. The 040's page tables are cached write-through (`head.S` sets
`m68k_pgtable_cachemode` to `_PAGE_CACHE040W`). Whether the table walker
reads through the data cache is not confirmed (recalled from the MC68040
manual as "no"); `speedprobe -a` measures what a miss costs either way.

## The cases

| Case | Kernel command line | MacBox switch | What it turns on |
|---|---|---|---|
| base | `m68k_tlb_pages=0` | `MACBOX_KFLUSH=0` | nothing new (counters only) |
| range | (no `m68k_tlb_pages`) | `MACBOX_KFLUSH=0` | 0099: small ATC ranges flushed page by page |
| kflush | `m68k_tlb_pages=0` | `MACBOX_KFLUSH=1` (default) | 0100: BlockMove and line/page cache flushes in the trap |
| ktt | `m68k_tlb_pages=0 m68k_ktt=wt` | `MACBOX_KFLUSH=0` | 0101: write-through supervisor TT over kernel RAM |
| window | `m68k_tlb_pages=0 macbox_tt=16M@16M` | `MACBOX_KFLUSH=0`, `MACBOX_TT=1` against `MACBOX_TT=0` | 0102: user TT window over a 30 MB Mac's top 14 MB, ROM and PVSR |
| all | `macbox_tt=16M@16M` | defaults | everything except `ktt` (0101 and 0102 both use ITT0/DTT0) |
| nopte | `macbox_tt=16M@16M,nopte` | defaults | proof that the TT is engaged; no timings |
| low | `macbox_tt=16M@0` | defaults against `MACBOX_TT=0` | 0185/0186: kernel at physical 16 MB, user TT window over all of a 14 MB Mac (section 11) |
| low-nopte | `macbox_tt=16M@0,nopte` | defaults | proof that the TT serves low memory and the system heap too; no timings |

Kernel parameters go into Penguin's command line (`INSTALL.md` says
how). When nobody can change Penguin's settings at the Mac, build one
kernel per case with the parameters inside it instead: patch 0103 adds
`CONFIG_BOOTPARAM_APPEND`, which appends `CONFIG_BOOTPARAM_STRING` to
the line Penguin passes (the root device stays Penguin's) and logs
`Built-in parameters appended: ...`. `tools/quadra-mmu-variants/CASE/fragment`
holds the options for each case:

```sh
M68K_PROFILE=quadra KERNEL_EXTRA=tools/quadra-mmu-variants/window scripts/build.sh
# -> out/quadra-speed/vmlinux-test (unstripped)
```

Write the stripped kernel over the contents of `vmlinux` on "Linux Boot"
(same file, so Penguin's alias still finds it) and set
`/etc/boot-cmdline` to Penguin's line plus the case's parameters, or rcS
treats the boot as untrusted (no autologin, no Mac). `range` carries
`m68k_tlb_pages=32`, the default, only so its boot line names it;
`ktt-range` is `m68k_ktt=wt` without `m68k_tlb_pages=0`. The MacBox switches go into `/run/macbox-switches` and apply to the
next Mac launched, without a reboot:

```sh
printf 'MACBOX_KFLUSH=0\n' | doas tee /run/macbox-switches
printf 'MACBOX_TT=0\nMACBOX_KFLUSH=0\n' | doas tee /run/macbox-switches
doas rm -f /run/macbox-switches          # both on (the defaults)
```

Every Mac's log, `/var/log/macbox-box*-*.log`, shows which were in force:
`flags 7f` (KFLUSH on) or `flags 3f` (off), and `TT window 0x1000000-...`,
`TT window off (MACBOX_TT=0)` or `TT window not used: <reason>`. Check
those lines for every run; a run whose lines do not match its case does
not count.

## Rules

* Run benchmarks on the Quadra one at a time. Check that no other agent
  is measuring on it, and take `/tmp/bench.lock` if others share it.
* Do not read the framebuffer (VNC screenshots) and do not poll over SSH
  while a timed test runs. A screenshot during a Speedometer test cut one
  graphics score from 0.54 to 0.36.
* Keep the same userland for every case. Change only the kernel
  command line and `/run/macbox-switches` between runs.
* Record everything under `out/quadra-mmu/CASE/` on the build machine.
  Put the figures that matter in [quadra-speed.md](quadra-speed.md) and
  the pull request.
* A QEMU timing is not a Quadra measurement. QEMU has no 68040 ATC; its
  own software TLB puts a knee near 2 to 4 MB in the curves.

## 1. Install, and get back

Follow `INSTALL.md` in the kit. It adds the new kernel to the
`Linux Boot` volume beside the working one, under another name, and
installs the userland files. The working kernel stays on the volume, and
Penguin can be pointed back at it from Mac OS (hold Shift while Mac OS
starts, or Cancel during Penguin's 3 s delay). Keep a copy of the HDA
image on the build machine.

A kernel that fails to boot, oopses, or fails a safety check in section 8
is reverted at once. Report it, and do not measure it.

## 2. Record the state after every boot

Save to `out/quadra-mmu/CASE/state.txt`, desktop idle, no MacBox running:

```sh
uname -a; cat /proc/cmdline; free; head -8 /proc/meminfo
dmesg | grep -E 'm68k:|macbox_tt'
cat /proc/m68k_atc
md5sum /usr/bin/macbox /usr/bin/desk /usr/sbin/macbox-local /usr/bin/speedprobe
cat /run/macbox-switches 2>/dev/null
```

The boot lines must match the case:

```
m68k: ATC range flush page by page up to 32 pages      (range, kflush... ; "off" with m68k_tlb_pages=0)
m68k: kernel TT window off                             (ktt: "0-64M write-through (0003a000)")
macbox_tt: 16M at 0x1000000 reserved for one MacBox (TT 01008020)   (window, all; nopte adds ", test mode nopte")
```

`MemTotal` drops by 16 MB when the window is reserved (about 31 MB left
of 48 MB).

## 3. First: how often do the costly events happen?

Before any comparison, on the `all` boot, measure the rates the changes
act on. This decides whether the rest is worth the time (see "What to
expect" in [quadra-mmu.md](quadra-mmu.md)).

1. Launch Speedometer as in section 5 and wait at its main window.
2. `cat /proc/m68k_atc > /var/tmp/atc-0.txt`, and for the Mac's main
   thread `grep '^MacBox' /proc/PID/status > /var/tmp/mb-0.txt`
   (PID: the `macbox` process with the largest `VmSize`).
3. Run only the CPU tests (Speedometer's CPU benchmark; about a minute).
   Do not touch the Quadra meanwhile.
4. Read both again into `atc-1.txt` and `mb-1.txt` and subtract
   (32-bit counters, they wrap). `kill -USR2 PID` also prints
   `per second: atrap .. emulop .. priv .. irq ..` in the Mac's log.

Report per second of the CPU test: `switch_mm`, `flush_mm`, `range_*`,
`page`, `all`, `kernel_*`, `kflush_*`, and the Mac's A-trap, EmulOp and
privileged-instruction rates. Rates near idle (30 to 80 switches and
about 700 traps a second) bound the gain from cases `range`, `kflush` and
`ktt` to about 1 to 2.5%.

## 4. ATC curves (speedprobe -a)

With no MacBox running and the desktop idle, on `base` and on `window`:

```sh
speedprobe -a -r 5 > /var/tmp/atc-CASE-1.txt      # about a minute
speedprobe -a -r 5 > /var/tmp/atc-CASE-2.txt
speedprobe -a -r 5 -C > /var/tmp/atc-CASE-c.txt   # C reference loops
speedprobe -q > /var/tmp/probe-CASE.txt           # the full quick table
doas speedprobe -a -r 5 -T > /var/tmp/atc-CASE-T.txt   # window boots only
```

`-a` touches places spread one per 4 KB or 8 KB over working sets from
16 KB to 8 MB: loads, stores, and code jumps through stubs on each page.
Each row compares that with a control that touches as many cache lines
packed into a few pages, in the same cache sets and order, so `miss_ns`
and `miss_cy` are the cost of the translations alone. Read the knee in
the clean region.

Expected (inferred from the 68040 manual, not measured):

| Case | Knee at 4K stride | Knee at 8K stride | Miss cost past the knee |
|---|---|---|---|
| base, anonymous memory (`-a`) | 256 KB | 256 KB (8 of 16 ATC sets used) | the table search, `miss_cy` |
| ktt, anonymous memory | 256 KB | 256 KB | about the same (user pages still miss) |
| window, inside the window (`-a -T`) | none | none | about 0: the TT never misses |
| window, anonymous memory (`-a`) | 256 KB | 256 KB | as base |

If `-a -T` shows the same knee as `-a`, the TT is not engaged: stop and
report it. The full `speedprobe -q` table should still show ratios near
1.0 for `anon`, `file` and `shared` mappings (copyback user pages).

## 5. Speedometer 4.02

Run it in a MacBox as in
[Quadra performance builds](quadra-speed.md#speedometer-402), with the
same build and settings, alone, twice per case; then once with an idle
Quill Mac in the background.

**RAM size and launch order.** On a boot with `macbox_tt=16M@16M`, the
first application Mac launched on automatic size gets 30 MB and the
window; one launched while it runs gets its normal size and no window.
So:

* Give Speedometer no size in MacBox Settings (automatic). Launch it
  first, before Quill or any other Mac.
* Check its log: `RAM 30 MB at 0x00000000` and the `TT window` line
  (or `TT window off (MACBOX_TT=0)` and its usual 6 MB for the
  comparison run), and `grep owned /proc/m68k_atc` shows 1 while it runs
  with the window.
* Compare `MACBOX_TT=1` against `MACBOX_TT=0` on the same boot. A 30 MB
  Mac in ordinary pages cannot be mapped while the window's 16 MB stay
  reserved (the kernel refuses the mmap), so with `MACBOX_TT=0`
  `box-resolve` gives the usual automatic size: 30 MB in the window
  against 6 MB outside it. Speedometer's CPU and Graphics tests do not
  depend on the Mac's RAM size.
* For the `base`, `range`, `kflush` and `ktt` cases there is no window,
  and Speedometer gets its usual 6 MB. To compare a case with `window`,
  use the `MACBOX_TT=0` run of the window boot as its base.
* Quill, launched second, must show `TT window not used` or no TT line,
  and `RAM 8 MB` or its usual size.

**Does the application run in the window?** During the CPU tests send
`kill -USR2 PID` ten times, one a second (not more often: each sample
costs the Mac a signal), and count the `sample pc` lines whose `pc` or
`a7` is 0x01000000 or above. Report the fraction. Under 50% means the
application's code and stack are mostly outside the window, and the
window cannot help much.

Procedure (640x480, as used on 21 December): launch Speedometer from the
desktop Finder; click (320,200) on the splash; click "Not Yet" (375,290);
wait about 25 s for Hardware Information; click (450,150); press
Command-A (Run All Tests), then Return. About 1.5 to 3.5 minutes later
the disk dialog asks for a drive: press Return (the Unix volume). At the
end, "The tests are done!": press Return, then click (430,132) to bring
the Performance Test window to the front. Take one screenshot then, not
before. Answer "No" (263,215) to saving the Machine Record. Tools that
drive this over VNC are in `out/quadra-steal/overnight/tools/`
(`vnc.py`, `run.sh`, `launch.sh`, `quitfront.sh`).

Record, for each run:

| Figure | Centris 610 | base | range | kflush | ktt | window TT=0 | window TT=1 | all |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| CPU | 0.80 | | | | | | | |
| Graphics | 0.66 | | | | | | | |
| Disk | 0.77 | | | | | | | |
| Math | 3.50 | | | | | | | |
| Overall | 0.80 | | | | | | | |
| Dhrystones | 0.88 | | | | | | | |
| Towers / QuickSort / Bubble | 0.94 / 0.79 / 0.77 | | | | | | | |
| Queens / Puzzle / Permute | 0.81 / 0.81 / 0.83 | | | | | | | |
| Int. Matrix / Sieve | 0.78 / 0.83 | | | | | | | |
| 1 / 2 / 4 / 8 bit graphics | 0.85 / 0.85 / 0.86 / 0.85 | | | | | | | |

The target is CPU at 0.64 or more (80% of the Centris) with Graphics,
Disk and Overall no lower than the baseline. Alone, CPU varied from
0.523 to 0.530 between runs and builds on 21 December. Treat a change of
0.02 or less as noise. Run a third pass for any result within 0.03 of
the baseline.

Speedometer times itself with the Mac's clock. Check that the guest clock
stays right with `tools/appmacs/clock-probe.sh` while the CPU tests run
(see [checking the guest clock](quadra-speed.md#checking-the-guest-clock)).

## 6. Idle cost and launch time

Steal probe (`doas sh /var/tmp/steal-probe.sh -n -F -p /var/tmp/speedprobe`)
with no Mac, with an idle Speedometer in front, and with Quill idle in the
background, on `base` and `all`, as in
[measuring it again](quadra-speed.md#measuring-it-again). On 21 December
the share with no Mac was 85 to 86%. The window adds two register loads
to every context switch, and the reserved 16 MB leaves Linux less page
cache.

Launch time with `launch.sh` and the `desk.log` stamps, as in
[launch time](quadra-speed.md#launch-time): Speedometer alone twice, on
`base` and `all`. A 30 MB Mac zeroes nothing up front, but the window's
16 MB is zeroed when the previous owner quits, which may show in the
next launch.

## 7. Engagement check (nopte)

Boot once with `macbox_tt=16M@16M,nopte`. The window then has no page
table entries: only the TT reaches it.

```sh
doas /var/tmp/mmu/bin/tt-window-test   # from the kit; must print "passed",
                         # including "nopte: the owner reads and writes
                         # the window, so the TT is engaged"
doas speedprobe -a -q -M 2 -T | tail -12
grep kflush_skip /proc/m68k_atc
```

Then launch Speedometer (30 MB, first) and let it reach its main window.
If the Mac starts and runs, the TT serves the window for a real Mac. If
it stops with a bus error or the log shows SIGBUS, the TT is not engaged
on the Quadra. Compare `kflush_skip` before and after: if it grows,
`PTESTR` does not report TT hits on the 68040 and the Mac may crash on
stale instructions; record that, because the kernel cache push then
skips window pages (it pushes correctly when the page tables are
present, as in every other case). Do not time anything on this boot.

## 8. Safety checks

Run all of these on the `window` and `all` boots before the timed tests,
and again at the end; checks 1, 2 and 8 on every boot. Any failure stops
the measurement.

1. **dmesg clean.** After boot and after each test:
   `dmesg | grep -i -E 'oops|bug|bad (page|pmd|pte|pgd)|unable to handle|kernel panic|segfault|access error|page allocation failure|oom'`
   prints nothing new.
2. **Processes.** `ps` shows no process in state D, T or Z that was not
   there on the baseline, and no test left a process stopped.
3. **Two Macs at once.** Launch Speedometer, then Quill. Only Speedometer
   holds the window (its log has the `TT window` line, Quill's does not).
   Both windows appear and come to the front when clicked. Type in Quill
   while Speedometer runs its CPU tests, and check that Quill's text is
   right. Quit both with Command-Q; both exit 80 within about 6 s, and
   `macbox_tt_owned` reads 0 afterwards.
4. **Repeated launches.** Five launches and quits of Speedometer in a
   row: each gets the window (`macbox_tt_owned` 1 while it runs, 0 after)
   and its log has no mmap or fault errors. Start a Mac from a snapshot
   too (the desk's `macbox-local --prepare` snapshot after a desk
   restart); a restore does not use the window and must say nothing
   about it.
5. **Signals and stops.** `kill -USR2` a running Mac twice and check the
   samples in its log. `kill -STOP` it for 10 s, run
   `speedprobe -a -M 2` meanwhile, then `kill -CONT` it and check that it
   still responds.
6. **Memory pressure.** With the 30 MB Speedometer and Quill open, run
   `speedprobe -a` (8 MB) and check `free`, the Mac's `VmRSS` and dmesg
   afterwards. No OOM kill.
7. **No leak through the window.** While Speedometer runs its CPU tests
   in the window (so the Mac is writing), run as `mac`:
   `speedprobe -L 1000000 -M 16`. It writes a pattern at the window's
   addresses in its own memory, sleeps so the Mac runs, and checks every
   word, for 20 s. It must print `passed`, and the Mac must still be
   fine. Run it also at `-L 2000000`. Then `ls -l /proc/[0-9]*/fd/ | grep
   macbox-tt` must print nothing: no process keeps the device open.
8. **Wi-Fi up.** Both `bluescsi-wifi` workers run, the interface has its
   address, and `ping -c 3` to the gateway works. SSH still connects.
9. **Clean shutdown.** `poweroff` or `reboot` ends cleanly, and the next
   boot does not force a check of the root filesystem.

## 9. 68030 and the portable kernel

Every patch must leave the 68030 machines (IIcx, SE/30, LC II) as they
are. 0098 to 0100 and 0102 act only when `CPU_IS_040`; 0101 and 0102 are
built only with `CONFIG_M68040` and do nothing without their parameter.
Check that the portable profile builds
(`BUILD_VOLUME=apple-linux-work-mmu scripts/build.sh`) and boots in QEMU
(`scripts/qemu-test.py`). QEMU emulates a 68040, so that tests the 040
paths in the portable kernel, not 68030 behaviour.

## 10. Order and time

About a day on the Quadra:

1. Install (kit), boot `all`; state; safety checks 1, 2, 8 (15 minutes).
2. Section 3, the event rates (15 minutes). Stop and report if they are
   near idle and the window cannot help (section 5's sample fraction
   under 50%): the rest will not reach the target.
3. Boot `nopte`; section 7 (15 minutes).
4. Boot `window`; safety checks 3 to 7; Speedometer `MACBOX_TT=0` and
   `MACBOX_TT=1`, twice each; `speedprobe -a` and `-a -T` (1.5 hours).
5. Boot with `m68k_tlb_pages=0`: Speedometer twice with
   `MACBOX_KFLUSH=0` (`base`) and twice with it on (`kflush`), switched
   through `/run/macbox-switches`; `speedprobe -a`. Boot without
   `m68k_tlb_pages=0` for `range`, and with `m68k_ktt=wt` for `ktt`:
   Speedometer twice each, `MACBOX_KFLUSH=0` (2 hours).
6. Boot `all`: Speedometer twice, steal probe, launch times (1 hour).
7. Boot the old kernel again (rollback check) and record its state.

## 11. Case `low`: the whole Mac in the window (0185, 0186)

Quadra measurement pending: nothing of this has run on the Quadra yet.
One agent, the owner's Quadra, nobody else measuring on it.

**Install and roll back.** Keep the working kernel on "Linux Boot" under
its own name and Penguin's old command line written down; the new kernel
goes beside it. A boot that hangs before the console is reverted at once
(Shift at Mac OS start, or Cancel during Penguin's delay, and point
Penguin back). If Penguin's settings cannot be changed at the Mac, build
the variants: `KERNEL_EXTRA=tools/quadra-mmu-variants/low` (and
`low-nopte`, `high`).

**Boot L = `macbox_tt=16M@0`.** Record section 2's state, and:

```sh
dmesg | grep -E 'm68k: kernel (moved|not moved)|macbox_tt|initrd|Memory:'
grep -E 'macbox_tt|kernel_moved' /proc/m68k_atc
```

Expect `m68k: kernel moved to physical 16 MB; 0-16 MB kept for one
MacBox`, `macbox_tt: 16M at 0 reserved for one MacBox (TT 00008020)`,
`kernel_moved 1`, `macbox_tt_size 16777216`, `MemTotal` about 16 MB lower
than on the old kernel, and the initrd address (`initrd: xxxxxxxx -`)
at or above 0x1700000. A `kernel not moved: ...` line ends this case:
record the reason (and Penguin's initrd address if that is it) and boot
the old kernel.

**Engagement, once: boot `macbox_tt=16M@0,nopte`.** Run
`doas tt-window-test` (must print `passed`, with "nopte: the owner reads
and writes the window" and "base 0: address 0 is in the window"). Then
launch Speedometer first (automatic size: its log must say `RAM 14 MB`
and `TT window 0-0xffffff`) and run its CPU test to the score. If the Mac
starts and finishes, the 68040's TT serves low memory, the trap tables
and the system heap (there are no page table entries for them). Read
`grep kflush_skip /proc/m68k_atc` before and after: it must not grow.
Take no timings from this boot.

**Timings, on boot L.** Desktop idle, no other Mac:

```sh
speedprobe -a -r 5 > /var/tmp/atc-low.txt
doas speedprobe -a -r 5 -T > /var/tmp/atc-low-T.txt   # no knee expected
```

Speedometer 4.02, CPU test, automatic size (14 MB), launched first,
5 runs each way, alternating in pairs (window, ordinary, window, ...):

* window: `doas rm -f /run/macbox-switches` (default);
  the log must say `RAM 14 MB` and `TT window 0-0xffffff: Mac RAM 0-14 MB
  (all of it ...)`, and `grep owned /proc/m68k_atc` gives 1 while it runs;
* ordinary: `echo MACBOX_TT=0 | doas tee /run/macbox-switches`;
  the log must say `TT window off (MACBOX_TT=0)` and `RAM 14 MB`.

Each run once with the window visible and once minimised (the CPU test
with the Mac's window minimised, as in [Quadra performance
builds](quadra-speed.md)). Per run record the CPU score, the Mac's CPU
share (steal-probe line or `top -b -n 1` just after the test), and
`/proc/m68k_atc` before and after the CPU test. Ten `kill -USR2` samples
during one window run: `pc` and `a7` must all be below 0x01000000 (in the
window). A run whose log lines do not match its case does not count.

**Boot H = `macbox_tt=16M@16M`** for the reference: Speedometer at
**30 MB** (automatic size gives it while the window is free), 5 runs with
the window and 5 with `MACBOX_TT=0` (which then gets its usual 6 MB,
section 5), visible and minimised as above.

**Decide**, on medians (noise is 0.02):

| Result | Meaning |
|---|---|
| L window ≥ L ordinary + 0.03 | worth keeping |
| L window ≥ 0.64, visible or minimised | meets the checkpoint |
| L window ≥ H window + 0.02 | low memory and the system heap matter |
| every window case < its ordinary + 0.02 | ATC misses are not the gap: record it and stop TT work |

Put the medians, the CPU shares and the ATC counters per second in
[quadra-speed.md](quadra-speed.md) and the pull request.

## Results to report

For each case: the event rates of section 3; the ATC knee and the miss
cost at 1 MB and at 8 MB (load, store and code, both strides), with and
without `-T`; the fraction of samples in the window; Speedometer CPU,
Graphics, Disk, Math and Overall against the Centris 610; the steal-probe
shares; launch times; and each safety check. Say what was measured and
what was inferred, and which kernel, command line and switch file each
figure comes from.
