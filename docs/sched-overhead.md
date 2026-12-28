# Scheduler overhead on the 68030 and 68040

Three kernel patches cut what the scheduler costs while MacBox runs.
Each has an off switch. 0112 and 0114 change both the portable (68030)
and the Quadra (68040) kernel; 0115 changes only the portable one.

| Patch | What it does | Off switch | Kernels |
|---|---|---|---|
| 0112 | On system call exit, call `schedule()` only when `TIF_NEED_RESCHED` is set | `m68k_sysexit_sched=always` on the command line | portable and Quadra |
| 0114 | Keep no PELT load averages on a uniprocessor kernel | `sched_pelt=on` on the command line | portable and Quadra |
| 0115 | Build `kernel/sched` and `kernel/time` with -O2 in a -Os kernel | `CONFIG_CC_OPTIMIZE_SCHED_TIME_FOR_PERFORMANCE=n` in `config/kernel.fragment` | portable only (the Quadra profile is -O2 throughout) |
| 0178 | No cgroup base CPU time accounting (the CPU times in a non-root cgroup's `cpu.stat`) | `cgroup_cputime=on` on the command line | portable only: `CONFIG_CGROUP_BASE_CPUTIME_DEFAULT_ON=n` in `config/kernel.fragment`; the Quadra profile sets it `=y` |
| 0179 | Start the fair server only while a real-time or deadline task is queued | `fair_server=on` on the command line | portable and Quadra |

Each command line switch logs one line at boot when it is given:
`m68k: m68k_sysexit_sched=always: schedule() on system call exit with any
exit work (old behaviour)` and `sched: sched_pelt=on: keeping PELT load
averages on this uniprocessor kernel`. With neither switch the kernel says
nothing and runs with both changes on.

## Where the cycles went

Measured with the Snow bench (`tools/speed/snow-bench.py` and
`docs/snow-bench.md` on branch `perf/snow-bench`, not yet merged):
Speedometer 4.02's CPU test in MacBox on Snow's SE/30
model (68030 at 15.67 MHz, 16 MB). On main, the CPU score was 0.026 with
the MacBox window visible and 0.047 minimised, against 0.28 for native
Mac OS on the same model. Mac code had 9% of the cycles. The scheduler
had 34%, with only about 150 context switches a second.

1. **`schedule()` after every system call.** In `arch/m68k/kernel/entry.S`,
   `syscall_exit_work` handles the trace bits and the signal and notify
   bits, and jumps to `schedule()` for any other bit it finds in the low
   word of the thread flags, assuming that bit is `TIF_NEED_RESCHED`.
   `TIF_SECCOMP` (bit 13) is in that word. MacBox runs under a seccomp
   filter, so each of its system calls ended in `schedule()`. Counts on
   main: `__schedule` 428 times a second for 147 real switches. The
   macbox-tick thread alone called it 213 times a second, once per system
   call. Each call without a switch still updates the run-queue clock,
   the current entity and the EEVDF tree. This is an upstream m68k bug.
   Futex, poll, `sched_yield` and `cond_resched` were ruled out by count.
2. **PELT on one CPU.** Since Linux 6.17 ("sched/smp: Make SMP
   unconditional") the SMP scheduler code is built on every kernel, so a
   uniprocessor kernel keeps per-entity load tracking: every enqueue,
   dequeue, tick and `put_prev` decays and sums the load, runnable and
   utilization averages with 64-bit arithmetic. `decay_load` ran 1,534
   times a second, `__update_load_avg_se` and `__update_load_avg_cfs_rq`
   468 times each, about 10% of all cycles. On one CPU with no cpufreq
   governor, no uclamp and no group scheduling nothing reads them: the
   load balancer finds no sched domain and returns, and `select_task_rq`
   is not called for a task that can run on one CPU only.
3. **-Os.** The portable kernel is built -Os for 8 MB Macs. The 64-bit
   shifts in scheduler and timekeeping code become libgcc calls
   (`__ashldi3`, `__lshrdi3`: 2,016 calls a second, 2.3% of cycles), and
   small helpers stay out of line.

The configuration was already lean: `CONFIG_PSI`, `CONFIG_SCHEDSTATS`
and `CONFIG_CGROUP_SCHED` are off, `CONFIG_PREEMPT_NONE`, `CONFIG_HZ=100`,
a periodic tick and a jiffies `sched_clock`.

## Results on the Snow SE/30 model

Each variant is the kernel alone, swapped into the same 16 MB bench disk
(main 6382d3e's userland, initramfs and Speedometer), so only the kernel
differs. Snow runs on its own model clock, so a run repeats exactly:
main gave the same scores three times (sd 0).

| Kernel | Visible CPU | Minimised CPU | Mac code (visible) | Scheduler (visible) | `__schedule`/s | Kernel size |
|---|---|---|---|---|---|---|
| main 6382d3e (bench baseline) | 0.026 | 0.047 | 9.0% | 34.1% | 428 | 3,910,572 |
| main f97e6df | 0.026 | 0.047 | 9.2% | 34.1% | 427 | 3,921,004 |
| this branch, `m68k_sysexit_sched=always sched_pelt=on` | 0.042 | 0.063 | 14.5% | 31.7% | 450 | 3,995,396 |
| this branch (0112, 0114, 0115) | **0.064** | **0.085** | 21.9% | 16.7% | 153 | 3,995,396 |

Kernel size is the stripped `vmlinux` of the bench build in bytes; this
branch adds 74 KB, all of it from 0115. Visible runs n=3 for main 6382d3e
and n=2 for the others; every run of a variant gave the same score
within 0.001. Evidence: `out/snow-bench/sc-k-f97`, `sc-k-off` and
`sc-k-final2` in the main checkout (each `run-1/result.json`).

- With both switches off, this branch's kernel still scores 60% above
  main: that is 0115's -O2 alone, which makes the (then three times too
  frequent) scheduler calls and the timekeeping cheaper.
- With the switches at their defaults, `__schedule` runs once per real
  switch (1.03 calls per switch against 2.9), the scheduler's share
  halves, and Mac code gets 22% of the cycles against 9%: 2.5 times
  main's score with the window visible, 1.8 times minimised. That is
  23% of native Mac OS on the same model (0.28), against 9%.
- The 100 Hz timer kept its rate (100.1 interrupts a second in every
  variant), and the score per point of Mac code share stayed at about
  0.0029 in every variant, so Speedometer's clock was not disturbed.
- The `sched_pelt=on` case ran with an earlier build of 0114 that made
  the PELT test inside `update_load_avg()`; the current one makes it at
  the call sites. That build scored 0.063 and 0.082 with defaults, so the
  call-site test is worth 1 to 3%.

From the earlier prototypes on 6382d3e (out/snow-bench/sched-cost, one
run each):

| Prototype | Visible | Minimised |
|---|---|---|
| 0112 alone | 0.040 | 0.060 |
| 0112 + PELT off | 0.055 | 0.072 |
| + -O2 for kernel/sched and kernel/time (this branch) | 0.066 | 0.085 |
| + `CONFIG_INIT_STACK_NONE` | 0.072 | 0.094 |
| whole kernel -O2 + `CONFIG_INIT_STACK_NONE` (upper bound) | 0.087 | 0.110 |

`CONFIG_INIT_STACK_NONE` is not in this branch. It adds about 15% on the
68030 and makes the kernel smaller, but gives up the zeroing of stack
variables (the default, `INIT_STACK_ALL_ZERO`, puts about 600 `memset`
calls into paths such as `clock_gettime`, `poll`, `futex` and the socket
calls). That is a hardening trade-off for the owner to decide.

## What to expect on the Quadra

Arithmetic, not measured. Native CPU is 0.97 on a Quadra 610 and 0.281
on the SE/30 model, a ratio of about 3.45. A fixed-rate kernel cost of X%
of the 68030 is then about X/3.45 % of the 68040. MacBox gets about 56%
of the Quadra's CPU (0.54 of 0.97), so the score gain is about
(X/3.45)/0.56.

- 0112: X about 5 to 7% gives +2.5 to 3.5%.
- 0114: X about 7 to 10%, a little less on the -O2 Quadra kernel, gives
  +3.5 to 5%.
- 0115: nothing; the Quadra kernel is -O2 already.

Together about +6.5 to 10%: CPU 0.52 to 0.56 would become about 0.56 to
0.61, 70 to 76% of the Centris 610's 0.80. Most of what is left is the
per-switch EEVDF cost and the number of switches (about 47 MacBox and
tick-thread switch pairs a second), which belongs to the tick thread
work.

## Correctness checks

Evidence is under `out/snow-bench/sched-impl/` in the main checkout.

- `make -C desktop test`, `make -C tools/speed test` (tick clock, sound
  pacing, Wi-Fi poll, ATC and cache flush host tests) and
  `make -C macbox/basilisk host-test` pass. They do not depend on the
  kernel.
- `personality_test 2500` and `personality_test --asm 2500` pass in QEMU
  q800 (`--icount 6`, 64 MB) with the portable kernel, with the switches
  at their defaults and with both off. The two switch lines appear in
  dmesg only when given. `personality_test --asm 200` passes on a 68030
  in Snow (`tools/speed/snow-traps.sh`, with its dirty-page tests).
- The Quadra kernel boots a copy of the Quadra 610 image built from main
  f97e6df in QEMU q800 (48 MB, Penguin's line), at the defaults and with
  both switches off (the image's `/etc/boot-cmdline` set to match). Each
  run passes 18 of 18 checks, as main's kernel does: SSH with the image's
  host key, desk, the SSH watch, a Speedometer Mac to its window, the
  switch lines, `clock-probe.sh` (Mac Ticks 60.15 a second at the
  defaults, 60.23 with the switches off, 60.04 with main's kernel, against
  the nominal 60.15), `personality_test 2000 --asm` and a clean dmesg.
- `tools/desktop/quadra-sound-test.py` (Test Sound through the q800 ASC,
  checked in QEMU's WAV output) passes twice with this branch's Quadra
  kernel (15 tone windows each) and once with main's (15).
- Start-up soak in QEMU q800 (on the M1): the 16 MB bench disk booted
  60 times with main's kernel and 60 times with this branch's, each
  checked 100 s after boot for a running MacBox and a Finder.
  - main: 2 MacBox crashes 15 s after start (restarted by the
    supervisor) and 1 QEMU abort (`translate.c: insn_opsize: code should
    not be reached`, the guest executing garbage).
  - this branch: 2 QEMU aborts of the same kind. A further 30 boots
    with an earlier build of the branch had none.
  - The earlier prototypes had 2 such events in 27 boots with 0112 and
    none in 20 with main.

  Both kinds happen with main's kernel, at about the same rate (3 in 80
  boots against 4 in 117), so they are not caused by these patches. They
  are a timing-dependent MacBox start-up bug still to be found: the one
  crash with a full report jumped to a 24-bit-dirty address right after
  FSAVE/FRESTORE trap emulation.

Not tested: a real Mac of any kind; input latency as such (the desktop
stayed responsive in the QEMU runs, but nothing timed it); Speedometer
timings in QEMU (QEMU's timing is not a Mac's); and the SMP build of
0114 (no SMP m68k kernel exists; the test is the constant false there).

With PELT off, `remove_entity_load_avg()` and the class-change attach
and detach paths still add a task's initial averages into counters that
nothing reads any more. They wrap harmlessly; `sched_pelt` cannot change
after boot, so they are never consumed.

## Quadra test plan (one session)

One kernel holds all three cases. Add it beside the working kernel on
"Linux Boot" and roll back as in section 1 of the
[address translation test plan](quadra-mmu-test-plan.md).
Follow that plan's rules:
one benchmark at a time, no VNC screenshots and no SSH polling while a
test runs, the same userland for every case.

| Case | Command line additions | What runs |
|---|---|---|
| base | `m68k_sysexit_sched=always sched_pelt=on` | main's scheduler behaviour |
| exit | `sched_pelt=on` | 0112 only |
| all | none | 0112 and 0114 |

Each case's parameters go into Penguin's command line and into
`/etc/boot-cmdline`, which must match `/proc/cmdline` exactly, or rcS
treats the boot as untrusted (no autologin, no desktop). Where nobody can
change Penguin's settings at the Mac, build one kernel per case with
`CONFIG_BOOTPARAM_APPEND` (patch 0103) instead and still set
`/etc/boot-cmdline` to the combined line:

```sh
M68K_PROFILE=quadra KERNEL_EXTRA=tools/sched-variants/base scripts/build.sh
M68K_PROFILE=quadra KERNEL_EXTRA=tools/sched-variants/exit scripts/build.sh
# -> out/quadra-speed/vmlinux-test each time (unstripped); "all" is the normal build
```

Order: all, base, exit, all. About 25 minutes per case.

1. **After each boot** (desktop idle, no Mac), save to
   `out/sched-quadra/CASE/state.txt`:

   ```sh
   uname -a; cat /proc/cmdline; cat /etc/boot-cmdline
   dmesg | grep -E 'm68k_sysexit_sched=|sched_pelt='
   dmesg | grep -i -E 'oops|bug|unable to handle|kernel panic|segfault'
   grep -E 'ctxt|intr' /proc/stat; cat /proc/loadavg
   ```

   The switch lines must match the case (none for `all`), and the second
   grep must print nothing. A run whose lines do not match does not count.
2. **Speedometer 4.02**, launched from the desktop Finder as in
   [the address translation plan, section 5](quadra-mmu-test-plan.md#5-speedometer-402):
   the CPU test alone, twice per case, then Run All Tests once on `all`
   and once on `base`. Record CPU, Graphics, Disk, Math and Overall.
   Expected CPU: `base` about 0.52 to 0.56 as before, `all` about 0.56
   to 0.61. A difference of 0.02 or less is noise; run a third CPU test
   for any case within 0.03 of `base`.
3. **Clock.** During one CPU test of `all` and one of `base`, from a
   second SSH session started before the test:
   `tools/appmacs/clock-probe.sh -n 60` (copied to `/var/tmp`). Mac Ticks
   must stay within 5% of 60.15 a second ("VERDICT: guest Ticks agree").
4. **Context switches.** Read `grep ctxt /proc/stat` before and after one
   CPU test of `base` and of `all`, and divide by the test's time. The
   switch count should be about the same in both cases: the patches
   remove calls to `schedule()` that did not switch, not switches.
5. **Sound.** On `all`, play the Sound control panel's Test Sound five
   times and a SimpleText or HyperCard sound for 30 s. Listen for gaps
   and read the three sets of counters as in
   [control-panels.md](control-panels.md) ("To find where choppy sound
   loses samples"). `late` and `gaps` should be no higher than on `base`.
6. **Input and SSH.** On `all`, while a CPU test runs, move the pointer
   over the Dock and type into a native window: no lag beyond what
   `base` shows. SSH in and run `uptime` meanwhile only on an untimed
   repeat of the test.
7. **Wi-Fi.** Both `bluescsi-wifi` workers run, `ping -c 3` to the
   gateway works, SSH connects. Check once per boot.
8. **Revert** to the working kernel at the end, or keep `all` if every
   check passed.

Record the figures in [quadra-speed.md](quadra-speed.md) and in the pull
request, with the case names.

## The cgroup CPU times and the fair server (patches 0178, 0179)

Round 5's per-tick ledger of the Mac thread (`out/030-round5/DESIGN.md`)
still had two scheduler costs that do nothing on Copland's kernels.

**0178, cgroup base CPU time.** `CONFIG_CGROUPS` is on for the sandbox's
`pids` controller ([sandbox.md](sandbox.md)), and every Mac runs in its own
cgroup. With cgroups, every `update_curr()` and every user or system tick of
a task outside the root cgroup adds its time to the cgroup's per-CPU base
statistics and marks the cgroup in the rstat tree
(`__cgroup_account_cputime*()`, `__css_rstat_updated()`), for the
`usage_usec`, `user_usec` and `system_usec` lines of its `cpu.stat`. Nothing
in Copland reads them. The patch adds `cgroup_cputime=` and
`CONFIG_CGROUP_BASE_CPUTIME_DEFAULT_ON` (default `y` upstream); the portable
fragment sets it `n`. With it off those three lines stay 0 in a non-root
cgroup; the root cgroup's `cpu.stat` comes from the CPU statistics and is
right either way, and `pids.current`/`pids.max` are not affected.

**0179, the fair server.** Since 6.12 a deadline server
(`rq->fair_server`, 50 ms each second) starts with the first fair task on
the runqueue, so that real-time tasks cannot starve fair ones. Under a busy
Mac it is always up: every `update_curr()` charges it
(`update_curr_dl_se()`), and when its budget is used it throttles and arms
its timer. Copland runs no real-time tasks (`mac_priority.h`: "Nothing here
is real-time"). With the patch (`fair_server=lazy`, the default)
`enqueue_task_fair()` starts the server only if a real-time or deadline task
is queued too, and `enqueue_task_rt()` and `enqueue_task_dl()` start it when
fair tasks are queued already. It stops by itself, as before, when no fair
task is left. So it runs whenever it could matter. Without
`CONFIG_RT_GROUP_SCHED` 6.18 has no other RT throttling, so this is what
still keeps a runaway real-time task from freezing the fair ones; the QEMU
check below runs one. `fair_server=on` starts it with the first fair task,
as before.

QEMU (q800, `-icount shift=6`, `-audio none`; function only): with 0178 the
`macbox-main` cgroup's `cpu.stat` shows `usage_usec 0`, with
`cgroup_cputime=on` 20.9 s; the root's `cpu.stat` and `pids.current` (9 of
128) are right either way. With 0179 a fair shell loop beside a 6 s
`SCHED_FIFO` busy loop went on running (18 to 30 lines, 19 to 33 with
`fair_server=on`), so the lazy start does start the server under a real-time
hog. In the Snow SE/30 profile (model time, not a real Mac) the two together
took about 1,800 of the Mac thread's kernel cycles per tick (cgroup rstat
-1,007, scheduler tick -792); the score figures are in
[performance-030.md](performance-030.md), "The lean tick".
