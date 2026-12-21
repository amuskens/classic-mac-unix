#!/bin/sh
# Test clock-probe.sh against a stand-in for MacBox. Needs Linux /proc:
#   docker run --rm -v "$PWD":/src:ro apple-linux-build sh /src/tools/appmacs/clock-probe-test.sh
# The stand-in names itself "macbox" and answers SIGUSR2 with sample lines
# in MacBox's log format, its Ticks running at RATE times the nominal
# 60.15 per second. FORMAT 0 is a MacBox from before the host clocks were
# logged, 1 logs them and its clock traps, 2 has a replaced _Microseconds
# trap. GAP is a pause in seconds between the pieces of a sample.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
probe=$here/clock-probe.sh
tmp=$(mktemp -d)
trap 'kill $fake $other 2>/dev/null || :; rm -rf "$tmp"' EXIT
fake= other=

cat > "$tmp/fake.sh" <<'EOF'
rate=$1 format=$2 gap=${3:-0}
printf macbox > /proc/$$/comm
part() {
    awk -v rate="$rate" -v format="$format" -v part="$1" '{
        t = int($1 * 60.15 * rate)
        if (part == 1) {
            printf "macbox: sample pc 000f182a (Mac) sr 0000 emulsr 2700 a7 007d737e ticks %d\n", t
            printf "  traps total: atrap 0 emulop 0 priv 1 irq 2  tick thread: heartbeat %d step 1 glitches 0 (last 0 s) kicks 1 intflags 1", int($1 * 60.15) + 9
        } else if (part == 2) {
            printf "   per second: atrap 0\n"
            printf "  elapsed ticks on, extra ticks delivered %d\n", t / 4
        } else {
            if (format) printf "  host clocks: monotonic %d ms realtime %.0f ms microseconds %.0f\n", $1 * 1000, 1.7e12 + $1 * 1000, $1 * 1e6
            if (format) printf "  guest clock traps: microseconds %s macbox 4080a1b2 calls %d last %.0f instime 4080a100 rmvtime 4080a110 primetime 4080a120 rom 40800000 size 100000\n",
                format == 2 ? "0001f3a0" : "4080a1b2", $1 * 50, $1 * 1e6 - 1000
            printf "  idle batches 3, periods %d, quiet waits 0\n", t / 8
            if (format) printf "  kernel personality (flags 37): aline 1 priv 2\n"
            printf "  recent traps (oldest first):\n   000f182a:a093\n"
            for (i = 0; i < 8; i++) printf "  d%d %08x   a%d %08x\n", i, i, i, i
            printf "  code 000f181a: 4e75 4e75\n"
        }
    }' /proc/uptime
}
sample() { part 1; sleep "$gap"; part 2; sleep "$gap"; part 3; }
case "$format" in ignore) trap '' USR2 ;; *) trap sample USR2 ;; esac
echo ready
while :; do sleep 0.1; done
EOF

fail() { echo "FAIL: $*"; exit 1; }
start() {	# log rate format [gap]
    log=$1; shift
    : > "$log"
    sh "$tmp/fake.sh" "$@" >> "$log" &
    fake=$!
    while ! grep -q ready "$log"; do sleep 0.1; done
}
stop() { kill "$fake"; wait "$fake" 2>/dev/null || :; fake=; }
run() {	# rate format expected-verdict [gap [seconds]]
    start "$tmp/log" "$1" "$2" "${4:-0}"
    out=$(sh "$probe" -n "${5:-3}" -l "$tmp/log" "$fake")
    stop
    echo "$out"
    # Without logged clocks the probe times by its own signals, and on a
    # loaded host the stand-in can answer one late: try that once more.
    if [ "$2" = 0 ] && [ -z "${again:-}" ] && ! echo "$out" | grep -q "VERDICT: $3"; then
        again=1; run "$@"; again=; return
    fi
    echo "$out" | grep -q "VERDICT: $3" || fail "rate $1 format $2: expected $3"
    echo "$out" | grep -Eq '^tick thread heartbeat .* (9[5-9]|10[0-4])\.[0-9]% of nominal' || fail "heartbeat rate"
    echo "$out" | grep -q '^CPU between samples: Mac thread [0-9.]*%' || fail "CPU share"
    if [ "$2" = 0 ]; then
        echo "$out" | grep -q 'does not log its host clocks' || fail "old log format"
        echo "$out" | grep -q '_Microseconds trap: NOT CHECKED' || fail "old log format, trap"
    else
        echo "$out" | grep -q '^host clocks inside MacBox: monotonic [2-6]\.' || fail "host clocks"
        echo "$out" | grep -Eq 'calls through .*: [1-3][0-9][0-9], ' || fail "Microseconds calls"
        echo "$out" | grep -q 'EmulOp without a signal on' || fail "personality flags"
        echo "$out" | grep -q 'InsTime, RmvTime and PrimeTime point into the ROM' || fail "Time Manager traps"
    fi
    echo "$out" | grep -q 'idle-grouped periods [0-9]\{1,3\}$' || fail "idle periods"
}
run 1 0 "guest Ticks agree"
run 1 1 "guest Ticks agree"
echo "$out" | grep -q "_Microseconds trap: MacBox's routine at 4080a1b2" || fail "trap not recognised"
run 2 1 "guest Ticks run FAST"
run 0.5 0 "guest Ticks run SLOW"
# A replaced _Microseconds trap gets no agreeing verdict
run 1 2 "withheld"
echo "$out" | grep -q "_Microseconds trap: REPLACED" || fail "replaced trap"
# A sample that reaches the log in pieces is read whole. MacBox holds a
# second SIGUSR2 back until the first sample is written; the stand-in does
# not, so the two signals stay further apart than one sample takes.
run 1 1 "guest Ticks agree" 1.5 5
run 1 0 "guest Ticks agree" 0.8

# The only "macbox" running is found without a PID
start "$tmp/log" 1 1
out=$(sh "$probe" -n 1 -l "$tmp/log") || fail "PID by name"
echo "$out" | grep -q "^MacBox $fake:" || fail "PID by name: $out"

# Another tool's sample inside the window: refused, no verdict
(sleep 1; kill -USR2 "$fake") &
if out=$(sh "$probe" -n 3 -l "$tmp/log" "$fake" 2>&1); then fail "foreign sample accepted: $out"; fi
echo "$out" | grep -q 'another tool sampled' || fail "foreign sample: $out"
echo "$out" | grep -q VERDICT && fail "verdict from a foreign sample"

# An unreadable log
if out=$(sh "$probe" -n 1 -l "$tmp/none" "$fake" 2>&1); then fail "unreadable log"; fi
echo "$out" | grep -q 'cannot read' || fail "unreadable log: $out"
stop

# The log is worked out as macbox-app and macbox-run name it
if [ -w /var/log ]; then
    for case in "--instance app1000-SimpleText-1 --user mac:macbox-app-mac-SimpleText-1" \
                "--config /etc/macbox/instances/second --user mac:macbox-second" \
                "--instance local-7:macbox-local-7"; do
        log=/var/log/${case#*:}.log
        [ ! -e "$log" ] || fail "$log exists"
        start "$log" 1 1 0 ${case%:*}
        out=$(sh "$probe" -n 1 "$fake") || { rm -f "$log"; fail "log of ${case%:*}"; }
        stop; rm -f "$log"
        echo "$out" | grep -q "VERDICT: guest Ticks agree" || fail "log of ${case%:*}: $out"
    done
fi

# A PID that is not MacBox gets no signal, and no PID at all
sleep 30 & other=$!
if out=$(sh "$probe" -n 1 -l "$tmp/log" "$other" 2>&1); then fail "signalled a stranger"; fi
echo "$out" | grep -q "is sleep, not macbox" || fail "stranger: $out"
kill -0 "$other" || fail "the stranger was killed"
kill "$other"; other=
if sh "$probe" -n 1 -l "$tmp/log" 2147483646 2>/dev/null; then fail "missing PID"; fi

# A MacBox that logs no samples: the wait ends
start "$tmp/log" 1 ignore
if out=$(sh "$probe" -n 1 -w 2 -l "$tmp/log" "$fake" 2>&1); then fail "no samples"; fi
echo "$out" | grep -q 'fewer than two new samples .* after 2 s' || fail "no samples: $out"
stop

# A log at the macbox-logcap limit: said so before any signal is sent
logcap=$here/../../rootfs/usr/sbin/macbox-logcap
mkfifo "$tmp/fifo"
sh "$logcap" "$tmp/capped" 300 < "$tmp/fifo" & other=$!
sh "$tmp/fake.sh" 1 1 > "$tmp/fifo" &
fake=$!
# (an awk that reads its input in blocks passes the lines on late)
while [ "$(cat "/proc/$fake/comm")" != macbox ]; do sleep 0.1; done
sleep 0.5
while ! grep -q 'the rest is dropped' "$tmp/capped" 2>/dev/null; do kill -USR2 "$fake"; sleep 0.3; done
if out=$(sh "$probe" -n 1 -w 2 -l "$tmp/capped" "$fake" 2>&1); then fail "full log"; fi
echo "$out" | grep -q 'is full' || fail "full log: $out"
stop; wait "$other" 2>/dev/null || :; other=
echo "clock-probe-test: PASS"
