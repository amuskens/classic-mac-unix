#!/bin/sh
# clock-probe.sh: compare a running MacBox's guest clock with the Linux
# clock (docs/quadra-speed.md). POSIX sh and awk only, for BusyBox.
#
#   clock-probe.sh [-n SECONDS] [-l LOG] [PID]
#
# Sends the documented SIGUSR2 to the MacBox twice, SECONDS apart (default
# 60), and reads the two counter samples back from its log. It reports
# Mac Ticks (low memory 0x16A) and the tick thread's heartbeat per host
# second, against the nominal 60.15, and the kernel's own timer interrupt
# rate. It does not read the framebuffer or inject input. Each sample
# costs the Mac a few milliseconds of log writing.
#
# Run it as the user who owns the MacBox (or root). Without PID it takes
# the only MacBox running. The log defaults to
# /var/log/macbox-INSTANCE.log from the process's --instance argument.
#
# Exit status: 0 measured, 1 could not measure, 2 usage.
export PATH=/usr/sbin:/usr/bin:/sbin:/bin LC_ALL=C

seconds=60
log=
usage() { echo "usage: clock-probe.sh [-n SECONDS] [-l LOG] [PID]" >&2; exit 2; }
while [ $# -gt 0 ]; do
    case "$1" in
        -n) [ $# -ge 2 ] || usage; seconds=$2; shift 2 ;;
        -l) [ $# -ge 2 ] || usage; log=$2; shift 2 ;;
        -*) usage ;;
        *) break ;;
    esac
done
case "$seconds" in ''|0*|*[!0-9]*) usage ;; esac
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

if [ -z "$log" ]; then
    instance=$(tr '\0' '\n' < "/proc/$pid/cmdline" 2>/dev/null |
        awk 'want { print; exit } $0 == "--instance" { want = 1 }')
    if [ -n "$instance" ]; then log=/var/log/macbox-$instance.log
    else log=/var/log/macbox.log
    fi
fi
if [ ! -r "$log" ]; then
    echo "clock-probe: cannot read $log, give the MacBox log with -l" >&2
    exit 1
fi

# /proc/uptime follows CLOCK_BOOTTIME in 10 ms steps. Reading it with the
# shell's own "read" brackets each signal without starting a process.
up() { read -r up_now up_rest < /proc/uptime; }
timer() { awk '$NF == "timer" { n += $2 } END { print n + 0 }' /proc/interrupts; }
samples() { grep -c '^macbox: sample pc ' "$log"; }

before=$(samples)
irq0=$(timer)
up; a0=$up_now
kill -USR2 "$pid" || exit 1
up; a1=$up_now
sleep "$seconds"
up; b0=$up_now
if ! kill -USR2 "$pid" 2>/dev/null; then
    echo "clock-probe: PID $pid went away during the measurement" >&2
    exit 1
fi
up; b1=$up_now
irq1=$(timer)

# The log passes through a pipe and a busy Mac may take the signal late.
tries=0
while [ $(( $(samples) - before )) -lt 2 ]; do
    tries=$((tries + 1))
    if [ $tries -gt 20 ]; then
        echo "clock-probe: fewer than two new samples in $log after 20 s" >&2
        echo "  (is this the right log, and was it started with stderr logged?)" >&2
        exit 1
    fi
    sleep 1
done

awk -v skip="$before" -v a0="$a0" -v a1="$a1" -v b0="$b0" -v b1="$b1" \
    -v irq="$((irq1 - irq0))" -v pid="$pid" '
function field(line, key,    i, n, w) {
    n = split(line, w, " ")
    for (i = 1; i < n; i++) if (w[i] == key) return w[i + 1]
    return ""
}
/^macbox: sample pc / {
    if (++seen > skip && got < 2) { got++; ticks[got] = field($0, "ticks"); grab = got }
    next
}
grab && /tick thread: heartbeat / {
    beat[grab] = field($0, "heartbeat"); glitch[grab] = field($0, "glitches")
    kicks[grab] = field($0, "kicks"); next
}
grab && /elapsed ticks / { mode[grab] = $3; sub(/,$/, "", mode[grab]); extra[grab] = $NF; next }
grab && /idle batches / { periods[grab] = $5; sub(/,$/, "", periods[grab]); next }
grab && /^  host clocks: / {
    mono[grab] = field($0, "monotonic"); real[grab] = field($0, "realtime")
    usec[grab] = field($0, "microseconds"); next
}
function wrap(d) { return d < 0 ? d + 4294967296 : d }
function show(label, count, nominal,    rate) {
    rate = count / dt
    printf "%-22s %8d  %8.2f per second  %6.1f%% of nominal %s\n", label, count, rate, rate * 100 / nominal, nominal
}
END {
    if (got < 2 || ticks[1] == "" || ticks[2] == "" || beat[1] == "" || beat[2] == "") {
        print "clock-probe: could not parse two samples" > "/dev/stderr"; exit 1
    }
    # Each signal landed between its two uptime reads.
    dt = ((b0 + b1) - (a0 + a1)) / 2
    slack = ((a1 - a0) + (b1 - b0)) / 2
    if (dt <= 0) { print "clock-probe: no elapsed time" > "/dev/stderr"; exit 1 }
    printf "MacBox %s: %.2f s of Linux uptime between samples (bracket +-%.2f s)\n", pid, dt, slack
    show("Mac Ticks", wrap(ticks[2] - ticks[1]), 60.15)
    show("tick thread heartbeat", wrap(beat[2] - beat[1]), 60.15)
    if (irq > 0) show("kernel timer interrupts", irq, 100)
    else print "no \"timer\" row in /proc/interrupts; kernel timer rate not checked"
    printf "elapsed ticks %s; periods credited without their own interrupt %d; idle-grouped periods %d\n",
        mode[2], wrap(extra[2] - extra[1]), wrap(periods[2] - periods[1])
    printf "tick thread glitches %d, watchdog kicks %d\n", glitch[2] - glitch[1], kicks[2] - kicks[1]
    if (mono[1] != "" && mono[2] != "") {
        m = (mono[2] - mono[1]) / 1000
        printf "inside MacBox: monotonic %.3f s, realtime (Time Manager) %.3f s, Microseconds %.3f s\n",
            m, (real[2] - real[1]) / 1000, (usec[2] - usec[1]) / 1e6
        if (m > 0) printf "Mac Ticks against MacBox monotonic: %.2f per second\n", wrap(ticks[2] - ticks[1]) / m
    } else
        print "this MacBox does not log its host clocks; Time Manager base not checked"
    r = wrap(ticks[2] - ticks[1]) / dt / 60.15
    if (r > 1.05) print "VERDICT: guest Ticks run FAST against Linux time"
    else if (r < 0.95) print "VERDICT: guest Ticks run SLOW against Linux time"
    else print "VERDICT: guest Ticks agree with Linux time within 5%"
}' "$log"
