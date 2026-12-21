# Quadra test plan: address translation changes

This plan compares a baseline Quadra kernel with kernels that change how
the 68040 translates user addresses. Run it on the Quadra 610 when the
patched kernels are built. Nothing in it has run on the Quadra yet.

Background, from [Quadra performance builds](quadra-speed.md): in a MacBox,
Speedometer 4.02 rates the Quadra at 88 to 90% of a Centris 610 overall,
with Graphics at 84 to 86%, but CPU only 0.52 to 0.53 against the
Centris's 0.80 (65 to 66%). Plain user loops run at the full 68040 cycle
count, so the loss is not in plain instruction execution. Native Mac OS
on a 68040 maps its memory through the transparent translation registers
and never misses in the address translation cache (ATC). Under Linux each
4 KB user page needs one of the 64 data and 64 instruction ATC entries.
Linux maps the 040's page-table pages write-through (`head.S` sets
`m68k_pgtable_cachemode` to `_PAGE_CACHE040W`; `mmu_page_ctor()` calls
`nocache_page()`, which means write-through there), and the table walker
does not read through the data cache, so a miss costs a table search in
memory. The candidate fixes are below. What was built, its boot switches
and the tests (`tools/speed/tt-window-test.c`, `tools/speed/tlb-torture.c`,
`speedprobe -T`) are in [Quadra address translation](quadra-mmu.md):

* **A**: cacheable page-table pages on the 68040.
* **B**: 8 KB pages on the 68040.
* **C**: a transparent translation window over a running Mac's RAM,
  switched at each context switch.
* **D**: other changes that cut the number or cost of ATC misses.

Each fix is a numbered patch in `patches/kernel/`. Measure each one on its
own against the baseline, then the combination that will ship.

## Rules

* Run benchmarks on the Quadra one at a time. Check that no other agent
  is measuring on it, and take `/tmp/bench.lock` if others share it.
* Do not read the framebuffer (VNC screenshots) and do not poll over SSH
  while a timed test runs. A screenshot during a Speedometer test cut one
  graphics score from 0.54 to 0.36.
* Keep the same userland for every kernel. Change only the kernel and
  its boot options between runs.
* Record everything under `out/quadra-mmu/KERNEL/` on the build machine,
  where `KERNEL` is `base`, `A`, `B`, `C`, or a combination like `A+B`.
  Put the figures that matter in [quadra-speed.md](quadra-speed.md) and
  the pull request.
* A QEMU timing is not a Quadra measurement. QEMU has no 68040 ATC; its
  own software TLB puts a knee near 2 to 4 MB in the curves.

## 1. Build

Use a docker volume of your own. Another agent may be building in
`apple-linux-work` or `apple-linux-work-hda`.

```sh
BUILD_VOLUME=apple-linux-work-mmu M68K_PROFILE=quadra scripts/build.sh
```

For each kernel, record the commit, the patch list, `uname -v` after
boot, the md5 of `vmlinux.stripped`, and `out/quadra-speed/kernel.config`.
Build the baseline from the same commit without the new patches. If a
patch has a boot option that turns it off (for example a kernel
command-line switch), a single kernel can serve as both baseline and
patched kernel. Use the switch, and record the command line of each boot.

`speedprobe` comes from `macbox/speedprobe.c` and is installed as
`/usr/bin/speedprobe`. If the Quadra's copy predates `-a`, copy the
static binary from `out/quadra-speed/rootfs-extra/usr/bin/speedprobe` to
`/var/tmp/speedprobe` and use that path.

## 2. Install a kernel, and get back

Install the kernel the way the current image was installed: a rebuilt
HDA (see [Quadra performance builds](quadra-speed.md)), or a new
`vmlinux` on the `Linux Boot` HFS partition, which Linux may mount (see
[disk boot](disk-boot.md)). Before you boot a patched kernel, make sure
you can get back without Linux:

* Keep the baseline kernel on the `Linux Boot` partition under another
  name.
* Know how to stop Penguin's automatic start: hold Shift while Mac OS
  starts, or Cancel during Penguin's 3 s delay. Then point Penguin back
  at the baseline kernel.
* Keep a copy of the HDA image on the build machine.

A kernel that fails to boot, oopses, or fails a safety check in section 8
is reverted at once. Report it, and do not measure it.

## 3. Record the state after every boot

Save this output to `out/quadra-mmu/KERNEL/state.txt` after each boot,
with the desktop idle and no MacBox running:

```sh
uname -a; cat /proc/cmdline; cat /proc/cpuinfo; free; cat /proc/meminfo | head -8
ps -o pid,stat,nice,time,args          # or busybox ps
dmesg > /var/tmp/dmesg-KERNEL.txt
md5sum /usr/bin/macbox /usr/bin/desk /usr/sbin/macbox-local /usr/bin/speedprobe
```

Check the kernel's own report of the change. Each patch should print one
line at boot (for example cacheable page tables, page size, or the
reserved window and its physical address). Copy that line into the state
file. `speedprobe -a` prints the page size on its first line.

## 4. ATC curves (speedprobe -a)

With no MacBox running and the desktop idle:

```sh
speedprobe -a -r 5 > /var/tmp/atc-KERNEL-1.txt   # about a minute
speedprobe -a -r 5 > /var/tmp/atc-KERNEL-2.txt
speedprobe -a -r 5 -C > /var/tmp/atc-KERNEL-c.txt # C reference loops
speedprobe -q > /var/tmp/probe-KERNEL.txt        # the full quick table
```

`-a` touches places spread one per 4 KB or 8 KB over working sets from
16 KB to 8 MB: loads, stores, and code jumps through stubs on each page.
Each row compares that with a control that touches as many cache lines
packed into a few pages. Both use the same cache sets in the same order,
so `miss_ns` and `miss_cy` are the cost of the translations alone. Up to
256 places, everything stays in the 4 KB caches. Past that, both the test
and the control also miss in the cache, so the spread test may pay a
little more for scattered DRAM rows. Read the knee in the clean region.

Expected on the baseline (inferred from the 68040 manual, not measured):

* Data and code are covered up to 256 KB at a 4 KB stride. At an 8 KB
  stride with 4 KB pages, only even page numbers are used, which fills
  only 8 of the 16 ATC sets, so the knee is also at 256 KB.
* Past the knee, `miss_cy` is the full table-search cost.

What each fix should change:

| Fix | Knee at 4K stride | Knee at 8K stride | Miss cost past the knee |
|---|---|---|---|
| Baseline | 256 KB | 256 KB | baseline |
| A, cacheable tables | 256 KB | 256 KB | lower |
| B, 8 KB pages | 512 KB | 512 KB | about the same |
| C, window | unchanged: the probe's memory is not a Mac's | unchanged | unchanged |

Check also that the full `speedprobe -q` table still shows ratios near
1.0 for `anon`, `file` and `shared` mappings. Under fix A that confirms
user pages kept their copyback cache mode. Store ratios of 2 or more
would mean write-through pages; several times slower would mean uncached
pages. The `page_walk` line gives a second estimate of one data ATC miss.

Fix C has to be measured from inside a Mac. Only Speedometer does that
here (section 5). If the patch gives user programs a way to ask for the
window (the call MacBox uses), add a matching option to speedprobe and
run the curves inside the window too. They should show no knee.

## 5. Speedometer 4.02

Run it in a MacBox exactly as in
[Quadra performance builds](quadra-speed.md#speedometer-402), with the
same build and settings. Run it alone twice, then once with an idle Quill
Mac in the background. Record the Mac's `--ramsize` from `ps` and the
screen depth.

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

| Figure | Centris 610 | base | A | B | C | shipped |
|---|---:|---:|---:|---:|---:|---:|
| CPU | 0.80 | | | | | |
| Graphics | 0.66 | | | | | |
| Disk | 0.77 | | | | | |
| Math | 3.50 | | | | | |
| Overall | 0.80 | | | | | |
| Dhrystones | 0.88 | | | | | |
| Towers / QuickSort / Bubble | 0.94 / 0.79 / 0.77 | | | | | |
| Queens / Puzzle / Permute | 0.81 / 0.81 / 0.83 | | | | | |
| Int. Matrix / Sieve | 0.78 / 0.83 | | | | | |
| 1 / 2 / 4 / 8 bit graphics | 0.85 / 0.85 / 0.86 / 0.85 | | | | | |

The target is CPU at 0.64 or more (80% of the Centris) with Graphics,
Disk and Overall no lower than the baseline. Alone, CPU varied from
0.523 to 0.530 between runs and builds on 21 December. Treat a change of
0.02 or less as noise. Run a third pass for any result within 0.03 of
the baseline.

Speedometer times itself with the Mac's clock. Check that the guest clock
stays right on each kernel with `tools/appmacs/clock-probe.sh` while the
CPU tests run (see [checking the guest clock](quadra-speed.md#checking-the-guest-clock)).
A clock that runs fast would lower every score with no real loss.

## 6. Idle cost (steal probe)

```sh
doas sh /var/tmp/steal-probe.sh -n -F -p /var/tmp/speedprobe
```

Run it in each of these states, as in
[measuring it again](quadra-speed.md#measuring-it-again):

| State | base | patched |
|---|---:|---:|
| No Mac | | |
| Idle Speedometer in front | | |
| Idle Quill in the background, desktop Finder in front | | |

On 21 December the share with no Mac was 85 to 86%. Fix C adds work to
every context switch: a rise in the idle cost of a Mac, or a fall in the
no-Mac share, is the price of that work. Fix A should not change the
no-Mac figure.

## 7. Launch time

Use `launch.sh` (from `out/quadra-steal/overnight/tools/`, run as `mac`
on the Quadra) and the `desk.log` stamps, as in
[launch time](quadra-speed.md#launch-time). Time from `desk-import` to
the window:

* Speedometer alone, twice.
* Quill alone, twice. It is staged from `/Volumes/SCSI`, which varies by
  10 s or more; compare "Finder idle after macbox start" as well.
* Quill behind an idle front Speedometer, once.

The baseline: Finder idle 20 to 22 s after macbox started when alone,
and the Speedometer window 33.5 to 36.6 s after the command. Fix B
changes how memory is mapped and faulted in, and fix C reserves memory
at boot, so check both.

## 8. Safety checks

Run all of these on every patched kernel before the timed tests, and
again at the end. Any failure stops the measurement.

1. **dmesg clean.** After boot and after each test:
   `dmesg | grep -i -E 'oops|bug|bad (page|pmd|pte|pgd)|unable to handle|kernel panic|segfault|access error|page allocation failure|oom'`
   prints nothing new.
2. **Processes.** `ps` shows no process in state D, T or Z that was not
   there on the baseline, and no test left a process stopped.
3. **Two Macs at once.** Launch Speedometer and Quill together. Both
   windows appear and come to the front when clicked. Type in Quill
   while Speedometer runs its CPU tests, and check that Quill's text is
   right (no memory from the other Mac shows up). Quit both with
   Command-Q; both exit 80 within about 6 s.
4. **Fork and exec of a Mac.** A Finder launch runs `doas`,
   `macbox-local`, `macbox-ns`, `macbox-init` and then `macbox`. Repeat
   five launches and quits of Speedometer in a row. Check the
   `/var/log/macbox-*.log` of each for mmap or fault errors. Also start a
   Mac from a snapshot (the desk's `macbox-local --prepare` snapshot
   checks after a desk restart), which maps Mac RAM from a file.
5. **Signals and stops.** `kill -USR2` a running Mac twice and check the
   samples in its log. `kill -STOP` it for 10 s, run
   `speedprobe -a -M 2` meanwhile, then `kill -CONT` it and check that it
   still responds.
6. **Memory pressure.** With two Macs open, run `speedprobe -a` (8 MB)
   and check `free` and dmesg afterwards. On fix C, check that the
   reserved window leaves enough RAM for the desktop: the Quadra has
   48 MB (`MemTotal` 47664 kB on 20 December).
7. **No leak through the window (fix C only).** While a Mac runs with the
   window on, run as another user
   `speedprobe -L ADDR -M MB` where ADDR and MB are the window's logical
   address and size from the kernel's boot line or the MacBox log. It
   writes a pattern there, sleeps so the Mac runs, and checks every
   word, for 20 s. It must print `passed`. Then check that the Mac is
   still fine. A transparent window left enabled for another task would
   show up as changed words here, or as a crash in the Mac. Run it also
   at an address outside the window. If the patch lets `ptrace` read a
   Mac, check that `gdb` or `/proc/PID/mem` reads the Mac's memory
   correctly, if either is installed.
8. **Wi-Fi up.** Both `bluescsi-wifi` workers run, the interface has its
   address, and `ping -c 3` to the gateway works. SSH still connects.
9. **Clean shutdown.** `poweroff` or `reboot` ends cleanly, and the next
   boot does not force a check of the root filesystem.

## 9. 68030 and the portable kernel

Every patch must leave the 68030 machines (IIcx, SE/30, LC II) as they
are. Either it is compiled only for the 68040 (`CONFIG_M68040` without
`CONFIG_M68030`, as in the quadra profile) or it is selected at run
time on `CPU_IS_040`. Check that:

* the portable profile builds (`BUILD_VOLUME=apple-linux-work-mmu scripts/build.sh`);
* the portable kernel boots in QEMU (`scripts/qemu-test.py`, default
  commands, `trapbench` included) and `speedprobe -a -q -M 2` runs. QEMU
  emulates a 68040, so this tests the patched 040 code paths in the
  portable kernel, not 68030 behaviour;
* if the patch touches code shared with the 68030 MMU, the kernel also
  boots on the IIcx or in Snow's SE/30 (see [IIcx test](iicx-test.md)).

## 10. Order and time

For each kernel, about two hours on the Quadra:

1. Install and boot; record the state (section 3); safety checks 1, 2
   and 8.
2. `speedprobe -a` twice and `-C` once, `speedprobe -q` (5 minutes).
3. Steal probe with no Mac (2 minutes).
4. Speedometer alone twice, then with Quill behind (35 minutes).
5. Steal probe with a front and a background Mac (5 minutes).
6. Launch times (20 minutes).
7. Safety checks 3 to 7 and 9 (30 minutes).

Measure the baseline first on the same day, with the same userland.

## Results to report

For each kernel: the ATC knee and the miss cost at 1 MB and at 8 MB (load,
store and code, at both strides); Speedometer CPU, Graphics, Disk, Math
and Overall against the Centris 610; the steal-probe shares; launch
times; and the outcome of each safety check. Say what was measured and
what was inferred, and which kernel and userland each figure comes from.
