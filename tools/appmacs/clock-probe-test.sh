#!/bin/sh
# Test clock-probe.sh against a stand-in for MacBox. Needs Linux /proc:
#   docker run --rm -v "$PWD":/src:ro apple-linux-build sh /src/tools/appmacs/clock-probe-test.sh
# The stand-in answers SIGUSR2 with sample lines in MacBox's log format,
# its Ticks running at RATE times the nominal 60.15 per second.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
tmp=$(mktemp -d)
trap 'kill $fake 2>/dev/null || :; rm -rf "$tmp"' EXIT
fake=

cat > "$tmp/fake.sh" <<'EOF'
rate=$1 clocks=$2
sample() {
    awk -v rate="$rate" -v clocks="$clocks" '{
        t = int($1 * 60.15 * rate)
        printf "macbox: sample pc 000f182a (Mac) sr 0000 emulsr 2700 a7 007d737e ticks %d\n", t
        printf "  traps total: atrap 0 emulop 0 priv 1 irq 2  tick thread: heartbeat %d step 1 glitches 0 (last 0 s) kicks 1 intflags 1   per second: atrap 0\n", int($1 * 60.15) + 9
        printf "  elapsed ticks on, extra ticks delivered %d\n", t / 4
        if (clocks) printf "  host clocks: monotonic %d ms realtime %.0f ms microseconds %.0f\n", $1 * 1000, 1.7e12 + $1 * 1000, $1 * 1e6
        printf "  idle batches 3, periods %d, quiet waits 0\n", t / 8
    }' /proc/uptime
}
trap sample USR2
echo ready
while :; do sleep 0.1; done
EOF

run() {	# rate clocks expected-verdict
    : > "$tmp/log"
    sh "$tmp/fake.sh" "$1" "$2" >> "$tmp/log" &
    fake=$!
    while ! grep -q ready "$tmp/log"; do sleep 0.1; done
    out=$(sh "$here/clock-probe.sh" -n 3 -l "$tmp/log" "$fake")
    kill "$fake"; wait "$fake" 2>/dev/null || :
    fake=
    echo "$out"
    echo "$out" | grep -q "VERDICT: guest Ticks $3" || { echo "FAIL: rate $1: expected $3"; exit 1; }
    echo "$out" | grep -Eq '^tick thread heartbeat .* (9[5-9]|10[0-4])\.[0-9]% of nominal' ||
        { echo "FAIL: heartbeat rate"; exit 1; }
    if [ "$2" = 1 ]; then echo "$out" | grep -q '^inside MacBox: monotonic [23]\.' || { echo "FAIL: host clocks"; exit 1; }
    else echo "$out" | grep -q 'does not log its host clocks' || { echo "FAIL: old log format"; exit 1; }
    fi
}
run 1 0 agree
run 1 1 agree
run 2 1 "run FAST"
run 0.5 0 "run SLOW"
# A log without samples, and a process that is not there
if sh "$here/clock-probe.sh" -n 1 -l "$tmp/log" 2147483646 2>/dev/null; then echo "FAIL: missing PID"; exit 1; fi
echo "clock-probe-test: PASS"
