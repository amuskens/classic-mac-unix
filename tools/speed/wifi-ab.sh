#!/bin/sh
# wifi-ab.sh ARM...: the Wi-Fi pause A/B (and the PRE=25 harness test)
# for Speedometer 4.02's CPU test on the Quadra, one counted run per
# launch, like out/quadra/hz60-54213d3/drive1.sh.
#
#   D=DIR O=OUTDIR sh tools/speed/wifi-ab.sh S N N S S N N S S N N S
#
# Each ARM is one launch: stop the Mac, start Speedometer
# (speedometer-start.sh makes the launch warm-up run), make one counted
# visible run:
#   S  WIFI=stop: the Wi-Fi workers are paused from just after Return
#      until 40 s later (tools/speed/wifi-stop.sh on the Quadra)
#   N  WIFI=watch: the same job and reads, nothing paused (the control)
#   P  WIFI=watch PRE=25: the control, with 25 s between the first
#      snapshot and Return (critic's experiment (c), a harness test;
#      PRE_P changes the 25)
#   B  bare: no job at all, the harness of drive1.sh (checks that the
#      watch job costs nothing)
#
# D holds the SSH master's control socket q.ctl and the forwarded RFB
# socket screen.sock:
#   ssh -fN -M -S $D/q.ctl -L $D/screen.sock:/run/desk/screen quadra
# Hold the Quadra lock (tools/quadra/quadra-lock) as $LOCKNAME (default
# test/quadra-wifi-stop) before starting; each launch renews it.
# APPX/APPY place Speedometer's icon (default 312,117, as on the
# Quadra's folder window). RUN prefixes the tags, to keep sessions apart
# in one OUTDIR (tags are RUN + ARM + launch number, e.g. aS1).
# SETTLE is the wait after the sync that follows each launch's warm-up
# (default 10 s; the host tests set 0).
#
# The series stops at the first launch without a score, without a
# complete wifi-stop report, or with a worker left stopped. After every
# launch it checks on the Quadra that no bluescsi-wifi process is in
# state T, and resumes any that is. tools/speed/wifi-ab-sum.py OUTDIR
# reads the result. The procedure is out/wake-cost/exp-wifi/PROCEDURE.md.
set -u
D=${D:?D: the directory of q.ctl and screen.sock}
O=${O:?O: the output directory}
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
lockname=${LOCKNAME:-test/quadra-wifi-stop}
run=${RUN:-}
q() { ssh -S "$D/q.ctl" quadra "$@"; }
[ $# -gt 0 ] || { echo "usage: D=DIR O=OUTDIR $0 ARM... (S N P B)" >&2; exit 2; }
for arm in "$@"; do
	case $arm in S | N | P | B) ;; *) echo "wifi-ab: unknown arm $arm (S N P B)" >&2; exit 2 ;; esac
done
mkdir -p "$O"
cd "$repo" || exit 1

# The Quadra must run the same wifi-stop.sh as this checkout.
want=$(shasum -a 256 tools/speed/wifi-stop.sh | awk '{print $1}')
have=$(q 'sha256sum /var/tmp/wifi-stop.sh 2>/dev/null' | awk '{print $1}')
[ "$want" = "$have" ] || { echo "wifi-ab: /var/tmp/wifi-stop.sh on the Quadra is ${have:-missing}, this checkout's is $want: copy it first" >&2; exit 1; }
q 'doas -n true' || { echo "wifi-ab: doas -n does not work for this user" >&2; exit 1; }
q 'echo "uname: $(uname -v)"; echo "workers: $(pidof bluescsi-wifi)"; ifconfig 2>/dev/null | grep -A1 "^bswifi"' | tee -a "$O/state.txt"

# Resume and report any stopped worker. Prints "stopped:" lines.
check_wifi() {
	q 'for p in $(pidof bluescsi-wifi); do s=$(sed -n "s/^State:[[:space:]]*//p" /proc/$p/status); case $s in T*) echo "stopped: $p $s"; doas -n kill -CONT $p;; esac; done; true'
}

k=0
for arm in "$@"; do
	k=$((k + 1))
	tag=$run$arm$k
	tools/quadra/quadra-lock renew "$lockname" -l 60 >/dev/null || { echo "STOP: cannot renew the Quadra lock as $lockname"; exit 1; }
	q 'p=$(pgrep -x macbox) && { doas -n kill $p; sleep 8; }; pgrep -x macbox && echo still-running; true'
	python3 tools/speed/rfb.py "$D/screen.sock" click 400 330 wait 1 >/dev/null
	APPX=${APPX:-312} APPY=${APPY:-117} sh tools/speed/speedometer-start.sh "$D/screen.sock" "$O/launch-$tag.png" || { echo "STOP: launch $tag failed"; exit 1; }
	echo "launch warm-up $tag $(python3 tools/speed/score-read.py "$O/launch-$tag.png" | awk '{print $2}')" | tee -a "$O/warmups.txt"
	# Write back the launch's dirty data now, in every arm, and let the
	# disk settle before Cmd-R. On the Quadra that write-back costs the
	# kworker (flush-8:16) about 6 s of the 040 over the polled BlueSCSI
	# path; in run 1 the job's own sync started it during the test and
	# took a counted run from about 0.77 to 0.44. SETTLE (default 10 s)
	# is the wait after sync returns.
	q 'sync' || { echo "STOP: sync failed before $tag"; exit 1; }
	sleep "${SETTLE:-10}"
	case $arm in
	S) WIFI=stop sh tools/speed/speedometer-cpu.sh "$D/screen.sock" "$D/q.ctl" "$O" "$tag" visible | tail -1 ;;
	N) WIFI=watch sh tools/speed/speedometer-cpu.sh "$D/screen.sock" "$D/q.ctl" "$O" "$tag" visible | tail -1 ;;
	P) WIFI=watch PRE=${PRE_P:-25} sh tools/speed/speedometer-cpu.sh "$D/screen.sock" "$D/q.ctl" "$O" "$tag" visible | tail -1 ;;
	B) sh tools/speed/speedometer-cpu.sh "$D/screen.sock" "$D/q.ctl" "$O" "$tag" visible | tail -1 ;;
	esac
	left=$(check_wifi)
	[ -z "$left" ] || { echo "$tag $left" | tee -a "$O/state.txt"; echo "STOP: a worker was left stopped after $tag (resumed now)"; exit 1; }
	tail -1 "$O/scores.txt" | grep -q " $tag 1 visible cpu=[0-9]" || { echo "STOP: no score in run $tag"; exit 1; }
	f=$O/$tag-1-visible.wifi
	if [ "$arm" != B ]; then
		grep -q '^@@ END' "$f" 2>/dev/null || { echo "STOP: no complete wifi-stop report for $tag ($f)"; exit 1; }
		if grep -q '^@@ \(NO-START\|ABORT\|INTERRUPTED\|WATCHDOG\|WARNING\)' "$f"; then
			grep '^@@ \(NO-START\|ABORT\|INTERRUPTED\|WATCHDOG\|WARNING\)' "$f"
			echo "STOP: run $tag is not a clean $arm run"
			exit 1
		fi
		if [ "$arm" = S ]; then
			grep -q '^@@ paused [0-9]' "$f" || { echo "STOP: run $tag paused nothing"; exit 1; }
		fi
		# The test gives the Mac thread 4-5 s of processor in the window.
		cs=$(sed -n 's/^@@ Mac thread CPU time .*(\([0-9]*\) hundredths)$/\1/p' "$f")
		[ "${cs:-0}" -ge 250 ] || echo "WARNING: run $tag: only ${cs:-?} hundredths of Mac CPU in the window; did the job fire before Return? (wifi-ab-sum.py leaves it out)"
	fi
done
echo "wifi-ab: $k launches done; python3 tools/speed/wifi-ab-sum.py $O"
