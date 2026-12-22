# Snow bench: MacBox on an emulated SE/30

`tools/speed/snow-bench.py` measures one build of Copland (a "variant": the
kernel and userland of a worktree) the same way every time:

1. It builds the variant and makes a 16 MB SE/30 disk.
2. It boots that disk in Snow.
3. It runs Speedometer 4.02's CPU test N times with the MacBox window
   visible, then N times with it minimised.
4. It reads the scores off the screen.
5. It writes JSON with a cycle profile and exact kernel event counts.

All figures are in Snow's emulated 68030 clock (15.6672 MHz). Snow's CPU
timing matches Speedometer's real SE/30 record to about 5%
(out/se30cmp/REPORT.md). The figures are **not** measurements of a real
SE/30 or Quadra. The bench is for comparing variants and for finding where
the cycles go.

## Usage

```sh
# once: the profiler build of snowdrive (about 1 minute after the first build)
PROFILER=1 tools/snowdrive/build-linux.sh

# build a variant and run it: 3 visible and 3 minimised CPU tests
tools/speed/snow-bench.py all main --tree /path/to/worktree -n 3

# the same in two steps; run again without rebuilding
tools/speed/snow-bench.py build main --tree /path/to/worktree
tools/speed/snow-bench.py run main -n 3

# compare two variants; analyse stored runs again after a change to the analysis
tools/speed/snow-bench.py report main quiet-desk
tools/speed/snow-bench.py reanalyse main
```

If this Mac's Docker is down or short of disk, add
`--docker-host USER@HOST --ssh-key KEY` to `build` or `all`. The docker
steps then run on that Mac through `tools/speed/snow-bench/remote-docker`
(see "Building on another Mac" below).

Run options:

| option | default | |
|---|---|---|
| `-n N` | 3 | tests per window state |
| `--visible N`, `--minimised N` | `-n` | set the two counts separately |
| `--profile CYCLES` | 20000 | profiler sample interval (jittered by ±50%); 0 turns profiling off |
| `--chunk-ms MS` | 2000 | step for the counts, the counters and the screens (model ms) |
| `--min-wait-s S` | 100 | model seconds that a minimised test gets before the window is restored |
| `--keep-disk`, `--keep-ram` | off | keep the run's disk clone, or the 16 MB RAM dumps of the profiles |

Inputs that stay out of git: the Quadra ROM (`images/quadra.rom` in the tree,
or the main checkout's copy), the clean System 7.5.3 disks
(`out/system753/` of the main checkout, or `COPLAND_SYSTEM753`), Speedometer
(`~/Downloads/Speedo402.sit`, or `SPEEDOMETER_SIT`), and the SE/30 ROMs in
`~/repo/retro-writer/emulation` (`SNOW_ROMS`).

Results go to `out/snow-bench/VARIANT/` in the main checkout, which git
ignores. Set `SNOW_BENCH_OUT` to put them elsewhere. They outlive the
worktree that made them.

A run takes about 8 minutes on an M-series Mac for 3+3 tests, because
`--hold` lets Snow run at full host speed. The variant's build takes as long
as `scripts/build.sh` does.

## What `build` does

1. It builds the bench kernel: the tree's kernel and `patches/kernel` with the
   command line built in (`CONFIG_BOOTPARAM`, via `KERNEL_EXTRA` →
   `out/vmlinux-test`). Penguin's copy of the line is not reliable on a 24-bit
   SE/30 with more than 8 MB (patches/kernel/0091).
2. It builds the userland with `SKIP_KERNEL=1 scripts/build.sh` in the docker
   volume `--volume`, default `apple-linux-work-bench`.
3. It repacks the initramfs:
   - it adds the Quadra ROM as `/etc/macbox/ROM`;
   - it sets `nosound true` in every MacBox profile (with sound on, Snow's
     audio stalls Speedometer after "The tests are done!");
   - on a tree whose `S05machine` gives machines of 12 MB or less no console
     Mac (main since #72), it lowers that cap to 11 MB in the bench's
     initramfs only. The 16 MB SE/30 has 12.1 MB of MemTotal, so without this
     Speedometer never opens. The build prints a line when it does this;
   - it writes `System.map`, the m68k `syscall.tbl` and the symbols of
     macbox and desk.
4. It makes the disk with this checkout's `scripts/make-hda.sh`:
   - command line
     `root=/dev/sda5 ... macbox desktop showmac rootshell mac_ram=16M`;
   - the Mac volume is the clean console disk with Speedometer 4.02 in
     Startup Items;
   - the Mac applications on it (Linux Toolbox, Linux Terminal, PDF
     Printer) are the tree's: the tree's `scripts/install-mac-apps.sh`
     builds them from the tree's sources (Retro68) and installs them
     before `make-hda.sh` runs with `MAC_APPS=0`. Its output is in
     `mac-apps.log`. Before this, the disk got this checkout's builds, so
     a variant that changed the agent was measured with the old agent.

   Linux gets about 12.4 MB and the Mac 4 MB (macbox-start's cut for 24 MB
   or less).

`build` writes `out/vmlinux-test`, `out/initramfs.cpio.gz` and two scratch
folders (`out/snow-bench-kextra`, `out/snow-bench-stage`) in the tree. It
records the tree's HEAD in `image.json`.

## What `run` does

snowdrive runs the model with these options:
- `--model se30 --ram-mb 16 --speed uncapped`;
- `--se30-live`, without which the mouse corrupts Linux memory;
- `--hold`, which stops the model whenever no command is queued, so the
  bench's own time (OCR, file handling) never reaches the guest and every
  run is the same.

Serial channel A is logged to `serial-a.log`. **Nothing is typed into the
guest**:
- serial input floods the SE/30's ttyS0;
- a sampler inside the guest costs about 20% of the score
  (out/se30cmp/REPORT.md).

All measurement happens in the emulator.

The run goes through these steps:

1. **Boot.** Return answers Penguin's 24-bit warning. Speedometer then starts
   from Startup Items. The bench clicks its splash, answers "Not Yet" to the
   shareware notice and closes Hardware Information. It finds them by OCR and
   by pixel tests.
2. **Each test.**
   1. It opens Cmd-R (Performance Rating) and leaves only CPU checked.
      Speedometer keeps that setting for later tests. The check boxes are
      read from pixels, after the screen has settled.
   2. It presses Return. At the same model cycle it starts:
      - the profiler;
      - the event counts;
      - the CPU counters.
   3. Every `--chunk-ms` it writes a counts file and a counters file.
   4. **Visible test:** it also takes a screenshot at each step and stops at
      the first one that shows "The tests are done!".
   5. **Minimised test:** it presses Cmd-M 2.5 s after the start, so desk
      minimises the Mac. After `--min-wait-s` it clicks the Mac in the Dock
      (and "Restore" if desk shows its menu) and reads the result.
   6. The score is the majority of three OCR readings of the CPU field,
      taken at different scales.
3. **Measured window.** The analysis uses the test's steady state: from the
   first step where Mac code reaches half its running share (the median of
   steps 5 to 15) to the step before Mac code stays below half for two
   steps. Before that window, Speedometer closes its dialog and desk
   minimises the window. After it, the scores are drawn, and the screen shows
   the result only some seconds later.

## Output

`out/snow-bench/VARIANT/`:
- `disk.hda`, `image.json`, `System.map`, `syscall.tbl`, `syms/`;
- `run-K/result.json`: everything below, per test;
- `run-K/tests.json`: the raw test records, for `reanalyse`;
- `run-K/{vis,min}N/`:
  - `profile.txt`;
  - `count-NNN.txt` and `stats-NNN.txt`, one per step;
  - `tasks.json`: task_struct to thread name;
  - the dialog screens;
- `run-K/{vis,min}N-result.png`: the score screen;
- `summary.json`: the means over all runs, for each window state.

For each test, `result.json` holds these fields:

| key | what |
|---|---|
| `cpu`, `cpu_ocr` | Speedometer's CPU score (Quadra 605 = 1.0) and its three readings |
| `measured` | the window: seconds, steps, how the end was found, key-to-end seconds |
| `profile.by_process` | the share of all cycles per process. Threads that share an address space (the CRP of their user-mode samples) are one process, named after its busiest thread. |
| `profile.by_thread`, `by_thread_and_mode` | per thread (task comm), in user and kernel mode |
| `profile.kernel_categories` | kernel time by purpose: scheduler, timekeeping, interrupts, syscall entry and seccomp, Mac trap fast path, and so on. These are the categories of out/se30cmp/REPORT.md. |
| `profile.user_regions` | user time by region: Mac RAM code, Mac ROM, PVSR trampolines, MacBox host code, desk |
| `profile.kernel_functions`, `kernel_functions_by_thread`, `user_functions` | the top functions |
| `events` | exact counts per label (below): total, per second, `by_key` (for example by syscall and thread), `by_function` |
| `derived` | `__schedule` calls/s, context switches/s, calls per switch, wakeups/s, syscalls/s, ticks/s, ktime_get calls/s, scheduler cycles per switch and per `__schedule` call, Mac RAM code share |
| `model_counters` | from Snow's CPU: exceptions by vector (A-line, privilege violation, EMUL_OP, TRAP #0, interrupts by autovector, bus errors) and CRP loads per second |
| `mac_code_share_by_step` | the timeline the window was found from |

### Event counts (`count start/stop`)

`patches/snow_core-pc-count.patch` adds an exact counter to Snow's step
loop. After every instruction it checks a bitmap: is the CPU in supervisor
mode at a watched address? If so, it counts that arrival under a key that
can include:
- a register (d0, d1, a0, a1);
- the current task (thread_info at the base of the 8 KB kernel stack);
- a stack argument at function entry (m68k Linux passes arguments on the
  stack).

The cost is a bit test per instruction. Counting, like the profiler, runs in
the emulator and costs the guest nothing.

The watch list is `WATCH` in snow-bench.py. A symbol the kernel lacks is
skipped. The list includes:
- `system_call` keyed by d0 and thread: system calls by number and name;
- `__schedule` and `schedule` by thread: schedule() calls;
- `resume` (m68k `switch_to`) by previous and next thread: real context
  switches;
- `try_to_wake_up` by woken and waking thread: wakeups per thread;
- timers: `hrtimer_start_range_ns`, `hrtimer_wakeup`, `hrtimer_run_queues`,
  `__mod_timer`, `run_timer_softirq`, `legacy_timer_tick`,
  `update_process_times`, `sched_tick`, `update_wall_time`, the `ktime_get`
  family, and `mac_read_clk` (the VIA clocksource);
- `do_IRQ` and `generic_handle_irq` by irq number (VIA1 timer, ADB, SCSI
  and so on): interrupts by source;
- softirqs, signals sent by number and target, futex, poll and select, page
  faults, seccomp;
- the Mac trap entry `mactrap`;
- hot scheduler helpers (`update_curr`, `decay_load`, `update_load_avg`,
  `update_rq_clock`), memcpy and memset, and the libgcc 64-bit helpers.

An arrival in the same step in which the CPU takes an interrupt is missed:
the CPU stacks the interrupt at the end of that step. This affects a few
arrivals in a million.

The other snowdrive commands the bench uses (profiler build) are:
- `stats PATH`: exceptions by vector, CRP loads and PFLUSHes since power-on;
- `profile start/stop` with Linux fields: raw PC, ISP, CRP and task_struct
  (`patches/snow_core-profiler_linux.patch`);
- `--hold`;
- `--serial-log a|b:FILE`.

The build also carries `patches/snow_core-scc-rx-ip.patch`. With it, the SCC
reports "Rx pending" only while a character waits; Snow latched it, and every
TX interrupt then made Linux read a NUL. The bench sends no serial input, so
the patch does not affect its figures.

## ADB model

`patches/snow_core-adb-transceiver.patch` (in both builds of
`build-linux.sh`) makes Snow's ADB transceiver on VIA1 behave like the
real Mac II one (SE/30, II family, and the Quadra 610's Linux driver path).

- **Before:** Snow clocked a byte into the VIA shift register every 3 ms
  while the shift register was set to input, whatever the bus state. Linux's
  `via-macii` driver leaves it on input when the bus is idle. So the guest
  took 270 to 300 ADB interrupts a second with no input. On the cycle ledger
  that is about 8 points of every 68030 pass. A real Quadra takes about 2.4
  a second (out/se30cmp/REPORT.md).
- **Now:** the transceiver interrupts only when it has something to deliver.
  - **Reply bytes:** it clocks one byte in each time the host moves to Even
    or Odd to ask for the next byte of a reply.
  - **Idle:** it repeats the last Talk Register 0 by itself every 11 ms of
    model time. If that device has data, it clocks in the command byte with
    /CTLR_IRQ asserted, then sends the data in Even and Odd. If another
    device asserts SRQ instead, it reports a timeout in Even and SRQ in
    Odd, and Linux polls that device itself. With no input, nothing happens.
  - **SRQ** never counts the device that is talking.
  - **Dropped command:** if the host starts a command while an autopoll
    reply is still unread, the command is dropped and /CTLR_IRQ is asserted
    in the Command state. Linux reads the reply and sends the command again.

  This is the protocol that Linux's driver implements after the 2020
  /CTLR_IRQ fixes, which were taken from Mac OS on real hardware. The 11 ms
  interval is an assumption, Egret's and Cuda's default autopoll rate. It
  sets only how long input takes to arrive.
- **The old model:** `SNOW_ADB_MODEL=legacy` in snowdrive's environment
  restores Snow's old behaviour exactly. `snow-bench.py run` passes its
  environment on to snowdrive:
  `SNOW_ADB_MODEL=legacy tools/speed/snow-bench.py run VARIANT`.

**Baselines from before and after this patch cannot be compared.** The
old figures include the ADB interrupts, so every figure from before
2026-12-22 does, including the main baseline below and out/se30cmp. To
compare an old variant with a new one, either rebuild snowdrive and run
both again, or run the new one with `SNOW_ADB_MODEL=legacy`. The
keyboard, mouse, clicks and Cmd-key shortcuts the bench uses all work
with the new model. That covers Return at Penguin's warning, the
Speedometer dialogs, Cmd-R, Cmd-M and the Dock click.

Re-baseline from 2026-12-22, n = 1 per window state, made with PR #95's
snow-bench and ledger (scored window exact, from `_Microseconds`):

| image | ADB model | CPU visible | CPU minimised | ADB interrupts/s in the test | interrupts and softirq, % of the pass (vis / min) | Mac code % (vis / min) |
|---|---|---:|---:|---:|---:|---:|
| main 9cb26cb | legacy | 0.149 | 0.154 | 302 / 300 | 10.4 / 10.2 | 51.8 / 53.1 |
| main 9cb26cb | real | **0.174** | **0.174** | 0.6 / 0.2 | 2.1 / 2.3 | 60.1 / 60.0 |
| comb (c3f94bb) | real | **0.174** | **0.180** | 0.6 / 0 | 2.2 / 2.7 | 59.7 / 62.1 |

- **Idle:** with no input, the real model takes no ADB interrupts at all.
  In main's minimised test, 49 steps of 2 s each had none. Legacy took
  about 600 in every step.
- **Input:** the 24 interrupts in the first step of that test come from
  five key events (Return up, then Cmd-M), so about 4 to 5 per key event.
- **Reproducing old baselines:** legacy reproduces the old figures, ADB
  interrupts included. The old `o2-main` run read 0.146 visible, but its
  screen shows 0.148: the OCR misread it.
- **Minimised test:** with the real model, Speedometer's pass starts about
  1 s earlier, before desk has finished minimising (Cmd-M at 2.5 s). The
  minimised window therefore includes about 3 Mcycles of desk. That is why
  main's minimised score equals its visible score.

Raw data: out/snow-adb/ in the main checkout (NOTES.md, bench/, ledger-*.md).

## Baseline: main 6382d3e (2026-12-21)

This baseline was made with Snow's old ADB model, so its 271 ADB
interrupts a second are a Snow artefact (see "ADB model" above). Do not
compare it with runs on a snowdrive built with
`snow_core-adb-transceiver.patch` unless they set `SNOW_ADB_MODEL=legacy`.

Variant `main`, built from main 6382d3e, run 1. There were 3 visible and 3
minimised tests, all in one boot. The results are identical from test to
test, as expected with `--hold` and the model clock.

| | visible | minimised |
|---|---:|---:|
| Speedometer CPU | **0.026** (0.026, 0.026, 0.026) | **0.047** (0.047, 0.047, 0.047) |
| measured window (steady state) | 74 s | 42 s |
| Mac RAM code (application, System) | 9.0% | 15.7% |
| macbox main thread (kernel / user) | 52.3% (41.8 / 10.6) | 70.7% (52.8 / 18.0) |
| macbox-tick | 23.8% | 23.3% |
| desk | 20.1% | 2.0% |
| deskfinder, macprintd | 3.6% | 3.8% |
| kernel: scheduler | 34.1% | 31.6% |
| kernel: other | 10.4% | 10.1% |
| kernel: interrupts and softirq | 9.9% | 10.1% |
| kernel: timekeeping | 9.2% | 9.3% |
| kernel: memcpy/memset | 6.1% | 6.5% |
| kernel: syscall entry and seccomp | 3.0% | 3.3% |
| kernel: libgcc 64-bit helpers | 2.3% | 2.5% |
| kernel: Mac trap fast path | 0.45% | 0.52% |
| `__schedule` calls/s | 428 | 438 |
| context switches/s | 148 | 129 |
| `__schedule` calls per switch | 2.9 | 3.4 |
| scheduler cycles per `__schedule` call | 12,500 (0.8 ms) | 11,300 |
| wakeups/s | 91 | 101 |
| system calls/s | 391 | 399 |
| interrupts/s | VIA1 autovector 362: ADB 271, timer 100 | 372 |
| signals sent/s | 47 (SIGUSR1 to macbox) | 45 |
| A-line / privilege / EMUL_OP traps/s | 13 / 33 / 26 | 77 / 39 / 34 |

These figures reproduce out/se30cmp/REPORT.md, which measured CPU 0.025
visible and 0.046 minimised with the same split by thread and category.
The minimised CPU score is 0.047 here against 0.046 there. That run's disk
was made by hand, and its window included the minimising.

The counts answer the report's main open question:
- **`schedule()` is not called ten times too often.** It runs about three
  times per real switch.
- **Each pass is expensive:** about 12,500 cycles (0.8 ms) of scheduler code
  per `__schedule` call.
- Per second, the scheduler helpers run:
  - `decay_load` 1,540 times;
  - `update_curr` 705 times;
  - `update_rq_clock` 594 times;
  - `__update_load_avg_se` and `__update_load_avg_cfs_rq` 470 times each;
  - the 64-bit shift helpers `__ashldi3` and `__lshrdi3` 2,000 times.
- The VIA clocksource is read 738 times a second.

Most of the switching is a ping-pong:
- macbox-tick and macbox switch to each other about 39 times a second each
  way;
- macbox-tick and desk about 15 times a second each way.

Most system calls come from macbox-tick:
- `clock_gettime64` 60/s;
- `clock_nanosleep_time64` 53/s;
- `tgkill` 47/s.

Also per second, `get_thread_area` is called 50 times by macbox and 44 by
deskfinder, and `rt_sigreturn` 28 times by macbox.

Raw data: `out/snow-bench/main/` in the main checkout (`summary.json`,
`run-1/result.json`).

## Building on another Mac

`tools/speed/snow-bench/remote-docker` is a `docker` command that runs on
another Mac over ssh. With `--docker-host`, the bench puts a link to it
first in PATH, so `scripts/build.sh` and `scripts/make-hda.sh` run
unchanged.

How it handles each command:
- **`docker run -v SRC:DST`:** before the run, every host folder or file SRC
  is copied to `~/snow-bench-remote/SRC` on that Mac.
- **After the run:** writable folders are copied back. Of a git tree only
  `out/` comes back, with `rsync --update`, so sources edited during a build
  are never overwritten.
- **Never copied from a tree:**
  - `.git`;
  - `tools/snowdrive/target`;
  - `out/snow-bench`;
  - `out/hda-work.*`;
  - disk images in `out/` and `images/`, so Apple software stays on this Mac.
- **The ROM is copied:** the build puts `images/quadra.rom` into the root
  filesystem, so the copy lands on the other Mac. It stays on the owner's
  machines and is never in git.

Named volumes live on that Mac. The baseline above was built on the M1
MacBook Pro (`--docker-host andersmuskens@192.168.0.200 --ssh-key
~/.ssh/id_ed25519_m1`, volume `apple-linux-work-bench` there): this Mac's
Docker had stopped when its disk filled.

## Limits

- **Snow is a model.**
  - CPU timing is good to about 5% against the real SE/30 record.
  - Graphics timing is 0.7× the record, Math 0.9×, and the disk is instant.
  - The bench runs only the CPU test.
  - A QEMU or Snow figure is not a measurement of a real Mac. Use it to
    compare variants and to locate cost.
- **It is a 68030 only.** The Quadra's 68040 costs (copyback cache, ATC,
  CPUSHA) do not show here.
- **Fixed screen positions.** The check boxes, the Dock item and "Restore"
  are fixed points on the 512x342 screen. A variant that moves the MacBox
  window or the Dock needs new coordinates (`BOXES`, `click_at` calls in
  `Bench.test`). The bench stops with an error rather than measure the wrong
  thing.
- **Steady state only.** The window leaves out Speedometer's set-up and
  score drawing. `measured.key_to_end_seconds` gives the whole time from
  Return to the end.
- **Step resolution.** Counts and counters have a resolution of
  `--chunk-ms`, 2 s by default. Profile shares are good to about one
  percentage point over a window of 40 s or more.
- **`call_timer_fn` is inlined** in this kernel, so timer callbacks are not
  broken down by function.
- **`mactrap` counts only the slow entries.** It counts the trap entries that
  reach it. The assembly fast path handles most A-line and SR traps before
  that point, so use `model_counters.exceptions` for trap rates.
- **The bench changes the image.** It sets `nosound true`. Sound on costs
  more, and with it Speedometer stalls in Snow. It also lowers S05machine's
  console-Mac cap from 12 to 11 MB, so the bench machine runs one console Mac
  with 4 MB, which a real 16 MB SE/30 on main would not.
