# Quadra performance builds

Use `M68K_PROFILE=quadra scripts/build.sh` for the 68040 kernel and
userland in `out/quadra-speed`. The desktop and MacBox use `-m68040 -O3`,
the native MacBox tools use `-m68040 -O2`, and the kernel uses its
performance configuration with 030 support disabled and, like the
portable kernel, a 60 Hz tick ([A 60 Hz tick on the
Quadra](#a-60-hz-tick-on-the-quadra-30-december-2026); `M68K_HZ=100` builds
the 100 Hz kernel of before). The kernel retains software floating point
for the LC040. Keep the default portable profile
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

Patches 0112 and 0114 cut the scheduler's cost under MacBox on both
profiles; [scheduler overhead](sched-overhead.md) has the figures, their
switches and a one-session Quadra test plan.

Changing the desktop and MacBox over SSH tests only userland. Booting
the new HDA also tests the 040 kernel, including the assembly fast paths
for moving the status register to and from D0 through D5.

## Measuring a foreground app

Record the guest RAM, display depth, Space or integrated mode, CPU clock
and kernel build. See [MacBench](macbench4.md) for running one release at
a time. Avoid reading the framebuffer during timed tests.

**Never stop `bluescsi-wifi` from a remote session.** It is the Quadra's
only network path (the DaynaPORT over the BlueSCSI's Wi-Fi), so
`kill -STOP` on it from SSH drops the connection before a `kill -CONT`
can follow, and the machine stays off the network until someone is at
it (29 December 2026). To measure without it, run the stop, the test and
the continue as one job on the Quadra that resumes it on its own:
`nohup doas sh -c 'p=$(pgrep -x bluescsi-wifi); kill -STOP $p; sleep 300; kill -CONT $p' >/dev/null 2>&1 &`.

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
its tick rate (60, or 100 for a kernel built with `M68K_HZ=100`). Ticks are credited only from periods the tick thread has counted
(with the [tick signal](#the-tick-signal), the periods its handler has
counted), so Ticks can lag the heartbeat by a few counts and can never
pass it.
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
process's user time went to something else. `speedprobe -s` runs only
the steal and share tests. It takes about 12 seconds and makes no file.

The integer cycle counts come from the 68040 manual's timing tables.
The FPU figure is a guess and reads about 2 on a healthy machine.
Compare it with the `native` row, not with 1.0. Without
root the anonymous mapping is at 1 MB, not at address 0. The address
does not change how Linux maps the pages. The last lines price one
60 Hz signal, a system call, the `cacheflush` calls MacBox makes after
BlockMove, and a miss in the 64-entry data ATC.

`speedprobe -a` measures the ATC alone, in about a minute: loads, stores
and code spread one per 4 KB or 8 KB over 16 KB to 8 MB, each against a
control that touches as many cache lines in a few pages. The difference
is the cost of the translations, in ns and cycles per access, and the
working set where it starts shows the ATC's reach. `-C` uses the C
reference loops for loads and stores. `speedprobe -L ADDR` checks for
20 s that memory mapped at ADDR is not changed by other tasks. With
`-T`, both use the MacBox TT window instead of anonymous memory. The
[address translation test plan](quadra-mmu-test-plan.md) uses all three.
The kernel changes they measure, each with its own off switch, are in
[Quadra 610: cutting the cost of address translation](quadra-mmu.md).

### What takes time from a computing process

All figures in this section come from one Quadra 610 on 21 December
2026: a 68040 at 24.3 MHz, 48 MB, kernel 6.18.68 #31 with a periodic
100 Hz tick and clock source `via1`, an idle desktop, measured as root.
The raw output is in `out/quadra-steal/` on the build machine
(`nowifi.result`, `elim.result`, `floor.result`, `each.result`).

#### Measured

Speedometer in a MacBox scored every compute test at about half of a
native Quadra. The guest clock was right. User code ran at the native
cycle count: 2.98 cycles an iteration against 3.0, in every mapping.

With one app Mac in the background, the steal test (4.90 s of work in
2,500 runs of 1.96 ms) got only 58 to 61% of the time. Linux charged
almost all of the wall time to the test itself: 6.93 s user and 0.75 s
system for 4.90 s of work in 8.4 s.

That Mac was `/usr/bin/macbox` running the application Quill. It had
been launched from the Finder (`macbox-local ... app`) and restored from
a snapshot, was integrated into the desktop, was not the front window
and ran at nice +15. `ps` showed it runnable ("RN") in every sample. It
had 19 to 24 minutes of CPU time after about 5 hours. The test was
switched out involuntarily 70 to 80 times a second with that Mac
running and about 30 times a second with it stopped.

Each row below pauses the named processes with SIGSTOP. The Wi-Fi
workers were running in all of them.

| Paused, with the background Mac present | Share the loop got |
|---|---:|
| Nothing | 58.2% |
| Desktop server (`desk`, nice −3) | 59.6% |
| `deskfinder` | 61.6% |
| The background app Mac | 74.8% |
| All three | 73.6% |

Pausing the two `bluescsi-wifi` workers with that Mac still running
gave 61.2%, against 61.0% just before. ESP SCSI interrupts fell from 59
a second to about zero.

After a clean reboot, with no MacBox running:

| State, no MacBox | Share | Runs delayed 5 to 20 ms | ESP interrupts a second | Involuntary switches in the 2 s loop |
|---|---:|---:|---:|---:|
| Desktop and Wi-Fi workers running | 73.9% | 121 | 63.5 | 67 |
| Wi-Fi workers paused | 93.3% | 4 | 0 | 4 |
| Wi-Fi workers, `desk` and `deskfinder` paused | 94.0% | 0 | 0 | 1 |

In a later run with the same baseline (73.8%, 63.0 ESP interrupts a
second), pausing the worker of one board gave 87.0% with 23.1
interrupts a second left. Pausing the other gave 80.9% with 36.6 left.

So there are two causes, and each needs its own fix.

* The floor is about 94%. The timer and the remaining interrupts cost
  about 6%.
* BlueSCSI Wi-Fi polling alone takes the loop from about 94% to about
  74%.
* One background app Mac alone takes it from about 94% to about 61%.
* Both together leave 58 to 61%. The two losses do not add up.

The first test with the Wi-Fi workers paused was confounded by the
background Mac. It showed 61.2% with the workers paused and 61.0% with
them running, and it was read as clearing Wi-Fi polling. That reading
was wrong. With the Mac out of the way, pausing the workers returned
about 20 points. An earlier version of this page gave the 58 to 59%
figure for "an idle desktop and BlueSCSI Wi-Fi up" and blamed Wi-Fi
polling for all of it. The background Mac was running during those
runs too.

#### Explanations

These come from reading the code and the kernel image. None of them has
been measured directly.

*Wi-Fi polling.* This Mac has two BlueSCSI boards with one
`bluescsi-wifi` worker each (`/dev/sg2` and `/dev/sg4`). The
investigation found that one of the two interfaces had no IPv4 address
and sent nothing. Each idle poll is a complete SCSI READ. Measured were
63 ESP interrupts a second and the 20 points. Assuming three ESP
interrupts per command, the two workers issued about 22 commands a
second, and one command cost about 9 ms. The 6-byte reply is
not what costs. The `mac_esp` driver selects the target through
pseudo-DMA under the host lock, with all interrupts masked, the timer
included, and waits there until the target has taken the command
(`mac_esp_wait_for_empty_fifo()`). The BlueSCSI firmware on a Pico W
writes its status LED through a blocking call to the Wi-Fi chip before
it answers selection. How the 9 ms divides between selection, the short
read, the interrupts and the worker's own time in process context has
not been measured. The share loop was preempted about 26 times a second
with Wi-Fi running against 4 with it paused, and the extra system time
(0.66 s) is about half of the time lost, so a good part may be the
worker itself and not masked interrupts. The firmware ignores the
length a READ asks for and removes a frame from its queue before
sending it, so asking for the 6-byte header first is not possible.

*Background Mac.* At every SynchIdleTime with an empty event queue, a
background Mac sleeps in `Delay_usec(10000)`. Without high-resolution
timers that sleep ends on a timer tick, so the Mac thread should wake
about 50 times a second. Each wake runs the pending 60 Hz interrupt and
one pass of the Mac's event loop. The longer background pause of
[app Macs](app-macs.md) was only available to profiles that opted in,
never to an application launched from the Finder. The raw data hold no
wake count for the Mac thread and do not show that Quill was at the
idle hook. Every `ps` sample showed the Mac in state "RN", runnable,
which a thread asleep for most of each 20 ms would not obviously do.
This is not reconciled. The `steal-probe.sh -n -s 20` lines below give
the thread's switches a second and its state.

*Why nice +15 did not help.* `sched_clock()` in this kernel is the tick
counter: 10 ms resolution (confirmed in the image's code). The scheduler
charges a task that wakes on a tick and sleeps before the next one
nothing at all, so its nice value never limits it, and Linux charges
its time to the task it displaced. That agrees with the 6.93 s charged
to a test that did 4.90 s of work. How the scheduler then chooses
between the two tasks was derived from `kernel/sched/fair.c` and has not
been traced on the Mac. An earlier measurement on the same machine
([phase 2](phase2.md)) points the same way: an idle Photoshop Mac in
the background used 57.6% of the processor at nice +15, and 19.9% once
its profile allowed background pauses.

Why the two losses do not add up is not known.

#### Changes

Both are compiled for the 68040 and their decision logic passes host
tests. Neither has run on a Mac. The expected figures are estimates.

1. `bluescsi-wifi` polls less ([networking](networking.md#idle-polling)).
   An idle adapter is read every 250 ms, not every 100 ms. Broadcast
   frames no longer restart 20 ms polling or cause a second read. An
   adapter without an IPv4 address is read once a second while another
   interface has one. With two boards that is about 5 commands a second
   in place of 22. At the estimated 0.9 points per command a second the
   loop should get about 89% with no MacBox running. Both figures rest
   on the assumption of three ESP interrupts per command. The interval
   also follows the rate of broadcast frames, so that the board's
   20-slot queue does not wrap unseen.
   `BLUESCSI_WIFI_FAST_POLL=1` in the daemon's environment restores
   the old polling.
2. An application launched from the Finder now pauses in the background
   as opted-in profiles do: after 12 quiet idle visits it sleeps for up
   to six 60 Hz periods at a time, ending before the next Time Manager
   deadline. The Finder and the Linux Toolbox agent run beside every
   such application and reach the idle hook too. Their visits count
   and can pause the Mac. In the first version of this change they
   restarted the 12-visit count about four times a second, and a host
   model of that gave one pause a second at best. The Mac should now
   pass through its event loop about 8 times a second in place of 50.
   How many of the 33 points that returns depends on what the Mac does
   on each pass and is not known. Confirm it with the "background idle
   pauses" count in the SIGUSR2 sample before trusting any gain. The
   slot-0 VBL queue (cursor and SlotVInstall tasks) runs once for each
   period slept, at most 9 times; the system VBL queue (VInstall tasks)
   still runs once per pause. The cost of the extra runs is not
   measured. A line in
   `/etc/macbox/nonap` with the application's name restores the old
   behaviour for that application, and `MACBOX_BG_SLEEP=0` on the
   kernel command line for all ([app Macs](app-macs.md)).

3. Measured on the Quadra on 21 December (integration build of main
   8545634 with this branch): change 2 alone never paused. The SIGUSR2
   sample of an idle Quill in the background read "background idle
   pauses 0". A diagnostic build showed why: the 12-visit grace period
   completed on every visit, but one active Time Manager task in the
   Mac (routine at 000f41dc) was always 30 to 520 ms overdue at the idle
   point, and `MacboxIdlePeriods()` answered 1 for any overdue task, so
   the pause length came out as 0. The same answer kept a Quill in front
   at one 10 ms period per wait ("idle batches 0"). Ignoring it is safe
   because Basilisk's timer thread fires a due task through
   `SetInterruptFlag(INTFLAG_TIMER)`, which wakes any idle wait, and
   `wait_for_input` does not sleep while that flag is pending, so
   `MacboxIdlePeriods()` now ignores overdue tasks. Why that task stays
   overdue (up to 520 ms suggests a late timer thread) is not known and
   is still open. With that build the background
   Quill paused about 7 times a second, its Mac thread switched 17 to
   22 times a second in place of 60, and the 2 ms loop got 71.6% of the
   processor with the Quill idle behind the desktop (66.7% without the
   change, 85.1% with no Mac), and 59.0% with the Quill idle in front
   (55.2%). The rest of the cost is in the kernel: 60 to 75% of the Mac
   thread's samples are outside the 68k code.

   Measured with the same builds, the 2 ms loop's share in each state
   (ORIGINAL is the Quadra's Dec 20 userland, A is main 8545634, B is A
   with this branch, D3 is B with change 3; all with the new
   `bluescsi-wifi`):

   | State | ORIGINAL | A | B | D3 |
   |---|---:|---:|---:|---:|
   | No Mac | 86.0% | 85.1% | 85.5% | |
   | Idle Speedometer in front | 64.0% | 62.9% | | |
   | Idle Quill in front | | 55.1% | 55.2% | 59.0% |
   | Idle Quill in background | 68.1% | 69.2% | 66.7% | 71.6% |

   With D3 an idle background Quill still costs about 13 points and an
   idle front one about 26, against targets of 5 and 10. Measured wakes
   a second on D3: Mac thread 17 to 22 behind, 75 to 83 in front (B);
   input thread about 42 in front (35 ms poll) and 11 to 15 behind; tick
   thread 53 to 103. Why the tick thread wakes more than 60 times a
   second was not found. Cutting these wakes is the next step; none of
   it is done.

4. A bug in main, found on the Quadra the same day and fixed here:
   every application opened from the Finder in a private MacBox ended
   with "Could not open NAME." before any Mac started. `desk-local` runs
   `desk box-route` under `set -e`, and box-route took the
   `DESK_PREFS` message that the desktop now sends every client after
   `DESK_WELCOME` for its answer and failed (measured: rc 1 with main's
   desk, rc 0 "private" with the fix). It now skips messages until
   `DESK_BOX_ROUTE` or `DESK_ERROR`.

5. A launching Mac never pauses in the background now: the pause waits
   for the first active window layout that macbox sends the desktop, or
   for an application that shows no window, three minutes counted from
   the first time it is idle in the background (not from launch). Before, it
   could start once the application was idle, a moment before its
   window was shown. Not measured; its effect should be small.

6. Launch boost (the owner's experiment): from window creation until
   the desktop shows the window, `desk` runs the Mac's emulation thread
   at nice -3 (then desk's own nice, now one step below desk's -5; the
   first Quadra run used -6, above desk, and was changed after review),
   in front or behind, and applies
   none of its usual values
   (front -2 or +2, behind +10 or +15). Then the normal rules apply. A
   Mac that never shows a window loses it after 180 s.
   `/etc/desk/no-launch-boost` (looked at about once a second, so it
   also ends a running boost) or
   `DESK_NO_LAUNCH_BOOST=1` turns it off. `desk.log` records the start
   and the end of each boost with its length and reason; `kill -USR1`
   on `desk` adds counters to the log. When a boost ends, `desk` also
   returns helper threads the Mac created during it, which inherit
   the boost nice, to the launch nice (only that rule is host-tested;
   the `/proc` walk is checked on the hardware only): measured on the Quadra before that was
   added, one such thread of an idle front Speedometer stayed at -6
   and woke 25 times a second, and the compute loop's share with that
   Mac in front was 53.0% against 64.0% on the ORIGINAL build (one run
   each; how much of the gap that thread caused is not measured).
   On that run the boost started and ended as designed ("ended after
   42471 ms (window shown)") and the window came to the front; its
   launch time is not valid because desk's post-restart snapshot
   checks were booting at the same time. Launch gain not measured yet. Because the
   kernel charges no time to a task that sleeps between ticks, a nice
   value only matters while the booting Mac computes for whole ticks,
   which a System 7 boot mostly does; that is an expectation, not a
   measurement. A test by hand earlier that night reniced the Mac 44 s
   too late and showed nothing.

#### The tick signal

The 60 Hz interrupt used to come from MacBox's tick thread
(`macbox-tick`). It woke every period, posted the interrupt and sent
the Mac thread a `tgkill`. Snow's SE/30 model profiled each wake at
about 67,000 clocks (4.3 ms) during Speedometer's CPU test:

| Item | Clocks per wake |
|---|---:|
| Scheduler: waking it, and a switch in and out (PELT and EEVDF 64-bit arithmetic) | about 28,000 |
| A slab allocated and freed for the `tgkill`'s signal, and memset | about 11,000 |
| Timekeeping | 6,000 |
| Interrupts that landed in the thread | 4,700 |
| System calls and seccomp (`clock_gettime64`, `clock_nanosleep_time64`, `tgkill`) | 4,300 |
| Sending the signal | 4,000 |
| User code | 1,800 |

That was 23.8% of the 68030, against 9% for the Mac's own code. It was
also the "tick thread 53 to 103 wakes a second" in the Quadra figures
above.

Now a POSIX timer on `CLOCK_MONOTONIC` sends `SIG_IRQ` straight to the
Mac thread every 16.625 ms (60.15 Hz), and the signal handler posts the
interrupt. The timer's signal is allocated once, and the thread it
interrupts is usually the one running, so no switch is needed. The tick
thread wakes once a second, for the Mac's `Time`, the 1 Hz interrupt
and the XPRAM save.

- **Ticks.** The kernel counts the periods a late or held signal stands
  for (`si_overrun`), and the Mac is paid one tick for each. No clock is
  read per tick. A stall of more than a second is not paid, as the tick
  thread's resync never paid it.
- **Idle pauses.** A pause of several periods (quiet foreground,
  background) holds `SIG_IRQ` back and sleeps to its own absolute
  deadline. Otherwise each tick would end it. Input still ends it at
  once. On waking, the one pending signal pays every period that passed,
  as slept periods, so the VBL queue keeps its rate.
- **Sound.** The tick's signal ends `MacboxSoundWait` itself: the
  handler clears the wait word, and the signal interrupts a wait in
  progress. desk still raises `macbox-tick` for a playing Mac, which now
  changes nothing ([Sound priority](control-panels.md#sound-priority)).
- **Interrupt flags.** The handler sets `INTFLAG_60HZ` without the
  interrupt lock, because the thread it interrupts may hold that lock.
  Every change of `InterruptFlags` is therefore one atomic operation.
- **Off switch.** `/etc/macbox/no-tick-signal` or
  `MACBOX_TICK_SIGNAL=0`, read when a Mac starts, restores the tick
  thread's 60 Hz loop. So does a failed `timer_create`. The SIGUSR2
  sample shows `tick signal on: signals N, periods in overruns N,
  dropped N` when the signal is on.

Measured in Snow's SE/30 model (68030 at 15.67 MHz, 16 MB, Speedometer
4.02 CPU test, model time, `tools/speed/snow-bench.py` on main
6382d3e's disk with only macbox replaced). These are model figures, not
measurements of a real SE/30:

| | main | tick signal | tick signal off |
|---|---:|---:|---:|
| CPU, window visible | 0.026 | 0.076 | 0.026 |
| CPU, minimised | 0.047 | 0.107 | 0.047 |
| `macbox-tick` thread, visible | 23.8% | 0.4% | 23.6% |
| Mac code share, visible | 9.0% | 25.9% | 9.2% |
| Context switches a second, visible | 147 | 60 | 147 |
| Scheduler share of all cycles, visible | 34.1% | 19.7% | 34.0% |

The off column is the new macbox with the switch file: it gives main's
figures. Score × test length stays the same (1.92 for main and 1.90
with the signal, visible), so the Mac's clock is right and the score is
not a clock error.

On the Quadra this should matter less, because the 68040 runs the same
kernel paths about 5.7 times faster (an A-line trap: 54 µs in the model
against 9.5 µs measured on the Quadra). By that ratio a tick wake costs
about 0.75 ms there, about 4.2% of the processor, and the signal about
0.5%. That predicts Speedometer CPU rising from about 0.54 to 0.57 or
0.58, and the fall in switches could add a little. This is arithmetic,
not a measurement.

#### The foreground wait while a Mac computes

Speedometer's CPU test on the Quadra scored either about 0.53 to 0.62
or about 0.39 to 0.48 in the same session. The overnight data of
22 December (`out/quadra-overnight-2026-12-22/`) show the same Mac
CPU time in a high and a low run (b2 0.588, b3 0.425: 526 and 527
jiffies), and in the low runs the processor was idle while the test ran:
the Mac thread was asleep for roughly 0.5 to 0.8 s inside the timed
part. Of 18 runs with the Mac under 80% of the first five seconds, 16
scored 0.48 or less. `_Microseconds` and Ticks are wall time, so a
sleep is charged to the pass. This reading has not been confirmed by a
run with the wait counters below.

Where the Mac thread can sleep while an application computes, on main
before this change:

1. At SynchIdleTime with no event pending (`DeskIdleWait`,
   `MacboxForegroundWait`), whenever the application calls
   `WaitNextEvent` or `GetNextEvent` between passes. A one-period wait
   ends on the next tick (the timer signal, or the 10 ms failsafe with
   the tick thread). Once the quiet foreground wait is eligible (32
   visits over 120 ticks, each within two ticks of the last) a wait
   lasts up to 8 periods: 175 ms failsafe with the tick thread, or its
   own absolute deadline with the tick signal.
2. The background pause and `MacboxSoundWait` do not apply to a
   foreground Mac without sound.
3. Page faults and I/O, which a CPU test should not cause.

Nothing in (1) asked whether the Mac was in the middle of a timed loop.

Now (`macbox/basilisk/wait_pace.h`, host test
`tools/speed/wait-pace-test.cpp`):

- **No sleep while timing.** A visit after a `_Microseconds` call does
  not sleep. An application that reads the clock on every pass of an
  otherwise idle event loop would never sleep again, so after 8 such
  visits in a row, each back within half a period, the clock reads no
  longer count until a visit comes after a longer gap.
- **No sleep while computing.** A visit after more than one period
  (16.6 ms) of work since the Mac last slept does not sleep. It sleeps
  again on its second visit in a row back within half a period. An idle
  Mac returns within a fraction of a period of each wake and sleeps as
  before; a loop that takes up to one period between wakes (a slow
  SE/30) also still sleeps on every visit.
- A visit that does not sleep returns at once, without Basilisk's own
  10 ms sleep, and restarts the quiet wait's grace period.
- **Every idle wait ends at its tick deadline** on `CLOCK_MONOTONIC`
  (the tick signal's timer or the tick thread's schedule, from the same
  start time), never later than the limit it had before (10 ms for one
  period, 175 ms quiet, 120 ms background, the held signal's own
  deadline). A late tick thread or timer signal no longer stretches a
  wait; a wait that ends just before its post comes back and waits
  again.
- Cost: one `clock_gettime` system call per visit and one after each
  wait.
- **Off switch.** `/etc/macbox/no-wait-pace` or `MACBOX_WAIT_PACE=0`,
  read when a Mac starts, restores main's waits (the log says
  `wait pace off`).
- **Counters.** The SIGUSR2 sample prints `wait pace on: skipped busy N
  timing N, clock-idle sleeps N, waits capped N, foreground slept N ms,
  longest N us (N us since last sample)`. "Capped" counts waits that
  ended at their tick deadline without a post. "Since last sample" is
  reset by each sample, so a sample before and after a run gives that
  run's longest wait.

Limits: work done in chunks shorter than half a period, between idle
visits and without clock reads, still looks idle. So do 8 or more
short passes in a row that each read the clock: from the ninth they
sleep again. Speedometer without the `_Microseconds` trap (before System 7.5)
times with the Time Manager, which this rule does not watch.

Untested on any Mac and in any emulator; only the decision logic has
host tests. Not compiled for m68k when written.

Quadra test plan (one machine, one agent, about an hour):

1. Boot the image with this macbox, nothing else changed. Start
   Speedometer 4.02 alone from the Finder. Check the log for no
   `wait pace off`.
2. Never pause the Wi-Fi worker that carries the address (`bswifi0`
   on 192.168.0.106) unless Ethernet or a serial console is attached.
   Run the measuring script detached, as `tools/appmacs/steal-probe.sh`
   does, and stop at most the spare adapter's worker.
3. For each condition, 5 CPU-test runs with the window visible and 5
   minimised. Per run record: score; `kill -USR2` of the Mac before and
   after, and the deltas of `foreground waits`, `quiet waits`,
   `skipped busy`, `skipped timing`, `waits capped`, `foreground slept`
   and the `longest ... since last sample`; `_Microseconds calls`; the
   Mac main thread's CPU share in the first 5 s after OK and over the
   whole test (`/proc/PID/task/PID/stat`, `/proc/stat`).
4. Conditions: (a) pace on; (b) `touch /etc/macbox/no-wait-pace` and
   restart Speedometer (main's waits); (c) pace on again. Report the
   median of 5 per condition and window state, not the mean, with every
   run's Mac CPU share beside its score. A run whose first-window share
   is under 80% is flagged, not dropped.
5. Expected if the reading above is right: with the pace on, `foreground
   slept` during a CPU test is near zero, the low mode (0.39 to 0.48)
   disappears and the median rises to the high mode (about 0.55 to
   0.6). If the low runs remain and `foreground slept` is small, the
   lost time is elsewhere (the tick signal builds already lacked the
   pattern; check page faults and the sampler's non-R samples).
6. Idle check: leave Speedometer idle 60 s with the pace on and off and
   compare the Mac thread's CPU share and voluntary switches a second.
   They should match within noise.

#### The background wait while a Mac computes

The wait pace above covered a Mac in front only. A Mac behind the
desktop (its window deactivated or minimised) never reached it:
`DeskIdleWait` (`macbox/basilisk/video_desk.cpp`) sent every idle visit
with no event to Basilisk's own `idle_wait()` (the semaphore until the
next 60 Hz post, else 10 ms), and after 12 quiet visits the background
pause (`background_idle`, `main_macbox.cpp`) could nap up to six
periods. A minimised Speedometer that calls `WaitNextEvent` between
passes was charged that wall time like a visible one would have been
before #90. The minimised CPU score on the Quadra (0.68 to 0.72, native
about 0.97) does not say how much of the gap this is.

Now (`BackgroundPace` in `macbox/basilisk/wait_pace.h`, host test
`tools/speed/wait-pace-test.cpp`):

- **The same rule behind the desktop.** A background visit with no
  event asks its own copy of the foreground rule (`IdlePace`, the same
  type as `ForegroundPace`, unchanged): no sleep after a `_Microseconds`
  read since the last visit (up to 8 quick clock-polling visits in a
  row), and no sleep after more than one period (16.625 ms,
  `MAC_TICK_PERIOD_NS`) of work since the last sleep, until two quick
  visits in a row.
- **The nap holds.** A visit that skipped its sleep also makes the next
  `DeskCanNap()` of that visit say no, so the background pause neither
  starts nor counts toward its 12 quiet visits. The hold ends with the
  visit.
- **Where the Mac resumed.** On a sleep verdict `DeskIdleWait` takes
  Basilisk's `idle_wait()` itself (the same wait as before) and reads
  the clock on waking. After a nap the first 60 Hz interrupt (the
  pause delivers the pending one as it ends, `DeskDirectPoll`) gives
  the clock reading; if none came before the next visit, that visit
  counts no gap. Without this a nap would count as six periods of work
  and the next visits would skip.
- Unchanged: the repeated-head rule (an event left at the head of the
  queue) and the sound wait come first; a sleep verdict waits exactly
  as before; the foreground wait.
- Cost: one `clock_gettime` per background visit with no event, one
  after each sleep, one after each nap.
- **Off switch.** `/etc/macbox/no-bg-pace` or `MACBOX_BG_PACE=0`, and
  also the wait pace's own `/etc/macbox/no-wait-pace` or
  `MACBOX_WAIT_PACE=0`. Read at the Mac's first background visit; the
  log then says `macbox: background wait pace on` or `off` once.
  `macbox-local` and `macbox-app` pass neither variable from the kernel
  command line or `/run/macbox-switches` (they pass only `MACBOX_TT`,
  `MACBOX_KFLUSH` and `MACBOX_KFPU`), so on the Mac the switch is the
  file: create or remove it, then start the Mac again.
- **Counters.** At most every 10 s, and only when a count changed, the
  log gets `macbox: background pace: skipped busy N timing N, naps held
  N` (totals since the Mac started). "Naps held" counts visits whose
  nap the hold refused when the pause's own rule would have allowed
  it.

Limits: the same as the foreground's. A Mac behind the desktop also
waits for the processor while desk draws, and such a wait counts as
work. The pace sees only background visits with no event, so the first
one after the Mac goes behind the desktop, or after a stretch of
visits with an event pending, counts the time since the last one as
work. In each case an idle Mac sleeps again from its second quick
visit; at most two visits skip.

QEMU q800 (68040; no figure here is a speed figure), 24 December, a
restored Speedometer app Mac deactivated behind a desk window
(minimising sends the same deactivate event):

- Idle for 30 s, pace on and off: the same 18 voluntary switches a
  second and 270 pauses each way; with the pace on no visit skipped.
  The log said `background wait pace on`, and `off` with
  `/etc/macbox/no-bg-pace`.
- Speedometer 4.02 CPU, 1 and 99 iterations, ran to a score both ways.
  During the 99-iteration test (about 200 s) the Mac thread ran about
  96% of the time and went through its idle point almost never: the
  counters moved only when the test ended (`skipped busy 1 timing 2,
  naps held 2`). If the real Quadra behaves the same, this change
  cannot raise the minimised score, and the measurement below will say
  so through its skip counters.

Quadra measurement pending.

Quadra test plan (one machine, one agent, about 90 minutes, one boot):

1. Boot the image with this macbox. Start Speedometer 4.02 alone from
   the Finder. Leave the Wi-Fi worker alone as in the plan above.
2. Conditions: (a) default; (b) `touch /etc/macbox/no-bg-pace`, quit and
   start Speedometer again (the log says `background wait pace off`);
   (c) `rm /etc/macbox/no-bg-pace`, start again.
3. Each condition: Speedometer 4.02 CPU, 5 runs minimised (Cmd-M within
   3 s of OK, or the title bar's minimise box if Cmd-M reaches the Mac
   instead, as it did in QEMU) and 5 with the window deactivated but visible (click the
   desktop after OK). Per run: score, the Mac thread's CPU share over
   the test (`/proc/PID/task/PID/stat`, `/proc/stat`), and the last
   `background pace:` line of the log before and after the timed part.
   Report medians.
4. Idle: Speedometer idle and minimised, 60 s each way (a and b):
   `deskstat -s 60`, and `tools/appmacs/steal-probe.sh`'s voluntary
   switch rate of the Mac thread (about 17 a second with the nap). It
   must not rise with the pace on.
5. Decision: keep it on if the minimised median rises by 0.02 or more
   and the idle switch rate and CPU share do not change. Skip counters
   near 0 during the timed part mean the Mac did not sleep at its idle
   point anyway: the minimised loss is elsewhere (desk, the scheduler,
   the tick).

#### Launch time

Measured on 21 December, from the `desk-import` command to the app
window in `desk.log` (details in [app Macs](app-macs.md#4-measurements)):

* Every Finder-launched app Mac boots System 7.5.3 in full: "Finder
  idle" comes 20 to 22 s after macbox starts when it is alone, on every
  build (ORIGINAL, A, B, D3), 27 to 36 s with another Mac open and
  about 58 to 61 s when two start together. These Macs never save or
  use a snapshot.
* Before that, staging an application from `/Volumes/SCSI` takes 3 to
  19 s (Quill, 1.3 MB; varies run to run), and from `/home` 3 to 5 s.
  The `doas` to `macbox-local` to `macbox-ns` to `macbox-init` chain adds
  3 to 9 s.
* A clean launch of Speedometer alone showed its window 33.5 to 36.6 s
  after the command on ORIGINAL and 34.8 s on the final integration
  build. Quill took 35 to 64 s alone.
* The stuck window from the experimental build did not reproduce in 14
  launches on ORIGINAL nor in 8 on A, B and D3.

What would help most, in order (inferred): start app Macs from a
snapshot or without the Finder (main's Finderless start, which needs
`/var/lib/macbox/appbase.shell` from a rebuilt HDA; PR #56 measured
about 5.8 s of Finder work per launch in QEMU, not on the Quadra), then
stage applications from the SCSI volume without copying.

#### Speedometer 4.02

Run in a MacBox on the Quadra, Quadra 605 = 1.0. The Centris 610
figures are Speedometer's own built-in "Mac Centris 610" record
(Analysis, Comparison), a 20 MHz 68LC040 without FPU. All measured.

| Run | CPU | Graphics | Disk | Math | Overall |
|---|---:|---:|---:|---:|---:|
| Centris 610 (built-in record) | 0.80 | 0.66 | 0.77 | 3.50 | 0.80 |
| ORIGINAL, alone | 0.530 | not run | 2.076 | 9.408 | not given |
| ORIGINAL, idle Quill behind | 0.443 | not run | 1.663 | 7.220 | not given |
| A, alone | 0.523 | 0.557 | 1.981 | 9.341 | 0.707 (88%) |
| D3, alone | 0.528 | 0.565 | 2.039 | 9.147 | 0.716 (90%) |

On ORIGINAL Speedometer refuses the monochrome and grayscale tests (one
screen depth), so it gives no Graphics or overall rating. Builds from
main offer 1, 2, 4 and 8 bits: A scored 0.528, 0.564, 0.578 and 0.558
there, D3 0.528, 0.559, 0.578 and 0.561. 16 bits is not offered. The
overall rating meets the 80% target; CPU is only 65 to 66% of the
Centris on every build and is not explained (user code runs at full
speed per cycle; about 15% of the processor goes elsewhere with no Mac
open). A run of D3 with an idle Quill behind gave CPU 0.417 and no Disk
result, so no valid overall rating.

##### 28 December 2026, main 38f975c

The card built from main 38f975c (quadra profile, default trusted command
line, 640x480 at 8 bits, Speedometer in a 6 MB MacBox, nothing else open),
with the method of 22 December: input over desk's Remote Access, no SSH
during a run, 90 s to settle after the starting login. Load at the start of
each run was 0.41 to 0.82.

| Run | CPU | Graphics | Disk | Math | Overall |
|---|---:|---:|---:|---:|---:|
| Centris 610 (built-in record) | 0.80 | 0.66 | 0.77 | 3.50 | 0.80 |
| CPU alone, visible (3 runs) | 0.704 (0.695–0.722) | | | | |
| CPU alone, minimised (3 runs) | 0.715 (0.711–0.720) | | | | |
| Performance Rating, pr2 | 0.699 | 0.879 | 2.714 | 12.341 | 1.005 (126%) |
| Performance Rating, pr3 | 0.695 | 0.845 | 0 | 12.690 | none |
| Owner's Run All Tests, before the series | 0.721 | 0.817 | 2.632 | 12.753 | 0.995 |

On 22 December (main f97e6df) the same tests gave CPU 0.495 visible and
0.595 minimised, spread 0.39 to 0.61, and an overall rating of 0.657. The
visible and minimised scores are now almost the same and the spread is
small. Colour QuickDraw in the owner's run: 1 bit 0.74, 2 bits 0.78,
4 bits 0.76, 8 bits 0.82. No macbox exception lines; dmesg clean. During
a rating run macbox had about 64% of the processor, desk about 6%, and the
machine was about 27% idle.

Notes on the runs:

* A rating run shows the drive dialog first. In a foreground MacBox the
  Mac's own Standard File dialog keeps the processor at 98 to 100% while it
  waits, so a harness that waits for the Mac to go idle never sees it. One
  run (pr1, CPU 0.315) is invalid for that reason: the harness's own SSH
  logins, each costing the Quadra 35 to 75 s of processor, ran during the
  tests. Later runs click the drive dialog after a fixed 10 s and poll
  rarely.
* pr3 scored Disk 0 with 0 iterations although OK was clicked, as pr3 did
  on 22 December. Not understood.
* Not measured, because they need root on the Quadra and a new kernel
  command line set in Penguin at the Mac: direct drawing at 8 bits, the
  translation table over all Mac RAM (`macbox_tt=16M@0`) and the
  frame-buffer cache modes (`m68k_fbcache=nonser|wt`).

Not done:

* A `sched_clock()` read from the VIA timer would let nice values and
  per-process CPU figures work for tasks that sleep between ticks. It
  needs care around the timer interrupt and a hardware test.
* `mac_esp` could select through the chip's FIFO
  (`ESP_FLAG_USE_FIFO`, as `am53c974` does) and take an interrupt in
  place of the masked wait. That changes selection for every device on
  the bus, the startup disk included. It has not been compiled or
  booted and is not in `patches/kernel`.
* `DisableStatusLED=1` under `[SCSI]` in each board's `bluescsi.ini`
  should remove the selection wait at its source. Not tried. Only the
  owner edits it: the same file holds the Wi-Fi credentials, so agents
  do not touch it. Measure it as its own arm, after the quiet ramp.

#### Measuring it again

`tools/appmacs/steal-probe.sh` repeats these tests on the Mac. Run it as
root with the desktop idle and the Macs in question in the background.

```sh
scp tools/appmacs/steal-probe.sh mac@quadra:/var/tmp/
ssh mac@quadra
doas sh /var/tmp/steal-probe.sh          # about 2 minutes with one background Mac
doas sh /var/tmp/steal-probe.sh -n -s 20 # measure only, pause nothing
```

It prints the machine state, then what the machine and every MacBox
thread do over ten seconds without the probe: switches a second, the
time Linux charged, the `MacBoxSamples` split and the interrupt rates.
About 50 voluntary switches a second on a background Mac thread is the
10 ms sleep. About 17, two sleeps in each pause of about 120 ms, means
the pause is working. Then it runs
`speedprobe -s` with nothing paused, with the Wi-Fi workers paused,
with each background MacBox paused in turn, with all of them paused,
and with nothing paused again, and ends with one line per test. To see
where a computing Mac application's time goes, start its work first and
use `-n -s 20`: if the Mac thread is charged well under 80% during a
compute test, the lost time is processor share, not a slow processor.

The work runs detached and the terminal only follows the log
(`/var/log/steal-probe.log`), because pausing Wi-Fi can drop the SSH
session. Nothing is printed while a test runs: a line sent over SSH
restarts fast Wi-Fi polling. A watchdog resumes whatever a test paused
after 75 seconds, even if the script is killed, and at once if the
watchdog itself is terminated. The script holds
`/var/log/steal-probe.log.lock` while it runs. Remove a stale one with
`rm -r`. It writes nothing to `/tmp` or `/run`
([known issues](known-issues.md#kernel-bug-in-tmpfs-directories-on-the-quadra-profile)).
After a boot with a read-only root, `/var/log` is a tmpfs too. The
log then goes to `/var/tmp/steal-probe.log`, and the script refuses a
`-l` path in a tmpfs unless `STEAL_PROBE_TMPFS=1` says the kernel has
patch 0090.
A system built before `speedprobe -s` existed needs the static binary
from `out/quadra-speed/rootfs-extra/usr/bin/` copied to `/var/tmp`.
The script takes the first of `PATH`, `/var/tmp` and `/tmp` that has
`-s`, so the copy wins over an older `/usr/bin/speedprobe`. With only
an old one it warns in the log: each test then runs the whole quick
table, up to 240 seconds with the processes paused, and makes a file
beside the log.

### Toward a Centris 610 (29 December 2026)

Goal: Speedometer 4.02 CPU at 0.80 (the Centris 610's record) or better
with the Mac's window visible. One Quadra 610 (48 MB, 640x480x8 on the
built-in video), Speedometer alone in a 6 MB MacBox, CPU test only,
driven over desk's RFB socket by `tools/speed/speedometer-cpu.sh` with
scores read exactly by `score-read.py`. Medians of 5 visible and 3
minimised runs; runs sat within about ±1% of their median, with an odd
low run (0.688) now and then.

| Build | Visible | Minimised |
|---|---|---|
| Card from 38f975c with PR #177 (start) | 0.735 | 0.773 |
| desk: quiet a busy front Mac 0.7 s after input, not 2 s | 0.743 | 0.779 |
| macbox: busy state from the Mac thread's EmulOps too | 0.745 | 0.775 |
| kernel `macbox_tt=16M@0`: the whole Mac under the TT window | 0.747 | 0.775 |
| desk: quiet polls held 1.5 s after an idle point | 0.749 | 0.777 |
| main merged in (kernel q9bf64102, 7.5.3 disk at ID 0) | 0.747 | 0.769 |
| macbox: shape scan every 100 ms, not 35, while the Mac computes | **0.774** | 0.767 |

The last step removed the whole difference between a visible and a
minimised window. macbox's desk input thread scanned the Mac's window
shapes every 35 ms while its window was in front, about 20 wakes a
second more than in the background; it now scans every 100 ms once desk
has been told the Mac is busy and nothing has come from desk for 0.7 s.
Visible runs: 0.774, 0.766, 0.777, 0.771, 0.775.

The same Quadra booted natively into System 7.5.3 (OpenRetroSCSI 7.5.3
on the card's SCSI ID 0, 52 MB, same screen) scores **0.89** on the same
CPU test. So the visible 0.749 is 84% of the native speed, minimised
0.777 is 87%, and the 0.80 goal means 90% of native. Speedometer's
native record is kept under `out/q/native753/` (a binary `McRc`
resource; the per-subtest figures in it are not decoded yet).

The TT window (patches 0185 and 0186) ran on the real Quadra for the
first time: the kernel moved to physical 16 MB, `macbox_tt_owned 1`,
"Mac RAM 0-14 MB (all of it ...) without ATC misses", and it worked, but
it did not change the CPU score. ATC misses are not what holds this test
back. The card was put back on its own kernel afterwards.

Where the time goes during the test, from `tsamp` (`TS=`, 0.5 s
samples, about 1% of the processor):

* Minimised, macbox has 95 to 98% of the processor while the test
  computes, desk about 1%, bluescsi-wifi under 1%, idle 0 to 3% at the
  ends. Over whole runs the Mac thread's `MacBoxSamples` (24 runs of
  three builds, the .0 and .1 snapshots) are 88% user, 8% kernel trap
  assembly (mactrap) and 3.5 to 4% other kernel time: about 12% of the
  thread is spent in the kernel, which native Mac OS does not enter at
  all. 0.88 x 0.89 is 0.78, the minimised score, so the Mac's own code
  probably runs at native speed and the kernel entries are the gap. The
  samples are taken in the timer interrupt, so work that is in step with
  the tick is undercounted, not over. (An earlier reading of 97% user
  came from a window in the middle of a run that SSH had disturbed.)
* The kernel entries: SIGUSR2 totals taken just before Return and just
  after the test (`USR=1`) give 118,542 A-line traps, 20,860 privileged
  instructions, 3,601 EmulOps and 772 SIGILLs between them in a visible
  run, about 47 s. The Mac at rest between runs makes about 2,300 A-line
  traps a second, so the test itself makes roughly 4,000 to 5,000 a
  second, not the 2,100 assumed before.
* Visible, desk takes 12 to 13% during the test, in bursts of 30 to 45%
  when Speedometer reaches an idle point to redraw its counter (about
  every 1 to 2 s) and desk returns to its interactive polls; between them
  it is near 0. The busy notice from macbox came 0.5 to 1.5 s after the
  last idle point (the tick thread looked once a second), so the first
  quiet interval started late.
* Not settled: bluescsi-wifi's slow back-off after SSH traffic. A run
  with `PRE=25` (25 s between the last SSH exec and Return) was recorded
  as no different, but the runner did not apply `PRE` until later, so
  that run proves nothing. The sampler shows bluescsi-wifi under 1%.
* FSAVE and FRESTORE (`f327`/`f35f` at Mac 00023870 and 00023898, the
  only entries in the SIGILL ring) are not on the kernel fast path, as
  this page said before: they reach macbox as SIGILL, about 16 a second
  over a run.

Measuring lessons: every SSH exec costs the Quadra seconds of processor
(the snapshots run outside the timed part); a busybox shell loop that
reads `/proc` is far too heavy (it reads a byte per system call, and
`/proc/stat` is rebuilt for each); reading every `/proc/PID/status`
takes over a second. A sampler or a second SSH exec just before Return
cost 5 to 40% of a run. A SIGUSR2 to macbox during the test is worse:
its dump goes through a pipe into awk, and a visible run fell to 0.41.
Once, a SIGUSR2 sent just before Return crashed macbox (SIGSEGV at host
pc c5b60000 while the Mac thread was in the IRQ EmulOp; log kept in
`out/q/crash/`), so `USR=1` is for diagnosis only.

Snapshot order (30 December 2026). Up to then `speedometer-cpu.sh` read
`/proc/uptime` first and `/proc/interrupts` and `/proc/m68k_atc` only
after walking every `/proc/PID/status` and `stat`, more than a second
later. Rates taken over a window against the uptime were therefore off
by the difference between the two walks. The timer read 94-102/s at
100 Hz and 57-60/s at 60 Hz, which looked like lost ticks. Most likely
it was that difference (m-4 read 102.3/s at 100 Hz and n3 60.08/s at 60 Hz,
above the nominal rate, which lost ticks cannot do), but only QEMU has
run the new order so far (99.66-99.80/s old, 100.00/s new): the `hz=`
of the first new-order runs on the Quadra will confirm it or not.
The snapshot now reads the clock and every counter together, then marks
`snap-fast` and `snap-walk` with the uptime around the slow walk. The
first snapshot also moved from just before Return to before the Cmd-R
step (`SNAP0=late` keeps the old place), because the counted runs had
scored about 1% below the launch warm-ups. With the new place the window
from `.0` to `.1` also holds about 7 s of opening the dialog, so rates
over the window and `mac_user` compare only between runs with the same
`snap0=`; the `.marks` file gives the build machine's time of each
snapshot and of Return. `PRE=` does not quiet
bluescsi-wifi, because the RFB connection that sends Return is network
traffic too. The validity check now needs 3 s of Mac-thread samples at
the measured tick rate, not 300, so 60 Hz runs no longer show INVALID.
A run with enough Mac CPU time but no score is marked LOST,
as in the validity fix from the 60 Hz draft; insufficient CPU time still
means INVALID, as does a score containing unrecognised glyphs. This check
does not require changing the kernel's tick rate.
Before each run the harness now syncs the Quadra and waits `SETTLE`
seconds (default 10), before either snapshot order opens the dialog.
The Wi-Fi experiment found launch writeback taking about 6 s of 040 CPU
and spoiling both arms. Ten seconds is a starting point, not a measured
settling bound; check the disk activity on the real machine. `SETTLE=0`
still syncs. Host regression coverage is
`python3 tools/speed/speedometer-cpu-test.py`.

### Quiet host

The Linux services that wake on a timer while a Mac computes. Each wake
costs 4 to 11 ms on a 16 MHz 68030, most of it in the scheduler. The
measurements are from the Snow SE/30 model (16 MB, branch
`perf/snow-bench`, model-clock timing), not from a real Mac. The
one-session plan for the Quadra is in
[quiet-host-test-plan.md](quiet-host-test-plan.md).

| What | Before | Now | Off switch |
|---|---|---|---|
| `remote-ssh-watch` (disks with Remote Access) | every 10 s: `pidof`, `stat`, `grep`, subshells | parked while desk's server listens; builtins only ([remote access](remote-access.md#cost)) | `/etc/remote/no-park`, `REMOTE_SSH_PARK=0` |
| `macprintd` | every second | only for a deadline ([printing](printing.md#the-service)) | `/etc/macprint/tick`, `macprintd -t` |
| desk's quiet hint | none | `/run/desk/quiet` while a Mac is the active window or runs behind the bare desktop; held 3 s through an overview, panel or animation; cleared at once for another application; remade if removed | `/etc/desk/no-quiet-hint`, `DESK_NO_QUIET_HINT`; `/etc/desk/quiet-hint-front-only` or `DESK_QUIET_HOLD_MS=0` for the first version (active Mac only, no hold) |
| Finder idle checks | every 1.5 s | every 30 s under the hint (6 s without inotify), at once when it goes ([background wakes](background-wakes.md)) | `DESK_FINDER_QUIET_MS=1500`; `DESK_FINDER_QUIET_MS=6000` or `/etc/desk/no-quiet-wakes` for the first version |
| BlueSCSI Wi-Fi idle reads | 250 ms ceiling, 1 s on standby, status every 3 s | 1 s and 10 s under the hint, a standby spare's status every 10 s ([networking](networking.md#idle-polling)) | `BLUESCSI_WIFI_QUIET_MS=0`; `BLUESCSI_WIFI_QUIET_STANDBY_MS=5000` for the first version |
| BlueSCSI Wi-Fi climb after a frame | 10 then 25 ms a read: 1 s after 44 reads, about 20 s | unchanged by default; with `BLUESCSI_WIFI_QUIET_RAMP=150` or `/etc/bluescsi-wifi-quiet-ramp`, under the hint with the Mac busy (`/run/desk/busy`), half again a read: 1 s after 10 reads, about 2.3 s; 16 or 17 reads in a 5 s CPU test instead of 23 (host test) ([networking](networking.md#idle-polling), the quiet ramp). Not measured on the Quadra yet | `echo 0 > /etc/bluescsi-wifi-quiet-ramp` (within 3 s) |

On the Quadra 610 (overnight 2026-12-22) the hint made by hand halved
interrupt time (4.6% to 1.7%) and gave Speedometer CPU 0.584 visible,
but the hint set by desk gave 0.490 with 19 to 25 ESP interrupts a
second against 15. desk's log of that run did not record when the hint
was set, so the cause is not known; the busy and idle flips under a
second that were seen came from the quiet front Mac (#83), not from the
hint. The hint's rules were made sturdier for the next run
(desktop/src/quiet_hint.h): a hold, a minimised Mac, the file remade if
gone, and every change logged (`quiet hint on (a Mac is active)`) in
/run/desk/desk.log. Not yet measured on a real Mac.

Speedometer 4.02 CPU in a MacBox on the Snow SE/30 (2 runs each; `main`
is f97e6df; Mac code is the share of all cycles spent in the Mac's RAM,
the finer measure, since one step of the score is 2 to 4%):

| Snow, image | main visible | now visible | main minimised | now minimised |
|---|---|---|---|---|
| stock Snow | 0.0265 (Mac code 8.9%) | 0.029 (10.2%) | 0.046 (15.5%) | 0.0465 (16.4%) |
| ADB-quiet Snow | 0.044 (14.9%) | 0.0465 (16.3%) | 0.068 (23.2%) | 0.0685 (23.3%) |
| stock Snow, Remote Access on (mode 7) | 0.0195 | 0.0305 | did not finish in the bench's window | 0.029 (see below) |

With a Mac in front the score rises 6 to 9% (Mac code +10 to 15%): the
Finder drops from 2.7 to 3.1% of the processor to 0.8 to 0.9%, and
`macprintd` from 0.5% to nothing. Minimised the gain is 1% (only
`macprintd`). On a disk with Remote Access the parked watch is worth
+56% visible. Its minimised figure is held down by a `dropbearkey`
process at nice 19 that takes 17% of the processor for the whole run on
both images: `S05machine`'s fingerprint check, which spends its time in
the kernel's entropy code (`fast_mix`), presumably waiting for the
random pool on an emulated SE/30 with almost no input. That is older
than these changes and was not looked into further.

What else wakes, and was left alone:

* The ADB interrupt fires 271 times a second in Snow even with no input.
  That is Snow's VIA model, which shifts the ADB register every 3 ms
  forever. The Quadra 610, with the same Mac II ADB and `via-macii`
  driver, takes 2.4 ADB interrupts a second when idle
  (`/proc/interrupts`). Nothing to change in Copland. A Snow patch that
  stops the idle shifting (`SNOW_ADB_IDLE_QUIET=1`) raises every Snow
  result and is shown above where measured; two of seven boots with it
  stuck at Speedometer's Hardware Information window.
* `noirqdebug` gained 4 to 6% only because of that ADB storm; at the
  real rate of about 100 interrupts a second it is worth about 0.2%.
* Kernel threads (kworker, ksoftirqd) take under 0.2%. `deskindex` was
  idle (0.05%). Dropbear blocks while idle.
* desk itself looks at `/etc/desk/no-sound-priority` once a second, and
  BusyBox and the Finder make a `get_thread_area` system call for every
  thread-local access (46 a second from the Finder). Other changes deal
  with those.
* With the Mac minimised the Finder's desktop is the active window, so
  there is no hint and the Finder still checks every 1.5 s.

On the Quadra the same work costs about 1/3.5 of the time (native
Speedometer CPU 0.97 against 0.28 on the SE/30) and the ADB storm does
not exist. The arithmetic estimate, not a measurement: Finder about
+0.9%, macprintd +0.15%, the SSH watch +1.2 to 1.9% (6 forks and execs
of 10 to 20 ms each per 10 s), and Wi-Fi +4 to 6% (from about 5 to
about 1.2 commands a second at about 0.9 points each). Together about
+6 to 9%: MacBox CPU from 0.54 to about 0.57 to 0.59, 72 to 74% of the
Centris 610.

### A 60 Hz tick on the Quadra (30 December 2026)

`M68K_PROFILE=quadra` used to set `CONFIG_HZ=100`. It now keeps the
fragment's 60, as the portable kernel does ([A 60 Hz kernel
tick](performance-030.md#a-60-hz-kernel-tick) has the 030 figures and the
audit of every use of `HZ`). `M68K_HZ=100 M68K_PROFILE=quadra
scripts/build.sh` builds the 100 Hz kernel again.

Measured on the Quadra 610 with main 54213d3 built with `M68K_HZ=60`
(kernel qa8d8fe3e), against the same main at 100 Hz (q7e56c2ab):

| | 100 Hz | 60 Hz |
|---|---|---|
| timer interrupts a second | 100 | 60.01 |
| `clock-probe.sh`, Mac idle: Mac Ticks | 60.14 | 60.14 (100.0%, verdict agree) |
| `quadra_pcm` `lead_samples` (patch 0161) | 768 | 960 |
| Speedometer 4.02 CPU, visible | 0.769 (median 0.771, n=7) | 0.7785 (median 0.779, n=6) |
| minimised | 0.768 (n=4) | 0.780 (n=4) |
| first test after a launch | about 0.775 | 0.787 (n=9) |

After 20 sound starts at 60 Hz the driver counted no padded samples, no
empty FIFO, no late ticks and no lost jiffies. The CPU figures are about
1.2% higher at 60 Hz, but the comparison is not clean: the 100 Hz runs
were long series of tests after one launch and the 60 Hz runs one counted
test per launch, and the tick rate also changes how every timeout rounds
(a 35 ms wait of the input thread becomes 50 ms, desk's 25-40 ms polls
33 or 50 ms). So the gain is not all the tick's own cost. The Graphics tests
have not been run at 60 Hz.

At 60 Hz Speedometer lost its window in the third CPU test after every
launch ("opcode 2f08 at pc 003e8144 -> Mac exception vector 10"). The
cause was not the tick: Basilisk's audio component (`audio.cpp`) writes
its 68k glue into a fresh block on every Open and ran it without a cache
push, so the copyback 68040 could fetch stale lines. The tick rate only
moves the timing: 100 Hz lost a window once too, though its log was not
kept to show the same fault. With the push
after the glue stores (branch `macbox/audio-glue-flush`) 24 tests in four
launches at 60 Hz ran clean, mean 0.7814. The 60 Hz default must not ship
without that change.

What else counts ticks on the Quadra:

- `MacBoxSamples` comes one a tick, so a test's sample count is 0.6 of
  the 100 Hz count (244 to 275 for the CPU test instead of about 460).
  `speedometer-cpu.sh` now asks for 3 s of samples at the measured timer
  rate, and calls a run LOST when the shot has no score. Before, 300
  samples was the bound, so every 60 Hz run read INVALID and a lost
  window, where the Mac thread kept running (1178 samples), read ok.
- `/proc/PID/stat`, `/proc/stat` and `times()` count in `USER_HZ`, 100 at
  any `HZ`: `ts-read.py`, `tsamp` and the utime fallbacks are unchanged.
- `clock-probe.sh` compares the timer with 60 or 100, whichever is near.
- macbox's tick signal, its wait deadlines and `quadra_pcm` take the
  jiffy from the kernel (`clock_getres`, `HZ`), and desk's sound clock
  tolerates 50 ms of lateness. All of them already ran at 60 Hz on a
  Quadra under the portable kernel.
- Sleeps, `poll()` timeouts and time slices round to 16.7 ms instead of
  10 ms: the NuBus stuck-line poll, the network receive thread's short
  sleeps and desk's animation frames. Input itself wakes on its
  interrupt, not on the tick. Input latency has not been measured at
  60 Hz.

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
While a sound plays, an idle Mac instead waits only until the next tick
(`MacboxSoundWait`), so the Sound Manager is pulled on every 60 Hz
interrupt; see [Sound](control-panels.md#quadra-speaker-experimental).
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

## Findings of 30 December 2026 (Quadra 610)

All figures are Speedometer 4.02 CPU on a real Quadra 610 unless marked
otherwise. Native Mac OS scores 0.89 (one hand-driven run, so it carries
some uncertainty). The raw data stayed under `out/`, which is not in git.

- **Baseline** (main 54213d3): 0.769 visible and 0.768 minimised at
  100 Hz; 0.7785 and 0.780 at 60 Hz.
- **A-line traps are not the gap.** The CPU test makes about 145 traps a
  second. The 4,000 to 5,000 a second seen earlier come from the dialogs
  around it. Speedometer Graphics makes about 2,800 a second.
- **Kernel-entry changes** (patches 0237 and 0238, and the JSR for the
  60 Hz interrupt) gave no measurable gain stacked together: 0.7722 against
  0.7717. Kernel time fell (mactrap about 8.1% to 6.6% of samples). Only
  about half of the interrupt calls took the JSR, which is unexplained.
- **A timed wake is dear:** about 1.19 ms (29,000 cycles) of the computing
  program's time, the same within a process and across two
  (`tools/speed/wake-probe.c`). QEMU counts put the cause in cache refill of
  an 18 KB kernel path.
- **Scanning window shapes less often** while a Mac computes (500 ms for
  100 ms): +1.74% on counted runs (standard error 0.74%) and +1.21% on
  warm-ups (0.54%), over 12 launches. Undecided under the rule set before the
  run.
- **Speedometer's window loss** (`opcode 2f08 at pc 003e8144`) was the sound
  component's 68k glue run without a cache flush. With the flush, 24 of 24
  tests passed. A whole-cache flush after BlockMove did not cure it.
- **Harness traps.** A `sync` inside a timed window writes a launch's dirty
  data back and costs about 43% of the score. Warm-up runs score about 1%
  above the counted runs that follow an SSH snapshot.
- **Open:** 60 Hz as the Quadra default still needs a run at both rates,
  including Graphics and minimised tests. The Wi-Fi pause and Wi-Fi back-off
  experiments gave no result.
