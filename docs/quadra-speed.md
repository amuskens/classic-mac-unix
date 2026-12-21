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
`tools/appmacs/clock-probe.sh` does this over SSH. Run it as root or as
a user in group `admin`, because MacBox logs are `0640 root:admin`. It
sends `SIGUSR2` twice, 60 seconds apart by default, and reads the two
samples from the MacBox log. It reads no pixels and sends no input. It
signals only a process named `macbox`. Copy it to `/tmp` and take
`/tmp/bench.lock` first if others share the machine.

```sh
sh /tmp/clock-probe.sh            # the only MacBox running
sh /tmp/clock-probe.sh -n 120 PID # a chosen one, for two minutes
sh /tmp/clock-probe.sh -l /var/log/macbox-app-USER-APP-N.log PID
```

The probe works out the log from the process's arguments. Give it with
`-l` when it cannot, as for a snapshot clone of an app Mac sampled by a
user other than root. `mbwatch`, `mbload` and the test tools send
`SIGUSR2` too and do not take the lock. The probe refuses to report when
it finds a sample it did not ask for, and when the log has reached the
`macbox-logcap` limit.

It prints Mac Ticks and the tick thread's heartbeat per second, each
against the nominal 60.15, and the kernel's timer interrupt rate against
100. Ticks are credited only from periods the tick thread has counted,
so Ticks can lag the heartbeat by a few counts and can never pass it.
Run it once with the Mac idle and once during the timed test.

The verdict covers Ticks only. Three more lines cover what a timed test
depends on, and each needs reading:

* The CPU line gives the share of the interval the Mac thread ran, from
  `/proc/PID/task/PID/stat` and `/proc/stat`. `Microseconds` and the
  Time Manager return wall-clock time. A pass is charged for everything
  that ran during it: another MacBox, the desktop, MacBox's own threads
  and the kernel. A Mac thread with half the CPU reads twice the pass
  time on a correct clock.
* The `guest _Microseconds trap` line needs a MacBox built with this
  change. It compares the guest's trap table entry for `$A093` with the
  routine MacBox installed, and counts the guest's calls through that
  routine. A replaced trap or a count of zero during a timed test means
  the test is not reading MacBox's clock. The probe withholds an
  agreeing verdict when the trap is replaced. The line also says whether
  `InsTime`, `RmvTime` and `PrimeTime` still point into the ROM.
* The kernel fast path line says whether A-line traps and EmulOps avoid
  a signal. Each `Microseconds` call is one of each. Without the fast
  paths a call costs about 6,600 instructions of signal handling, which
  is roughly 0.3 to 0.5 ms on a 25 MHz 68LC040. The clock is read in the
  middle of the call, so each timed pass includes one call's overhead.

The `host clocks` line shows MacBox's monotonic and realtime clocks as
the sample handler read them. Ticks follow the monotonic clock. Time
Manager deadlines and `Microseconds` use the realtime clock, so stepping
the date during a timed test disturbs them while Ticks carry on. The
probe flags a difference between the two. The `microseconds` value in
the sample is the handler's own call of the host function. It is the
realtime clock less a constant and says nothing about the guest.

The probe measures the guest against Linux. To check Linux against the
world, read `/proc/uptime` twice over one SSH connection and compare
with the client's own clock.

#### What has been measured

On the Quadra 610 with kernel #31 on 21 December 2026, an idle
background MacBox advanced 3,620 Ticks and 3,617 heartbeats in 60.14
seconds, which is 60.19 and 60.14 per second. Since its launch 93
minutes earlier it had counted 337,294 heartbeats against about 337,400
expected. Linux uptime advanced 97.13 seconds in 97.2 seconds by the
client's clock.

This shows that Ticks and the Linux clock were right on an idle MacBox.
It does not show that the time Speedometer measures is right. That run
used the earlier probe and a MacBox without the trap and call logging.
It did not cover a Mac under benchmark load, read no CPU share and did
not record the personality flags. A halved score is therefore still
open to three explanations that a correct tick rate does not exclude.

Speedometer 4.02 bounds each test by `TickCount` (120 ticks) and times
each pass with the `Microseconds` trap when the trap is present, as it
is under System 7.5. Otherwise it primes a Time Manager task and reads
the time remaining on removal. MacBox installs its own `Microseconds`
once at startup and answers it from the Linux realtime clock. Whether
System 7.5.3 or an extension replaces that trap later has not been
observed.

#### What to measure next on the Quadra

Use a MacBox built with the trap logging. Run the probe with `-n 120`
across one Speedometer test, with no other MacBox runnable. Stop any
other with `kill -STOP` and continue it afterwards. Record these:

1. The Mac thread's CPU share. Well under 100% means the pass times
   include time the Mac did not run. Take `deskstat -s 60` or the
   `MacBoxSamples` change over the same test to see who had the rest.
2. The `guest _Microseconds trap` line. It must name MacBox's routine,
   and the call count must rise during the test.
3. The call rate. If Speedometer reads the clock twice per pass, twice
   the reciprocal of the rate is the pass length. Compare it with the
   overhead of one call. A fixed overhead would lower tests with short
   passes more than tests with long ones, which does not fit a ratio
   near 0.5 on every test, so expect this to be a small part.
4. The kernel fast path line, and the `kernel personality` line from
   the MacBox log at startup. If either fast path is off, repeat with
   both on before comparing scores.

### Checking that user code runs at full speed

`speedprobe` (`macbox/speedprobe.c`, installed as `/usr/bin/speedprobe`)
runs four small loops with known 68040 cycle counts and prints the
cycles each iteration took. It needs no privileges and never touches
the framebuffer. It takes about a minute.

```sh
speedprobe              # or: speedprobe -d /var/tmp for a file on disk
```

The register loop is the kernel's own delay loop: 3 cycles. `BogoMips`
near 16.6 on a 25 MHz 68040 shows the kernel runs it at full speed.
A `native` register loop near 3.0 shows that plain Linux user code does
too. The other rows repeat the loops from copies in mappings made the
way MacBox maps Mac RAM: `anon` (cold boot), `file` (a snapshot) and
`shared` (a window buffer). Read the `ratio` column.

* Near 1.0 everywhere: the 68040 runs user code and Mac RAM at full
  speed. Look at CPU share and the guest clock instead.
* Store loops at 2 or more, loads near 1: those pages are write-through.
* Everything in one mapping several times slower: its pages are not
  cached at all.
* The same ratio above 1.0 in every row, integer and memory alike:
  the processor is fine and something is taking time away from the
  loop. The `steal` lines say how much.

The `steal` test runs the register loop 2,500 times for 2 ms each.
Its usual run gives the processor's own speed. The delayed runs give
the time taken by interrupts and other tasks, sorted by the length of
each delay, with the interrupt rates over the same seconds. Linux
charges a hardware interrupt to the process it interrupts, or to idle
time when nothing is running. `/proc/stat`, `top` and `deskstat` do not
show that time. Compare "charged" with "of work" to see how much of a
process's user time was really interrupt handling.

On a Quadra 610 with kernel #31, an idle desktop and BlueSCSI Wi-Fi up
(21 December 2026), the usual run took 2.98 cycles in every mapping,
so user code and Mac RAM run at full 68040 speed. The loop still got
only 58 to 59% of the time in three runs. Linux charged it 7.6 s for
4.9 s of work while `/proc/stat` reported 10% interrupt time. The timer
interrupt (100 a second) was too short to see. About 83 runs a second
were delayed, 22 of them by 5 to 20 ms, next to 63 SCSI interrupts a
second from the Wi-Fi daemon polling the BlueSCSI. That attribution is
by elimination: nothing else interrupts that often. To confirm it,
stop the daemon from the console and run `speedprobe -q` again.

`bluescsi-wifi` now backs off to one poll every 250 ms per adapter
after about a second without traffic for this Mac, and broadcast frames
no longer restart fast polling. A frame sent, or one received for this
adapter's own address, returns it to 20 ms. Set
`BLUESCSI_WIFI_IDLE_MS=100` in the daemon's environment for the older
limit. This change has been compiled but not yet run on a Mac.

The integer cycle counts come from the 68040 manual's timing tables.
The FPU figure is a guess and reads about 2 on a healthy machine.
Compare it with the `native` row, not with 1.0. Without
root the anonymous mapping is at 1 MB, not at address 0. The address
does not change how Linux maps the pages. The last lines price one
60 Hz signal, a system call, the `cacheflush` calls MacBox makes after
BlockMove, and a miss in the 64-entry data ATC.

`tools/appmacs/quadra-speed-probe.sh` runs on the Mac over SSH. It
prints the machine state, runs `speedprobe`, then samples every running
MacBox for 10 seconds: user and system time per thread, faults, context
switches, the `MacBoxSamples` split and the interrupt rates. Start the
benchmark in the Mac first, then run it while a test is computing.

```sh
scp tools/appmacs/quadra-speed-probe.sh mac@quadra:/tmp/
ssh mac@quadra 'sh /tmp/quadra-speed-probe.sh'         # everything
ssh mac@quadra 'sh /tmp/quadra-speed-probe.sh -n -s 20' # MacBox sample only
```

If the Mac thread shows well under 80% user time during a compute test,
the lost time is CPU share, not a slow processor. The script holds
`/tmp/bench.lock` while it measures. Remove a stale lock by hand after
a dropped connection. On a system built before `speedprobe` existed,
copy the static binary from `out/quadra-speed/rootfs-extra/usr/bin/` to
`/tmp/speedprobe`. The script looks there too.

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
