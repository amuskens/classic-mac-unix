#!/bin/sh
# Run Speedometer 4.02's CPU test on the Quadra through desk's RFB socket
# and print each score, read exactly by score-read.py.
#
#   speedometer-cpu.sh SOCK CTL OUTDIR TAG MODE...
#
# MODE is visible or minimised, one per run, e.g. "visible minimised
# visible". CTL is the SSH master's control socket: one SSH exec reads the
# CPU accounting before the run (OUTDIR/TAG-N-MODE.0) and one 45 s after
# Return (.1); there is no SSH and no screen read during the test itself.
#
# The first snapshot is taken before the clicks and Cmd-R that open the
# Performance Rating dialog, so that, as in speedometer-start.sh's warm-up
# run, the last thing before Return is an RFB connection with a few
# seconds' wait, not an SSH exec (which costs the Quadra seconds of
# processor). At 60 Hz the counted runs, with the SSH exec just before
# Return, scored about 1% below the warm-ups (0.7785 against 0.787).
# SNAP0=late takes the snapshot after Cmd-R, just before Return, as this
# script did up to December 2026, for an A/B of the two orders.
#
# So with the default order the window from .0 to .1 also holds the
# opening of the dialog (about 7 s: two clicks, Cmd-R and its drawing).
# Rates over the window (timer/s, ESP/s, switch_mm/s) and mac_user then
# include it: compare them only with runs of the same snap0= (the last
# field of the score line). OUTDIR/TAG-N-MODE.marks has the build
# machine's clock (seconds) when each snapshot's SSH exec starts and when
# Return is sent ("snap0 T", "return T", "snap1 T"); the Quadra's uptime
# at Return is about the .0 uptime plus (return - snap0), to within the
# SSH exec's start-up, if a rate over the test alone is wanted.
#
# Each snapshot reads, in this order, so that rates over the window are
# taken against the right clock:
#   /proc/uptime, the cpu line of /proc/stat, the timer, ESP and ADB lines
#   of /proc/interrupts, the counters of /proc/m68k_atc, the MacBox lines
#   of each macbox's /proc/PID/status ("/proc/PID/status:MacBox...") and
#   the stat of each macbox thread ("/proc/PID/task/TID/stat:TID (...)"),
#   then "snap-fast <uptime>", the slow part (/proc/PID/stat of every
#   process, which takes over a second on the Quadra), and
#   "snap-walk <uptime>".
# Before 30 December 2026 the interrupts and the ATC counters came after
# the walk, so a rate taken against the first line's uptime was off by the
# difference between the two snapshots' walks (a few percent).
#
# TS=SECONDS also samples, every 0.5 s for that long from the end of
# the first snapshot (about 7 s before Return, or just before it with
# SNAP0=late), the uptime, the idle time and /proc/PID/stat of desk,
# macbox and bluescsi-wifi, into OUTDIR/TAG-N-MODE.ts. It needs
# /tmp/tsamp on the Quadra (tsamp.c, built static for m68k), which costs
# about 1% at that rate. Not a shell loop: busybox reads /proc a byte at a
# time, and another SSH exec just before the test spoils the run.
#
# USR=1 sends SIGUSR2 to macbox in each snapshot, before Return and after
# the test, so both fall outside the timed part; macbox writes its trap
# counters to its log at each, and the run copies the end of that log to
# OUTDIR/TAG-N-MODE.usr. The difference is what the test cost. (A signal
# during the test spoils it: the dump runs through a pipe into awk and
# took a visible run from 0.75 to 0.41.)
#
# PRE=S waits S seconds more between the first snapshot and Return. It
# does not bring bluescsi-wifi back to its slow idle polls: the RFB
# connection that sends Return is network traffic too and starts its 20 ms
# ramp again (bluescsi_poll.h).
#
# Before each run, sync on the Quadra and wait SETTLE seconds (default
# 10) before the first snapshot or opening the dialog. Launch writeback
# can otherwise dominate the CPU test. SETTLE=0 still syncs; the time
# needed to finish settling must be checked on the actual disk.
#
# HZ=N gives the kernel's tick rate for the validity check below; by
# default it is the timer interrupt's rate between the two snapshots.
#
# WIFI=stop|watch starts the watchdog-protected wifi-stop.sh from the first
# snapshot and fetches its report after the test. Wi-Fi arms are visible
# only and require SNAP0=late (the default with WIFI): arming before opening
# the dialog can mistake dialog drawing for the measured computation.
# WIFI_S defaults to 40 seconds, at most 40, before the second snapshot.
# WIFI_SCRIPT defaults to /var/tmp/wifi-stop.sh. See wifi-ab.sh.
#
# Speedometer must be at its main window with a finished result showing
# ("The tests are done!") and the Performance Rating dialog set to CPU
# only. A minimised run sends Cmd-M right after Return and restores the
# window from its Dock thumbnail at DOCKX,DOCKY (default 470,458).
set -eu
sock=$1 ctl=$2 out=$3 tag=$4; shift 4
here=$(cd "$(dirname "$0")" && pwd)
rfb() { python3 "$here/rfb.py" "$sock" "$@"; }
snap() {
	ssh -S "$ctl" quadra "M='$1'; U='${2:-}'; W='${3:-}'; WL='${4:-}'; WS='${WIFI_S:-40}'; WW='$((${PRE:-0} + 30))'; WX='${WIFI_SCRIPT:-/var/tmp/wifi-stop.sh}';" '
		pids=$(pgrep -x macbox)
		cat /proc/uptime; head -1 /proc/stat
		grep -E "timer|ESP|ADB" /proc/interrupts
		grep -E "^(switch_mm|flush_mm|page|kflush_line|kflush_page|kflush_all) " /proc/m68k_atc
		for p in $pids; do grep ^MacBox /proc/$p/status /dev/null; done 2>/dev/null
		for p in $pids; do grep "" /proc/$p/task/*/stat /dev/null; done 2>/dev/null
		echo "snap-fast $(cat /proc/uptime)"
		cat /proc/[0-9]*/stat 2>/dev/null
		echo "snap-walk $(cat /proc/uptime)"
		[ -z "$U" ] || { doas -n kill -USR2 $pids; sleep 2; }
		[ -z "$W" ] || doas -n sh "$WX" -m "$W" -s "$WS" -w "$WW" -o "$WL" -M "$pids" || echo "wifi-stop: not started"
		[ -n "$M" ] && [ -x /tmp/tsamp ] || exit 0
		rm -f /tmp/ts.out
		nohup /tmp/tsamp $M 500 /tmp/ts.out $(pgrep -x desk) $pids $(pgrep -x bluescsi-wifi) </dev/null >/dev/null 2>&1 &'
}
# valid F0 F1 CPU: did the test run between the two snapshots? It takes about
# 4.5 s of the Mac thread. Fewer than 3 s of user samples (MacBoxSamples,
# one per tick, so 3 x HZ) means it never ran and the shot shows the
# previous result. Without MacBox lines (MACBOX_PERSONALITY=nostats) it
# uses the macbox process's user time from /proc/PID/stat instead, in
# USER_HZ (100 on m68k). A missing score after a run is LOST.
# Prints "mac_user=N utime=N hz=N ok|LOST|INVALID".
valid() {
	awk -v hz="${HZ:-}" -v cpu="$3" '
		FNR == 1 { k++; if (NF == 2) up[k] = $1 }
		$1 ~ /^[0-9]+:$/ && $NF == "timer" { tm[k] = $2 }
		/MacBoxSamples:/ { s[k, n[k]++] = $3 }
		$1 ~ /^[0-9]+$/ && $2 == "(macbox)" && !((k, "u") in s) { s[k, "u"] = $14 }
		END {
			rate = hz
			if (rate == "" && up[2] > up[1] && tm[2] > tm[1])
				rate = (tm[2] - tm[1]) / (up[2] - up[1])
			if (rate == "") rate = 100
			rate = int(rate + 0.5)
			m = 0
			for (i = 0; i < n[1] && i < n[2]; i++)
				if (s[2, i] - s[1, i] > m) m = s[2, i] - s[1, i]
			ut = ((1, "u") in s && (2, "u") in s) ? s[2, "u"] - s[1, "u"] : 0
			if (n[1] && n[2]) { mac = m; ok = m >= 3 * rate }
			else { mac = "-"; ok = ut >= 300 }
			v = !ok ? "INVALID" : cpu == "" ? "LOST" : cpu ~ /^[0-9]+([.][0-9]+)?$/ ? "ok" : "INVALID"
			printf "mac_user=%s utime=%d hz=%d %s\n", mac, ut, rate, v
		}' "$1" "$2"
}
mark() { python3 -c 'import sys, time; print(sys.argv[1], "%.3f" % time.time())' "$1" >>"$f.marks"; }
opendialog() { rfb click 320 176 wait 2 click 300 133 wait 1.5 key cmd-r wait 3 move 600 400; }
case ${WIFI:-} in
''|stop|watch) ;;
*) echo "speedometer-cpu: WIFI must be stop or watch" >&2; exit 2 ;;
esac
if [ -n "${WIFI:-}" ]; then
	SNAP0=${SNAP0:-late}
	[ "$SNAP0" = late ] || { echo "speedometer-cpu: WIFI requires SNAP0=late" >&2; exit 2; }
	case ${WIFI_S:-40}:${PRE:-0} in *[!0-9:]*|:*) echo "speedometer-cpu: bad WIFI_S or PRE" >&2; exit 2 ;; esac
	[ "${WIFI_S:-40}" -ge 1 ] && [ "${WIFI_S:-40}" -le 40 ] || { echo "speedometer-cpu: WIFI_S must be 1..40" >&2; exit 2; }
	for mode in "$@"; do
		[ "$mode" = visible ] || { echo "speedometer-cpu: WIFI runs are visible only" >&2; exit 2; }
	done
fi
case ${SETTLE:-10} in
	''|*[!0-9]*) echo "speedometer-cpu: SETTLE must be a nonnegative integer" >&2; exit 2 ;;
esac
case ${SNAP0:-early} in
	early|late) ;;
	*) echo "speedometer-cpu: SNAP0 must be early or late" >&2; exit 2 ;;
esac
mkdir -p "$out"
i=0
for mode in "$@"; do
	i=$((i + 1))
	f=$out/$tag-$i-$mode
	wl=
	[ -z "${WIFI:-}" ] || wl=/var/tmp/wifi-stop/$tag-$i-$mode.log
	rm -f "$f.marks"
	ssh -S "$ctl" quadra sync
	sleep "${SETTLE:-10}"
	if [ "${SNAP0:-}" = late ]; then
		opendialog
		mark snap0; snap "${TS:-}" "${USR:-}" "${WIFI:-}" "$wl" >"$f.0"
	else
		mark snap0; snap "${TS:-}" "${USR:-}" "${WIFI:-}" "$wl" >"$f.0"
		opendialog
	fi
	[ -z "${PRE:-}" ] || sleep "$PRE"
	mark return
	if [ "$mode" = minimised ]; then
		rfb key return wait 0.3 key cmd-m wait 45
		mark snap1; snap "" "${USR:-}" >"$f.1"
		rfb move 320 479 wait 2 click "${DOCKX:-470}" "${DOCKY:-458}" wait 4 move 600 400 wait 1
	else
		rfb key return wait 45
		mark snap1; snap "" "${USR:-}" >"$f.1"
	fi
	rfb shot "$f.png"
	# tsamp writes its file when its TS seconds are up
	[ -z "${TS:-}" ] || ssh -S "$ctl" quadra "i=0; while [ ! -s /tmp/ts.out ] && [ \$i -lt $((TS / 2 + 5)) ]; do sleep 2; i=\$((i + 1)); done; cat /tmp/ts.out" >"$f.ts"
	[ -z "$wl" ] || ssh -S "$ctl" quadra "i=0; while ! grep -q '^@@ END' $wl 2>/dev/null && [ \$i -lt 40 ]; do sleep 2; i=\$((i + 1)); done; cat $wl" >"$f.wifi"
	[ -z "${USR:-}" ] || ssh -S "$ctl" quadra 'doas -n sh -c "tail -n 80 \$(ls -t /var/log/macbox-box*.log | head -1)"' >"$f.usr"
	cpu=$(python3 "$here/score-read.py" "$f.png" | awk '{print $2}')
	arm=
	[ -z "${WIFI:-}${PRE:-}" ] || arm=" wifi=${WIFI:--} pre=${PRE:-0}"
	printf '%s %s %s %s cpu=%s %s snap0=%s%s\n' "$(date +%H:%M:%S)" "$tag" "$i" "$mode" "$cpu" "$(valid "$f.0" "$f.1" "$cpu")" "${SNAP0:-early}" "$arm" | tee -a "$out/scores.txt"
done
