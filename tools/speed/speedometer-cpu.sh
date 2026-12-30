#!/bin/sh
# Run Speedometer 4.02's CPU test on the Quadra through desk's RFB socket
# and print each score, read exactly by score-read.py.
#
#   speedometer-cpu.sh SOCK CTL OUTDIR TAG MODE...
#
# MODE is visible or minimised, one per run, e.g. "visible minimised
# visible". CTL is the SSH master's control socket: before Return and
# 45 s after it, one SSH exec reads the CPU accounting (no SSH, no
# screen reads during the test itself).
#
# TS=SECONDS also samples, every 0.5 s for that long from the end of
# the first snapshot, the uptime, the idle time and /proc/PID/stat of desk,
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
# PRE=S waits S seconds between the first snapshot and Return, so that
# bluescsi-wifi, polled fast by the SSH traffic, is back at its slow idle
# rate when the test starts (it takes about 20 s, bluescsi_poll.h).
#
# WIFI=stop or WIFI=watch starts tools/speed/wifi-stop.sh on the Quadra
# (installed as $WIFI_SCRIPT, default /var/tmp/wifi-stop.sh) from the
# first snapshot: it waits for the Mac thread to compute after Return,
# then pauses every bluescsi-wifi worker for WIFI_S seconds (default 40,
# at most 40, since the second snapshot comes 45 s after Return) or, with
# watch, does the same but pauses nothing. A watchdog on the Quadra
# resumes the workers in any case. Its report is copied to
# OUTDIR/TAG-N-MODE.wifi. Visible runs only: the Cmd-M of a minimised run
# would wait for the resume. See out/wake-cost/exp-wifi/PROCEDURE.md.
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
		cat /proc/uptime; head -1 /proc/stat; grep ^MacBox /proc/[0-9]*/status 2>/dev/null
		cat /proc/[0-9]*/stat 2>/dev/null
		cat /proc/$(pgrep -x macbox)/task/*/stat 2>/dev/null
		grep -E "^(switch_mm|flush_mm|page|kflush_line|kflush_page|kflush_all) " /proc/m68k_atc
		grep -E "timer|ESP|ADB" /proc/interrupts
		[ -z "$U" ] || { doas -n kill -USR2 $(pgrep -x macbox); sleep 2; }
		[ -z "$W" ] || doas -n sh "$WX" -m "$W" -s "$WS" -w "$WW" -o "$WL" -M "$(pgrep -x macbox)" || echo "wifi-stop: not started"
		[ -n "$M" ] && [ -x /tmp/tsamp ] || exit 0
		rm -f /tmp/ts.out
		nohup /tmp/tsamp $M 500 /tmp/ts.out $(pgrep -x desk) $(pgrep -x macbox) $(pgrep -x bluescsi-wifi) </dev/null >/dev/null 2>&1 &'
}
case ${WIFI:-} in
'' | stop | watch) ;;
*) echo "speedometer-cpu: WIFI must be stop or watch" >&2; exit 2 ;;
esac
if [ -n "${WIFI:-}" ]; then
	case ${WIFI_S:-40} in '' | *[!0-9]*) echo "speedometer-cpu: bad WIFI_S" >&2; exit 2 ;; esac
	[ "${WIFI_S:-40}" -le 40 ] || { echo "speedometer-cpu: WIFI_S above 40 would pause Wi-Fi past the second snapshot" >&2; exit 2; }
	for mode in "$@"; do
		[ "$mode" = visible ] || { echo "speedometer-cpu: WIFI runs are visible only" >&2; exit 2; }
	done
fi
mkdir -p "$out"
i=0
for mode in "$@"; do
	i=$((i + 1))
	f=$out/$tag-$i-$mode
	rfb click 320 176 wait 2 click 300 133 wait 1.5 key cmd-r wait 3 move 600 400
	wl=
	[ -z "${WIFI:-}" ] || wl=/var/tmp/wifi-stop/$tag-$i-$mode.log
	snap "${TS:-}" "${USR:-}" "${WIFI:-}" "$wl" >"$f.0"
	[ -z "${PRE:-}" ] || sleep "$PRE"
	if [ "$mode" = minimised ]; then
		rfb key return wait 0.3 key cmd-m wait 45
		snap "" "${USR:-}" >"$f.1"
		rfb move 320 479 wait 2 click "${DOCKX:-470}" "${DOCKY:-458}" wait 4 move 600 400 wait 1
	else
		rfb key return wait 45
		snap "" "${USR:-}" >"$f.1"
	fi
	rfb shot "$f.png"
	# tsamp writes its file when its TS seconds are up
	[ -z "${TS:-}" ] || ssh -S "$ctl" quadra "i=0; while [ ! -s /tmp/ts.out ] && [ \$i -lt $((TS / 2 + 5)) ]; do sleep 2; i=\$((i + 1)); done; cat /tmp/ts.out" >"$f.ts"
	# the job ends a few seconds before the second snapshot
	[ -z "$wl" ] || ssh -S "$ctl" quadra "i=0; while ! grep -q '^@@ END' $wl 2>/dev/null && [ \$i -lt 40 ]; do sleep 2; i=\$((i + 1)); done; cat $wl" >"$f.wifi"
	[ -z "${USR:-}" ] || ssh -S "$ctl" quadra 'doas -n sh -c "tail -n 80 \$(ls -t /var/log/macbox-box*.log | head -1)"' >"$f.usr"
	cpu=$(python3 "$here/score-read.py" "$f.png" | awk '{print $2}')
	# The test takes about 5 s of the Mac thread: fewer than 300 user
	# samples means it never ran and the shot shows the previous result.
	mac=$(cat "$f.0" "$f.1" | awk '/MacBoxSamples/ { u[n++] = $3 } END { m = 0; for (k = 0; k < n/2; k++) { d = u[k + n/2] - u[k]; if (d > m) m = d }; print m }')
	ok=ok; [ "$mac" -ge 300 ] || ok=INVALID
	arm=
	[ -z "${WIFI:-}${PRE:-}" ] || arm=" wifi=${WIFI:--} pre=${PRE:-0}"
	printf '%s %s %s %s cpu=%s mac_user=%s %s%s\n' "$(date +%H:%M:%S)" "$tag" "$i" "$mode" "$cpu" "$mac" "$ok" "$arm" | tee -a "$out/scores.txt"
done
