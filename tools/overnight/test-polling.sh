#!/bin/bash
# Host test of the waiting loops of copland-overnight and of macbox-mem.sh's
# index_resume_after under BusyBox 1.38 ash (the image's shell): they wait
# without forking, follow a log as grep -c did, and keep their timeouts.
#   tools/overnight/test-polling.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/usr/sbin/copland-overnight:/overnight:ro" \
    -v "$PWD/rootfs/usr/share/copland/macbox-mem.sh:/macbox-mem.sh:ro" busybox:1.38 sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
# A function of the harness, as it is written there: NAME() { to the first
# line that is only "}" (or the one line of a one-line function)
fn() { awk -v n="$1() {" '!p && index($0, n) == 1 { print; if (/}$/) exit; p = 1; next } p { print } p && /^}$/ { exit }' /overnight; }
mkdir -p /t /run/copland /run/macbox
for f in up upi uptime_now ucs nap_open nap follow_log wait_log app_running port22; do fn $f; done > /t/fns.sh
. /t/fns.sh
ms() { read -r u _ < /proc/uptime; c=${u#*.}; echo $(( ${u%.*} * 1000 + ${c#0} * 10 )); }
check "all functions found" 'for f in up upi uptime_now ucs nap_open nap follow_log wait_log app_running port22; do grep -q "^$f() {" /t/fns.sh || exit 1; done'

# --- time
a=$(cut -d. -f1 /proc/uptime); b=$(upi)
check "upi is whole seconds" '[ $((b - a)) -ge 0 ] && [ $((b - a)) -le 1 ]'
check "up has two decimals" 'up | grep -q -E "^[0-9]+\.[0-9][0-9]$"'
a=$(awk '{ split($1, a, "."); print a[1] * 100 + substr(a[2] "00", 1, 2) }' /proc/uptime); b=$(ucs)
check "ucs as the awk version did" '[ $((b - a)) -ge 0 ] && [ $((b - a)) -le 20 ]'
check "ucs: no octal trouble" '_u=12.08; _c=${_u#*.}; [ $(( ${_u%.*} * 100 + ${_c#0} )) = 1208 ]'

# --- nap: no fork, its length, a signal ends it
sleep() { echo x >> /t/sleeps; command sleep "$@"; }
nap_open /run/copland/test.nap
check "nap_open opened the FIFO and removed it" '[ -n "$nap_fd" ] && [ ! -e /run/copland/test.nap ]'
rm -f /t/sleeps
t0=$(ms); PATH=/nonexistent nap 2; t1=$(ms)
check "nap 2 waits 2 s ($((t1 - t0)) ms)" '[ $((t1 - t0)) -ge 1950 ] && [ $((t1 - t0)) -le 2500 ]'
check "nap ran no sleep" '[ ! -e /t/sleeps ] && [ -n "$nap_fd" ]'
( trap 'echo trapped > /t/term; exit 0' TERM; PATH=/nonexistent nap 30 ) & p=$!
command sleep 1; t0=$(ms); kill -TERM $p; wait $p; t1=$(ms)
check "TERM ends a nap at once ($((t1 - t0)) ms)" '[ "$(cat /t/term)" = trapped ] && [ $((t1 - t0)) -lt 1000 ]'
( exec 8<&-; nap 1; [ -z "$nap_fd" ] ) 2>/dev/null; st=$?
check "without fd 8, nap sleeps instead" '[ $st = 0 ] && [ "$(wc -l < /t/sleeps)" = 1 ]'
unset -f sleep

# --- follow_log against grep -c -E, on a real-looking log
L=/t/app.log
cat > $L <<'LOG'
macbox-app: app501-SimpleText-1: SimpleText for mac at uptime 446.91
macbox: startup application "SimpleText" (instead of the Finder)
macbox: startup application SimpleText running (12.0 s after start)
	macbox: restore: first idle point 20.123 s after start, front app "SimpleText"
macbox: snapshot taken 30.000 s after start (save 1.00 s), registers at 0
macbox: restore: first idle point 40.0 s after start
macbox-app: app501-SimpleText-1: ended after 99.5 s
LOG
poll=1
eq() { # count regex glob...: follow_log with no time left agrees with grep -c
    n=$1 re=$2; shift 2
    k=$(grep -c -E "$re" $L); [ "$k" -ge "$n" ] && g=0 || g=1
    PATH=/nonexistent follow_log $L 0 "$n" "$@" && f=0 || f=1
    [ $g = $f ]
}
for n in 1 2 3 4 5; do
    check "count $n: snapshot|first idle|ended" "eq $n 'snapshot taken|restore: first idle|ended after' 'snapshot taken' 'restore: first idle' 'ended after'"
    check "count $n: first idle|startup .* running" "eq $n 'restore: first idle|startup application .* running' 'restore: first idle' 'startup application * running'"
    check "count $n: first idle" "eq $n 'restore: first idle' 'restore: first idle'"
done
check "fd 7 is closed afterwards" '! [ -e /proc/self/fd/7 ]'

# a log that grows, with a line written in two parts
rm -f $L
( command sleep 1; echo "macbox: booting" > $L; command sleep 1; printf 'macbox: restore: fir' >> $L
  command sleep 2; printf 'st idle point\n' >> $L ) &
applog=$L
t0=$(ms); PATH=/nonexistent wait_log 10 1 'restore: first idle'; st=$?; t1=$(ms); wait
check "a log made later and a line in two parts ($((t1 - t0)) ms)" '[ $st = 0 ] && [ $((t1 - t0)) -ge 3500 ] && [ $((t1 - t0)) -le 6500 ]'
echo "macbox: restore: fir" > $L
PATH=/nonexistent follow_log $L 0 1 'restore: first idle'; st=$?
check "a line with only part of the pattern is no match" '[ $st = 1 ]'

# a log made again under the same name counts from its start
echo "macbox: snapshot taken" > $L
( command sleep 2; rm -f $L; echo "macbox: snapshot taken" > $L; command sleep 2; echo "macbox: snapshot taken" >> $L ) &
t0=$(ms); PATH=/nonexistent follow_log $L 10 2 'snapshot taken'; st=$?; t1=$(ms); wait
check "a new log is read from its start ($((t1 - t0)) ms)" '[ $st = 0 ] && [ $((t1 - t0)) -ge 3500 ]'

# the timeout is elapsed time, even when passes are slow
echo nothing > $L; poll=2
t0=$(ms); PATH=/nonexistent follow_log $L 5 1 'snapshot taken'; st=$?; t1=$(ms)
check "no match: false after 5 s ($((t1 - t0)) ms)" '[ $st = 1 ] && [ $((t1 - t0)) -ge 4900 ] && [ $((t1 - t0)) -le 7500 ]'
follow_log /t/none 0 1 x; st=$?
check "no log: false" '[ $st = 1 ]'

# --- app_running, port22
app=SimpleText
check "no pid file: not running" '! PATH=/nonexistent app_running'
: > /run/macbox/app501-SimpleText-1.pid
check "a pid file: running" 'PATH=/nonexistent app_running'
: > /run/macbox/app501-SimpleTextX-1.pid; rm /run/macbox/app501-SimpleText-1.pid
check "another profile's pid file: not running" '! PATH=/nonexistent app_running'
sed 's#/proc/net/tcp#/t/tcp#g' /t/fns.sh > /t/fns2.sh; . /t/fns2.sh
printf '  sl  local_address rem_address   st tx_queue\n   0: 0100007F:0016 00000000:0000 06 0\n   1: 00000000:1F90 00000000:0000 0A 0\n' > /t/tcp
check "port 22 not listening" '! PATH=/nonexistent port22'
printf '   2: 00000000:0016 00000000:0000 0A 0\n' >> /t/tcp
check "port 22 listening" 'PATH=/nonexistent port22'
check "port22 as the awk version" 'awk "NR > 1 && \$2 ~ /:0016\$/ && \$4 == \"0A\" { f = 1 } END { exit !f }" /t/tcp'

# --- index_resume_after
. /macbox-mem.sh
index_resume() { echo "resumed $*" > /t/resumed; }
sleep() { echo x >> /t/isleeps; command sleep "$@"; }
rm -f /t/resumed /t/isleeps
M="app501-SimpleText-1: SimpleText for mac at uptime 500.00"
L=/t/mac.log
printf 'macbox-app: app501-SimpleText-1: SimpleText for mac at uptime 100.00\nmacbox: snapshot taken 1 s\n' > $L
index_resume_after 501 $L "$M" 123 456
command sleep 3
check "the last launch's lines resume nothing" '[ ! -e /t/resumed ]'
: > $L    # macbox-logcap empties it
printf 'macbox-app: %s\nmacbox: Finder idle 1x s after start\n' "$M" >> $L
command sleep 3
check "\"idle 1x s after start\" is no idle point" '[ ! -e /t/resumed ]'
printf 'macbox: Finder idle 12.345 s after start\n' >> $L
command sleep 3
check "idle after this launch's line resumes" '[ "$(cat /t/resumed 2>/dev/null)" = "resumed 501 123 456" ]'
check "and it slept with no sleep" '[ ! -e /t/isleeps ]'
check "its FIFO is gone" '! ls /run/copland/.index-nap.* 2>/dev/null'
rm -f /t/resumed
printf 'macbox-app: %s\n' "$M" > $L
index_resume_after 501 $L "$M" 789
command sleep 1; printf 'macbox-app: x: SimpleText could not start: no\n' >> $L; command sleep 3
check "could not start resumes" '[ "$(cat /t/resumed 2>/dev/null)" = "resumed 501 789" ]'
rm -f /t/resumed
index_resume_after 501 $L "$M"
command sleep 1
check "no pids: nothing to do" '[ ! -e /t/resumed ]'

echo "fails=$fails"
[ $fails = 0 ]
SH
