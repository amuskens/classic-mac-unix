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
# Each run prints "TIME TAG N MODE cpu=SCORE mac_user=N utime=N hz=N
# VERDICT" and appends it to OUTDIR/scores.txt. VERDICT is INVALID when
# the Mac thread had fewer than 3 s of user samples between the snapshots
# (the test never ran: the shot shows the previous result or another
# application), LOST when it ran but score-read.py found no score in the
# shot (the window is gone, as in the opcode 2f08 losses of December 2026,
# or a minimised run's Dock click missed), and ok otherwise. The samples
# (MacBoxSamples) come one a kernel tick, so 3 s is 3 x HZ: HZ=N gives
# the kernel's tick rate, by default it is the timer interrupt's rate
# between the two snapshots (60 or 100). A test takes 4 to 4.8 s of the
# Mac thread (244-275 samples at 60 Hz, 446-477 at 100 Hz). Up to
# December 2026 the check was 300 samples, right only at 100 Hz, and it
# did not look at the score: at 60 Hz every real run read INVALID and a
# lost window (1178 samples, the Mac kept running) read ok.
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
	ssh -S "$ctl" quadra "M='$1'; U='${2:-}';" '
		cat /proc/uptime; head -1 /proc/stat; grep ^MacBox /proc/[0-9]*/status 2>/dev/null
		cat /proc/[0-9]*/stat 2>/dev/null
		cat /proc/$(pgrep -x macbox)/task/*/stat 2>/dev/null
		grep -E "^(switch_mm|flush_mm|page|kflush_line|kflush_page|kflush_all) " /proc/m68k_atc
		grep -E "timer|ESP|ADB" /proc/interrupts
		[ -z "$U" ] || { doas -n kill -USR2 $(pgrep -x macbox); sleep 2; }
		[ -n "$M" ] && [ -x /tmp/tsamp ] || exit 0
		rm -f /tmp/ts.out
		nohup /tmp/tsamp $M 500 /tmp/ts.out $(pgrep -x desk) $(pgrep -x macbox) $(pgrep -x bluescsi-wifi) </dev/null >/dev/null 2>&1 &'
}
# valid F0 F1 CPU: the verdict above, as "mac_user=N utime=N hz=N
# ok|LOST|INVALID". Without MacBox lines (MACBOX_PERSONALITY=nostats)
# mac_user is "-" and it uses the macbox process's user time from
# /proc/PID/stat instead, in USER_HZ (100 on m68k at any HZ).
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
			if (n[1] && n[2]) { mac = m; ran = m >= 3 * rate }
			else { mac = "-"; ran = ut >= 300 }
			v = !ran ? "INVALID" : cpu == "" ? "LOST" : "ok"
			printf "mac_user=%s utime=%d hz=%d %s\n", mac, ut, rate, v
		}' "$1" "$2"
}
mkdir -p "$out"
i=0
for mode in "$@"; do
	i=$((i + 1))
	f=$out/$tag-$i-$mode
	rfb click 320 176 wait 2 click 300 133 wait 1.5 key cmd-r wait 3 move 600 400
	snap "${TS:-}" "${USR:-}" >"$f.0"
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
	[ -z "${USR:-}" ] || ssh -S "$ctl" quadra 'doas -n sh -c "tail -n 80 \$(ls -t /var/log/macbox-box*.log | head -1)"' >"$f.usr"
	cpu=$(python3 "$here/score-read.py" "$f.png" | awk '{print $2}')
	printf '%s %s %s %s cpu=%s %s\n' "$(date +%H:%M:%S)" "$tag" "$i" "$mode" "$cpu" "$(valid "$f.0" "$f.1" "$cpu")" | tee -a "$out/scores.txt"
done
