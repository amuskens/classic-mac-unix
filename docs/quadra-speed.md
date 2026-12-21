# Quadra performance builds

Use `M68K_PROFILE=quadra scripts/build.sh` for the 68040 kernel and
userland in `out/quadra-speed`. The desktop and MacBox use `-m68040 -O3`,
the native MacBox tools use `-m68040 -O2`, and the kernel uses its
performance configuration with 030 support disabled. The kernel retains
software floating point for the LC040. Keep the default portable profile
for 68030 machines, including the IIcx. The profiles use separate desktop
and MacBox object directories.

Use matching artifacts when building an HDA. With the usual local image
inputs and options set, the following commands select the speed build.

```sh
d=out/quadra-speed
KERNEL="$d/vmlinux.stripped" INITRD="$d/initramfs.cpio.gz" \
    E2FSCK="$d/e2fsck/e2fsck" scripts/make-hda.sh "$d/cold.hda"
python3 scripts/precache-quadra.py --kernel "$d/vmlinux" \
    "$d/cold.hda" "$d/HD30_512.hda"
```

Changing the desktop and MacBox over SSH tests only userland. Booting
the new HDA also tests the 040 kernel, including the assembly fast paths
for moving the status register to and from D0 through D5.

## Measuring a foreground app

Record the guest RAM, display depth, Space or integrated mode, CPU clock
and kernel build. See [MacBench](macbench4.md) for running one release at
a time. Avoid reading the framebuffer during timed tests.

On the new kernel, `grep '^MacBox' /proc/$pid/status` gives two lines for
the main MacBox thread with personality statistics enabled. Subtract two
readings for the same thread, modulo 2³².

* `MacBoxSamples` counts timer samples in user code (including Mac code),
  the kernel trap assembly, the 040 floating-point support package, and
  other kernel code. The last category includes C fallbacks. Samples
  estimate proportions and can miss short handlers.
* `MacBoxFP040` counts entries from user mode to the F-line and
  unsupported-data handlers. These are counts of exceptions. Use
  `MacBoxSamples` to estimate their cost.

Send `SIGUSR2` to the MacBox process to log tick and trap counters.
Compare the change in Mac Ticks with the tick thread's heartbeat and
with elapsed host time. Multiple 60 Hz periods may share one callback.
Use `MACBOX_ELAPSED_TICKS=0` only for comparisons with the older clock.

### Checking the guest clock

A guest clock that runs fast lowers every score timed inside the Mac,
and one that runs slow raises them. Check it before reading a benchmark.
`tools/appmacs/clock-probe.sh` does this over SSH as the user who owns
the MacBox. It sends `SIGUSR2` twice, 60 seconds apart by default, and
reads the two samples from the MacBox log. It reads no pixels and sends
no input. Copy it to `/tmp` and take `/tmp/bench.lock` first if others
share the machine.

```sh
sh /tmp/clock-probe.sh            # the only MacBox running
sh /tmp/clock-probe.sh -n 120 PID # a chosen one, for two minutes
```

It prints Mac Ticks and the tick thread's heartbeat per second of Linux
uptime, each against the nominal 60.15, and the kernel's timer interrupt
rate against 100. Ticks are credited only from periods the tick thread
has counted, so Ticks can lag the heartbeat by a few counts and can
never pass it. Run it once with the Mac idle and once during the timed
test. A MacBox built after this section was written also logs its
monotonic and realtime clocks and its Microseconds value in each sample.
The probe then compares all three. Time Manager deadlines and the
Microseconds trap both use the realtime clock, so stepping the date
during a timed test would disturb them, while Ticks would carry on.

The probe measures the guest against Linux. To check Linux against the
world, read `/proc/uptime` twice over one SSH connection and compare
with the client's own clock.

On the Quadra 610 with kernel #31 on 21 December 2026, an idle
background MacBox advanced 3,620 Ticks and 3,617 heartbeats in 60.14
seconds, which is 60.19 and 60.14 per second. Since its launch 93
minutes earlier it had counted 337,294 heartbeats against about 337,400
expected. Linux uptime advanced 97.13 seconds in 97.2 seconds by the
client's clock. This run did not cover a Mac under benchmark load.

Speedometer 4.02 bounds each test by `TickCount` (120 ticks) and times
each pass with the `Microseconds` trap when the trap is present, as it
is under System 7.5. Otherwise it primes a Time Manager task and reads
the time remaining on removal. MacBox answers `Microseconds` from the
Linux realtime clock.

### Measuring idle load

Let startup activity settle. Over SSH, run `deskstat -s 60` three times
on the unchanged desktop, then repeat with just one app open. Record
the app, its document, network state and whether it is in a Space.
Keep the mouse still and avoid framebuffer captures during each sample.
For whole-machine busy CPU subtract idle and iowait from 100%. Report
iowait separately. For MacBox use the row with TID `-`, which already
includes the threads below it. Compare medians on the same hardware.
A 2% MacBox result alone would not demonstrate 2% machine-wide load.

After about two seconds and at least 32 repeated idle visits, eligible
foreground MacBoxes can group up to eight 60 Hz periods, with one
ordinary tick potentially already in flight. Mac Ticks track elapsed
periods. Vertical blank callbacks can run less often during this wait.
The next Time Manager deadline limits the wait. Input, focus changes,
Toolbox requests and network receives can wake the Mac early. Installers,
direct device access and active sound stay out of these extended waits.
Set `MACBOX_QUIET_IDLE=0` in the MacBox process environment at launch
to check an app that depends on frequent vertical blank callbacks.

To compare builds under QEMU, run
`python3 tools/appmacs/idle-test.py --build out/quadra-speed --disk PATH --out out/idle-new`.
Use an HFS app base containing SimpleText and Linux Toolbox. For the
old build, point `--build` at its kernel and initramfs directory, set
a separate `--out` and add `--baseline`. Repeat both with `--icount 6`.
Compare context switches, A-line calls and delivered interrupts, and
check the first typed character after wake. QEMU instruction counting
and periodic CPU sampling do not predict a physical 68040 CPU percentage.

### Exception handling

MacBox forwards recognized integer exceptions to the guest when the
signal code, hardware frame, virtual supervisor state, addresses and
guest vector agree. A zero `Mac-vector` in the SIGFPE log
means the process stopped without forwarding. A nonzero value records
the selected vector. Forwarding format-0 floating-point exceptions is
experimental and disabled by default. Linux may have already consumed
the 040 FPU exception state before signal delivery. With
`MACBOX_FP_VECTORS=1` on a Quadra 610, MacBench 2.0 reached the guest
operand-error handler three times, then stopped on a bus error. That
run has no valid score.
