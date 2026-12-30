#!/bin/sh
# clock-probe.sh: compare a running MacBox's guest clock with the Linux
# clock (docs/quadra-speed.md). POSIX sh and awk only, for BusyBox.
#
#   clock-probe.sh [-n SECONDS] [-l LOG] [-w SECONDS] [PID]
#
# Sends the documented SIGUSR2 to the MacBox twice, SECONDS apart (default
# 60), and reads the two counter samples back from its log. It reports
# Mac Ticks (low memory 0x16A) and the tick thread's heartbeat per host
# second, against the nominal 60.15, and the kernel's own timer interrupt
# rate. It also reports the share of the CPU the Mac thread had, and, from
# a MacBox that logs them, whether the guest's _Microseconds trap is still
# MacBox's routine and how often the guest called it. It does not read the
# framebuffer or inject input. Each sample costs the Mac a few
# milliseconds of log writing.
#
# The verdict is about Ticks only. _Microseconds and the Time Manager
# return wall-clock time, so a pass timed with them also counts the time
# the Mac thread did not run.
#
# Run it as root or as a user in group admin: the log is 0640 root:admin.
# The user must also be allowed to signal the MacBox. Without PID it takes
# the only MacBox running. Without -l the log is worked out from the
# process's arguments as macbox-boot, macbox-local, macbox-run, macbox-app
# and macbox-start name it. -w is how long to wait for the samples to
# reach the log (default 20).
#
# Exit status: 0 measured, 1 could not measure, 2 usage.
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C

seconds=60
wait=20
log=
usage() { echo "usage: clock-probe.sh [-n SECONDS] [-l LOG] [-w SECONDS] [PID]" >&2; exit 2; }
while [ $# -gt 0 ]; do
    case "$1" in
        -n) [ $# -ge 2 ] || usage; seconds=$2; shift 2 ;;
        -l) [ $# -ge 2 ] || usage; log=$2; shift 2 ;;
        -w) [ $# -ge 2 ] || usage; wait=$2; shift 2 ;;
        -*) usage ;;
        *) break ;;
    esac
done
case "$seconds" in ''|0*|*[!0-9]*) usage ;; esac
case "$wait" in ''|0*|*[!0-9]*) usage ;; esac
[ $# -le 1 ] || usage

pid=$1
if [ -z "$pid" ]; then
    # Go by process name. Helper programs share the "macbox" prefix.
    for d in /proc/[0-9]*; do
        read -r name 2>/dev/null < "$d/comm" || continue
        [ "$name" = macbox ] && pid="$pid ${d#/proc/}"
    done
    set -- $pid
    if [ $# -ne 1 ]; then
        echo "clock-probe: found $# MacBox processes ($*), name one PID" >&2
        exit 1
    fi
    pid=$1
fi
case "$pid" in ''|*[!0-9]*) usage ;; esac
if ! kill -0 "$pid" 2>/dev/null; then
    echo "clock-probe: cannot signal PID $pid (not running, or not yours)" >&2
    exit 1
fi
# SIGUSR2 ends a program that does not catch it: signal nothing but MacBox.
name=
read -r name 2>/dev/null < "/proc/$pid/comm" || :
if [ "$name" != macbox ]; then
    echo "clock-probe: PID $pid is ${name:-unknown}, not macbox; nothing was sent" >&2
    exit 1
fi

arg() {
    tr '\0' '\n' < "/proc/$pid/cmdline" 2>/dev/null |
        awk -v key="$1" 'want { print; exit } $0 == key { want = 1 }'
}
if [ -z "$log" ]; then
    instance=$(arg --instance)
    conf=$(arg --config)
    case "$instance" in
        app*)
            # macbox-app: instance appUID-APP-N, log macbox-app-USER-APP-N.
            # A snapshot clone is only "appUID"; its full name is in
            # MACBOX_RUN, which root can read.
            id=$instance
            run=$(tr '\0' '\n' < "/proc/$pid/environ" 2>/dev/null | sed -n 's/^MACBOX_RUN=//p')
            case "$run" in app*-*) id=$run ;; esac
            user=$(arg --user)
            rest=${id#app*-}
            if [ "$rest" = "$id" ] || [ -z "$user" ]; then
                echo "clock-probe: cannot tell the log of app Mac \"$id\" from its arguments;" >&2
                echo "  give it with -l /var/log/macbox-app-USER-APP-N.log" >&2
                exit 1
            fi
            log=/var/log/macbox-app-$user-$rest.log ;;
        '')
            # macbox-run passes no --instance; its prefs file carries the name
            case "$conf" in
                /etc/macbox/instances/*) log=/var/log/macbox-${conf##*/}.log ;;
                *) log=/var/log/macbox.log ;;
            esac ;;
        *) log=/var/log/macbox-$instance.log ;;
    esac
fi
if [ ! -r "$log" ]; then
    echo "clock-probe: cannot read $log (logs are 0640 root:admin)." >&2
    echo "  Run as root or a member of admin, or give the MacBox log with -l" >&2
    exit 1
fi
full() {
    grep -q '^macbox-logcap: .* the rest is dropped' "$log" || return 1
    echo "clock-probe: $log is full (the macbox-logcap limit), so samples are dropped." >&2
    echo "  Restart this MacBox to sample it" >&2
}
if full; then exit 1; fi

# /proc/uptime follows CLOCK_BOOTTIME in 10 ms steps. Reading it with the
# shell's own "read" brackets each signal without starting a process.
up() { read -r up_now up_rest < /proc/uptime; }
timer() { awk '$NF == "timer" { n += $2 } END { print n + 0 }' /proc/interrupts; }
# A sample reaches the log in pieces. Its header comes first, and the
# register lines come after everything this probe reads.
samples() { grep -c '^macbox: sample pc ' "$log"; }
ends() { grep -c '^  d7 [0-9a-f]*  *a7 [0-9a-f]*$' "$log"; }
# CPU time of the whole MacBox, of its first thread, which runs the Mac,
# and of the machine
cpu() {
    read -r cpu_proc < "/proc/$pid/stat" || cpu_proc=
    read -r cpu_thread < "/proc/$pid/task/$pid/stat" || cpu_thread=
    read -r cpu_all < /proc/stat || cpu_all=
} 2>/dev/null

before=$(samples)
before_ends=$(ends)
ncpu=$(grep -c '^cpu[0-9]' /proc/stat)
irq0=$(timer)
up; a0=$up_now
kill -USR2 "$pid" || exit 1
up; a1=$up_now
cpu; P0=$cpu_proc T0=$cpu_thread C0=$cpu_all
sleep "$seconds"
# Nothing marks a sample as this probe's own, so count them: one by now,
# two at the end. mbwatch, mbload and the test tools send SIGUSR2 too.
mid=$(( $(samples) - before ))
if [ $mid -gt 1 ]; then
    echo "clock-probe: $mid samples in $log where this probe asked for 1: another tool sampled this MacBox. Repeat" >&2
    exit 1
fi
cpu; P1=$cpu_proc T1=$cpu_thread C1=$cpu_all
up; b0=$up_now
if ! kill -USR2 "$pid" 2>/dev/null; then
    echo "clock-probe: PID $pid went away during the measurement" >&2
    exit 1
fi
up; b1=$up_now
irq1=$(timer)
export P0 T0 C0 P1 T1 C1

# The log passes through a pipe and a busy Mac may take the signal late.
tries=0
while new=$(( $(samples) - before )); [ $new -lt 2 ] || [ $(( $(ends) - before_ends )) -lt 2 ]; do
    tries=$((tries + 1))
    if [ $tries -gt "$wait" ]; then
        if full; then exit 1; fi
        if [ $new -ge 2 ]; then
            echo "clock-probe: the samples in $log are still incomplete after $wait s; repeat" >&2
            exit 1
        fi
        echo "clock-probe: fewer than two new samples in $log after $wait s" >&2
        echo "  (is this the right log, and was it started with stderr logged?)" >&2
        exit 1
    fi
    sleep 1
done

awk -v skip="$before" -v a0="$a0" -v a1="$a1" -v b0="$b0" -v b1="$b1" \
    -v irq="$((irq1 - irq0))" -v pid="$pid" -v ncpu="$ncpu" '
function field(line, key,    i, n, w) {
    n = split(line, w, " ")
    for (i = 1; i < n; i++) if (w[i] == key) return w[i + 1]
    return ""
}
function hex(s,    i, v) {
    v = 0; s = tolower(s)
    for (i = 1; i <= length(s); i++) v = v * 16 + index("0123456789abcdef", substr(s, i, 1)) - 1
    return v
}
# utime + stime of a /proc/PID/stat line, in clock ticks
function cputime(line,    w) {
    sub(/^.*\) /, "", line); split(line, w, " ")
    return w[12] + w[13]
}
function machine(line, part,    i, n, w, all) {
    n = split(line, w, " ")
    for (i = 2; i <= 9 && i <= n; i++) all += w[i]
    return part == "idle" ? w[5] + w[6] : all
}
/^macbox: sample pc / {
    grab = 0
    if (++seen > skip && got < 2) { got++; ticks[got] = field($0, "ticks"); grab = got }
    next
}
!grab { next }
/tick thread: heartbeat / {
    beat[grab] = field($0, "heartbeat"); glitch[grab] = field($0, "glitches")
    kicks[grab] = field($0, "kicks"); next
}
/elapsed ticks / { mode[grab] = $3; sub(/,$/, "", mode[grab]); extra[grab] = $NF; next }
/idle batches / { periods[grab] = $5; sub(/,$/, "", periods[grab]); next }
/^  host clocks: / {
    mono[grab] = field($0, "monotonic"); real[grab] = field($0, "realtime")
    usec[grab] = field($0, "microseconds"); next
}
/^  guest clock traps: / {
    trap[grab] = field($0, "microseconds"); ours[grab] = field($0, "macbox")
    calls[grab] = field($0, "calls"); last[grab] = field($0, "last")
    tm[grab] = field($0, "instime") " " field($0, "rmvtime") " " field($0, "primetime")
    rom[grab] = field($0, "rom"); romsize[grab] = $NF; next
}
/^  kernel personality/ { pers[grab] = /\(flags / ? field($0, "(flags") : "off"; sub(/\):$/, "", pers[grab]); next }
/^  d7 [0-9a-f]+ +a7 [0-9a-f]+$/ { done[grab] = 1; grab = 0 }
function wrap(d) { return d < 0 ? d + 4294967296 : d }
function show(label, count, nominal,    rate) {
    rate = count / dt
    printf "%-22s %8d  %8.2f per second  %6.1f%% of nominal %s\n", label, count, rate, rate * 100 / nominal, nominal
}
function fail(text) { print "clock-probe: " text > "/dev/stderr"; failed = 1; exit 1 }
END {
    if (failed) exit 1
    if (seen - skip != 2)
        fail((seen - skip) " new samples in the log where this probe asked for 2: another tool sampled this MacBox. Repeat")
    if (!done[1] || !done[2] || ticks[1] == "" || ticks[2] == "" || beat[1] == "" || beat[2] == "")
        fail("a sample is incomplete in the log; repeat")
    # Each signal landed between its two uptime reads.
    dt = ((b0 + b1) - (a0 + a1)) / 2
    slack = ((a1 - a0) + (b1 - b0)) / 2
    if (dt <= 0) fail("no elapsed time")
    clocks = mono[1] != "" && mono[2] != ""
    if (clocks) {
        m = (mono[2] - mono[1]) / 1000
        d = m - dt; if (d < 0) d = -d
        if (d > slack + 1 + dt / 100)
            fail(sprintf("the samples are %.2f s apart by MacBox and %.2f s by this probe: they are not the two it asked for. Repeat", m, dt))
    }
    dticks = wrap(ticks[2] - ticks[1])
    printf "MacBox %s: %.2f s of Linux uptime between signals (bracket +-%.2f s)\n", pid, dt, slack
    if (clocks && m > 0) {
        # A busy Mac takes a signal late. Its own monotonic reading, which
        # is Linux time too, says when each sample was really taken.
        printf "  %.3f s between the samples by MacBox'"'"'s monotonic clock; the rates below use this\n", m
        dt = m
    }
    show("Mac Ticks", dticks, 60.15)
    show("tick thread heartbeat", wrap(beat[2] - beat[1]), 60.15)
    # The kernel ticks at 60 Hz (config/kernel.fragment, both profiles),
    # or 100 Hz when built with M68K_HZ=100; the rate itself tells which.
    if (irq > 0) show("kernel timer interrupts", irq, irq / dt < 80 ? 60 : 100)
    else print "no \"timer\" row in /proc/interrupts; kernel timer rate not checked"
    printf "elapsed ticks %s; periods credited without their own interrupt %d", mode[2], wrap(extra[2] - extra[1])
    if (periods[1] != "" && periods[2] != "") printf "; idle-grouped periods %d", wrap(periods[2] - periods[1])
    printf "\ntick thread glitches %d, watchdog kicks %d\n", glitch[2] - glitch[1], kicks[2] - kicks[1]

    # CPU share. A pass timed inside the Mac is charged for all of the
    # interval, whoever ran.
    percpu = (machine(ENVIRON["C1"], "all") - machine(ENVIRON["C0"], "all")) / (ncpu > 0 ? ncpu : 1)
    if (percpu > 0 && ENVIRON["T0"] != "" && ENVIRON["T1"] != "") {
        thread = (cputime(ENVIRON["T1"]) - cputime(ENVIRON["T0"])) * 100 / percpu
        whole = (cputime(ENVIRON["P1"]) - cputime(ENVIRON["P0"])) * 100 / percpu
        idle = (machine(ENVIRON["C1"], "idle") - machine(ENVIRON["C0"], "idle")) * 100 / percpu
        other = ncpu * 100 - idle - whole; if (other < 0) other = 0
        printf "CPU between samples: Mac thread %.1f%%, the rest of this MacBox %.1f%%, everything else %.1f%%, idle %.1f%%",
            thread, whole - thread, other, idle
        if (ncpu > 1) printf " (of one CPU; %d CPUs)", ncpu
        printf "\n"
        if (thread < 90)
            printf "  The Mac thread ran for %.0f%% of the interval. A pass timed inside the Mac over it would read about %.2f times its CPU time. That is expected of an idle Mac and wrong for a benchmark.\n",
                thread, thread > 0 ? 100 / thread : 0
        else
            print "  The Mac thread had the CPU nearly to itself."
    } else
        print "CPU share of the Mac thread not readable from /proc; not checked"

    if (pers[2] == "off")
        print "kernel personality off: every A-line trap and EmulOp takes a signal"
    else if (pers[2] != "") {
        f = hex(pers[2])
        printf "kernel fast paths (flags %s): A-line assembly %s, EmulOp without a signal %s\n", pers[2],
            int(f / 16) % 2 ? "on" : "OFF", int(f / 32) % 2 ? "on" : "OFF"
    }

    if (clocks) {
        rt = (real[2] - real[1]) / 1000
        printf "host clocks inside MacBox: monotonic %.3f s, realtime %.3f s\n", m, rt
        d = rt - m; if (d < 0) d = -d
        if (d > 0.05 + m / 50) {
            stepped = 1
            printf "  The realtime clock moved %.3f s against monotonic (date stepped or slewed). Time Manager and Microseconds use it.\n", rt - m
        }
    } else
        print "this MacBox does not log its host clocks; Time Manager base not checked"
    if (trap[2] != "") {
        n = wrap(calls[2] - calls[1])
        replaced = trap[2] != ours[2]
        if (replaced)
            printf "guest _Microseconds trap: REPLACED (the trap table holds %s, MacBox installed %s)\n", trap[2], ours[2]
        else
            printf "guest _Microseconds trap: MacBox'"'"'s routine at %s\n", trap[2]
        printf "  calls through MacBox'"'"'s routine: %d", n
        if (n > 0) printf ", %.1f per second, one every %.3f ms\n", n / dt, dt * 1000 / n
        else print " (nothing in the Mac read Microseconds through it in this interval)"
        if (n > 0 && (last[2] - usec[2] > 0 || last[2] - usec[1] < 0)) {
            odd = 1
            printf "  The last value returned to the guest (%s) lies outside the interval (%s to %s).\n", last[2], usec[1], usec[2]
        }
        split(tm[2], w, " "); split("InsTime RmvTime PrimeTime", names, " "); out = ""
        base = hex(rom[2]); size = hex(romsize[2])
        for (i = 1; i <= 3; i++) if (hex(w[i]) < base || hex(w[i]) >= base + size) out = out " " names[i]
        if (out == "") print "  Time Manager traps InsTime, RmvTime and PrimeTime point into the ROM."
        else print "  Time Manager traps patched outside the ROM:" out
    } else
        print "guest _Microseconds trap: NOT CHECKED (this MacBox does not log its clock traps)"

    r = dticks / dt / 60.15
    if (r > 1.05) print "VERDICT: guest Ticks run FAST against Linux time"
    else if (r < 0.95) print "VERDICT: guest Ticks run SLOW against Linux time"
    else if (replaced || odd) print "VERDICT: withheld. Guest Ticks agree with Linux time within 5%, but the guest does not get MacBox'"'"'s Microseconds as logged."
    else if (stepped) print "VERDICT: withheld. Guest Ticks agree with Linux time within 5%, but the realtime clock did not."
    else print "VERDICT: guest Ticks agree with Linux time within 5%"
    print "  The verdict covers Ticks. It does not show that time read inside a pass is the Mac'"'"'s own CPU time: see the CPU line."
}' "$log"
