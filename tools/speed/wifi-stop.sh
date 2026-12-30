#!/bin/sh
# wifi-stop.sh: pause the BlueSCSI Wi-Fi workers while a Mac benchmark
# computes, and resume them whatever happens.
#
# Run on the Mac (the Quadra), as root, just before the benchmark's
# Return arrives:
#
#   doas -n sh wifi-stop.sh [-m stop|watch] [-s STOP] [-w WAIT] [-g GRACE]
#                           [-p POLL_MS] [-u UNITS] [-o LOG] [-M PID] [-F]
#     -m stop   SIGSTOP every bluescsi-wifi process as soon as the Mac
#               thread starts computing, SIGCONT them STOP seconds later
#     -m watch  the same job, timing and reads, but pause nothing (the
#               control arm of an A/B). Default.
#     -s STOP   seconds the workers stay paused (default 40, at most 120)
#     -w WAIT   give up, pausing nothing, if the Mac thread has not
#               started computing WAIT seconds after the start (default 30)
#     -g GRACE  the watchdog resumes the workers WAIT+STOP+GRACE seconds
#               after the start at the latest (default 20)
#     -p POLL   milliseconds between two reads of the Mac thread's CPU
#               time (default 100)
#     -u UNITS  the Mac thread counts as computing once its processor
#               time (utime + stime) grows by UNITS (USER_HZ hundredths,
#               so 5 = 50 ms) between two reads (default 5)
#     -o LOG    the report (default /var/tmp/wifi-stop/wifi-stop.log). It
#               ends with "@@ END". Not in a tmpfs (docs/known-issues.md).
#     -M PID    the macbox process (default: the only one, by pgrep -x:
#               as root BusyBox pidof also matches macbox-ns and
#               macbox-init, which are the same executable). Its
#               main thread runs the Mac.
#     -F        stay in the foreground (tests)
#
# Why: bluescsi-wifi polls its adapters with whole SCSI commands. Every
# frame that SSH or RFB carries, the benchmark's own Return included,
# restarts its 20 ms ramp (macbox/bluescsi_poll.h), so a test started
# over the network pays about 15 extra reads. Pausing the workers once
# the Return is in removes all of them and nothing else.
#
# Safety. The Quadra is reachable only over this Wi-Fi, so nothing on the
# build machine can be trusted to resume it. Two processes on the Quadra
# do it:
#   1. this job, after STOP seconds, and from its EXIT, INT and TERM
#      traps;
#   2. a watchdog in its own session, started (and checked alive) before
#      anything is paused, that ignores hangups and interrupts, resumes
#      every bluescsi-wifi process WAIT+STOP+GRACE seconds after the
#      start unless the job stands it down after resuming them itself,
#      and resumes them at once if it is terminated.
# The job runs in its own session (setsid), so the SSH session that
# started it can end or drop. Only kill -9 of both, or a reboot (which
# starts the workers afresh), gets past this.
#
# Cost. Before the Mac computes the job reads /proc a few times a
# second (the Mac is idle then). From the moment it sees the Mac compute
# until it resumes the workers it does one kill (stop arm only) and one
# sleep: both arms do the same, so an A/B compares only the pause. It
# writes nothing between its start and the resume: the log file is
# created and synced at the start, and the report is kept in a variable
# until the end, so no disk write lands in the test.
#
# What it reports (all /proc/uptime seconds): the start; the moment it
# saw the Mac compute; the Mac thread's CPU time then and at the resume;
# ESP and timer interrupts from the start to the resume (read before
# and after the test, never during it); the workers' state before the
# resume (T when paused) and after it.

set -u

if [ -z "${WIFI_STOP_CHILD:-}" ]; then
	MODE=watch STOP=40 WAIT=30 GRACE=20 POLL=100 UNITS=5 LOG=/var/tmp/wifi-stop/wifi-stop.log MACPID= FG=0
	usage() {
		echo "usage: $0 [-m stop|watch] [-s STOP] [-w WAIT] [-g GRACE] [-p POLL_MS] [-u UNITS] [-o LOG] [-M PID] [-F]" >&2
		exit 2
	}
	while getopts m:s:w:g:p:u:o:M:F o; do
		case $o in
		m) MODE=$OPTARG ;;
		s) STOP=$OPTARG ;;
		w) WAIT=$OPTARG ;;
		g) GRACE=$OPTARG ;;
		p) POLL=$OPTARG ;;
		u) UNITS=$OPTARG ;;
		o) LOG=$OPTARG ;;
		M) MACPID=$OPTARG ;;
		F) FG=1 ;;
		*) usage ;;
		esac
	done
	case $MODE in stop | watch) ;; *) usage ;; esac
	for v in "$STOP" "$WAIT" "$GRACE" "$POLL" "$UNITS" "${MACPID:-1}"; do
		case $v in '' | *[!0-9]*) echo "$0: not a whole number: '$v'" >&2; exit 2 ;; esac
	done
	[ "$STOP" -ge 1 ] && [ "$STOP" -le 120 ] || { echo "$0: -s must be 1 to 120" >&2; exit 2; }
	[ "$WAIT" -ge 1 ] && [ "$WAIT" -le 300 ] || { echo "$0: -w must be 1 to 300" >&2; exit 2; }
	[ "$GRACE" -ge 5 ] && [ "$GRACE" -le 120 ] || { echo "$0: -g must be 5 to 120" >&2; exit 2; }
	[ "$POLL" -ge 20 ] && [ "$POLL" -le 1000 ] || { echo "$0: -p must be 20 to 1000" >&2; exit 2; }
	[ "$UNITS" -ge 1 ] || { echo "$0: -u must be at least 1" >&2; exit 2; }
	[ "$(id -u)" = 0 ] || { echo "$0: needs root (doas)" >&2; exit 2; }
	case $LOG in /*) ;; *) echo "$0: -o needs an absolute path" >&2; exit 2 ;; esac
	umask 022
	mkdir -p "${LOG%/*}" || exit 2
	# Refuse a tmpfs: kernels without patch 0090 corrupt a tmpfs
	# directory in which files are created and deleted.
	fst=
	fbest=
	while read -r fa fb fc fd; do
		case ${LOG%/*}/ in "${fb%/}"/*) [ ${#fb} -lt ${#fbest} ] || { fbest=$fb; fst=$fc; } ;; esac
	done </proc/mounts
	case $fst in
	tmpfs | devtmpfs) [ "${WIFI_STOP_TMPFS:-0}" = 1 ] || { echo "$0: ${LOG%/*} is a tmpfs; give -o on a disk" >&2; exit 2; } ;;
	esac
	: >"$LOG" || exit 2
	export WIFI_STOP_CHILD=1 MODE STOP WAIT GRACE POLL UNITS LOG MACPID
	if [ "$FG" = 1 ]; then
		exec sh "$0" </dev/null >>"$LOG" 2>&1
	fi
	if command -v setsid >/dev/null 2>&1; then
		setsid sh "$0" </dev/null >>"$LOG" 2>&1 &
	else
		nohup sh "$0" </dev/null >>"$LOG" 2>&1 &
	fi
	echo "wifi-stop: $MODE job $! started, report in $LOG"
	exit 0
fi

# ------------------------------------------------------------ the job
trap '' HUP
umask 022
WORKER=bluescsi-wifi
OUT=
say() { OUT="$OUT@@ $*
"; }
flush() { [ -z "$OUT" ] || printf '%s' "$OUT"; OUT=; }
up() { read -r UP x </proc/uptime; UPC=${UP%.*}${UP#*.}; }  # UPC: hundredths
# ESP and timer interrupts, with shell builtins (no process started).
irqs() {
	ESP=0 TMR=0
	while read -r ia ib ic id ie; do
		case "$id $ie" in ESP*) ESP=$ib ;; timer*) TMR=$ib ;; esac
	done </proc/interrupts
}
# UT: the Mac thread's processor time, utime + stime (USER_HZ units).
# Both: about a third of a computing Mac thread's samples are in the
# kernel (MacBoxSamples mactrap and other_kernel). Fails once it has gone.
utime() {
	l=
	read -r l <"/proc/$MAC/task/$MAC/stat" 2>/dev/null || return 1
	l=${l##*) }
	set -- $l
	[ -n "${13:-}" ] || return 1
	UT=$((${12} + ${13}))
}
# STATES: "pid:state ..." of the workers. With sed, not the read
# builtin: finish runs from a signal trap, and BusyBox ash can spin in
# "read" there (tools/appmacs/steal-probe.sh). Never called in the test.
states() {
	STATES=
	for sp in $WIFI; do
		s=$(sed -n 's/^State:[[:space:]]*\([A-Za-z]\).*/\1/p' "/proc/$sp/status" 2>/dev/null)
		STATES="$STATES $sp:${s:-gone}"
	done
	STATES=${STATES# }
}

LOCK=${LOG%/*}/.wifi-stop.lock
WIFI=
PAUSED=
WD=
SL=
resume() {
	[ -z "$PAUSED" ] || kill -CONT $PAUSED 2>/dev/null
	PAUSED=
}
finish() {
	trap - EXIT
	resume
	[ -z "$SL" ] || kill "$SL" 2>/dev/null
	# Whatever happened, no worker may be left stopped.
	again=
	states
	for st in $STATES; do
		case $st in *:T*) again="$again ${st%%:*}" ;; esac
	done
	if [ -n "$again" ]; then
		kill -CONT $again 2>/dev/null
		say "WARNING: still stopped at the end, sent SIGCONT again:$again"
	fi
	# Stand the watchdog down only once nothing is stopped.
	[ -z "$WD" ] || kill -USR1 "$WD" 2>/dev/null
	[ "$(cat "$LOCK/pid" 2>/dev/null)" != $$ ] || rm -rf "$LOCK"
	say "END"
	flush
}
trap finish EXIT
trap 'say "INTERRUPTED"; exit 130' INT TERM

up
T0=$UP
say "wifi-stop $MODE: pid $$, start $T0, stop $STOP s, wait $WAIT s, grace $GRACE s, poll $POLL ms, units $UNITS"

if ! mkdir "$LOCK" 2>/dev/null; then
	op=$(cat "$LOCK/pid" 2>/dev/null)
	if [ -n "$op" ] && kill -0 "$op" 2>/dev/null; then
		say "ABORT: job $op is running ($LOCK)"
		exit 3
	fi
	rm -rf "$LOCK"
	mkdir "$LOCK" || { say "ABORT: cannot take $LOCK"; exit 3; }
fi
echo $$ >"$LOCK/pid"

WIFI=$(pidof $WORKER)
if [ -n "$MACPID" ]; then
	MAC=$MACPID
else
	MAC=$(pgrep -x macbox)
fi
set -- $MAC
[ $# = 1 ] || { say "ABORT: need one macbox, found ${MAC:-none}; give -M"; exit 3; }
utime || { say "ABORT: no Mac thread /proc/$MAC/task/$MAC"; exit 3; }
UT0=$UT
states
say "workers ($WORKER): ${STATES:-none}; macbox $MAC, Mac thread CPU time $UT0"
[ -n "$WIFI" ] || say "WARNING: no $WORKER process: nothing to pause"

# The sleep between reads: "read -t" on a FIFO that nobody writes to,
# which starts no process (about 107 ms a 100 ms read in QEMU, against
# 125 ms for usleep). Else usleep or a fractional sleep; never a sleep
# that returns at once (a busy loop).
POLLS=$((POLL / 1000)).$(printf '%03d' $((POLL % 1000)))
if mkfifo "$LOCK/tick" 2>/dev/null && exec 3<>"$LOCK/tick" && { read -t 0.01 x <&3; [ $? -gt 128 ]; }; then
	nap() { read -t $POLLS x <&3; }
elif usleep 1 2>/dev/null; then
	nap() { usleep $((POLL * 1000)); }
elif sleep 0.01 2>/dev/null; then
	nap() { sleep $POLLS; }
else
	say "WARNING: no usleep and no fractional sleep: polling once a second"
	nap() { sleep 1; }
fi

# ------------------------------------------------------------ watchdog
# Started in both arms, so that both pay the same before the test.
LIMIT=$((WAIT + STOP + GRACE))
setsid sh -c '
	trap "" HUP INT
	sleep "$1" &
	s=$!
	trap "kill $s 2>/dev/null; exit 0" USR1
	trap "kill $s 2>/dev/null; why=\"was terminated\"" TERM
	why="after $1 s"
	wait $s
	shift
	p="$* $(pidof bluescsi-wifi)"
	kill -CONT $p 2>/dev/null
	# Not "read": after a trap BusyBox ash spins in it.
	u=$(cat /proc/uptime)
	u=${u%% *}
	echo "@@ WATCHDOG at $u, $why: sent SIGCONT to$p"
' wifi-resume-guard "$LIMIT" $WIFI </dev/null >>"$LOG" 2>&1 &
WD=$!
nap
kill -0 "$WD" 2>/dev/null || { say "ABORT: the watchdog did not start"; WD=; exit 3; }
say "watchdog $WD resumes the workers at $LIMIT s at the latest"

irqs
ESP0=$ESP TMR0=$TMR
up
UPC0=$UPC
# The log file exists and nothing of it may be written back during the
# test: the creation and the lines above (if any) go to disk now.
sync

# Wake promptly when the Mac starts computing: macbox's Mac thread runs
# at nice -2. Both arms alike.
renice -n -10 -p $$ >/dev/null 2>&1 || say "WARNING: renice failed"

# ------------------------------------------------- wait for the Mac
# The baseline is read here, not at the start: the setup above (the
# sync above all) can block for seconds while the Mac thread runs, and
# a baseline from before it made the first read take that CPU time for
# Return (run 1 on the Quadra fired 4.2 s after the start, before Return).
utime || { say "ABORT: macbox $MAC has gone"; exit 3; }
DEADLINE=$((UPC0 + WAIT * 100))
prev=$UT
polls=0
started=
while :; do
	nap
	utime || { say "ABORT: macbox $MAC has gone"; exit 3; }
	polls=$((polls + 1))
	if [ $((UT - prev)) -ge "$UNITS" ]; then
		started=1
		break
	fi
	prev=$UT
	up
	[ "$UPC" -lt "$DEADLINE" ] || break
done

if [ -z "$started" ]; then
	up
	say "NO-START: the Mac thread did not compute within $WAIT s ($polls reads, CPU time $UT0 -> $UT); nothing paused"
	exit 4
fi

# ------------------------------------------------------- the pause
# Nothing but the kill between the read that saw the Mac compute and
# the pause.
if [ "$MODE" = stop ] && [ -n "$WIFI" ]; then
	PAUSED=$WIFI
	kill -STOP $PAUSED 2>/dev/null
fi
up
TD=$UP UTD=$UT UTP=$prev
# In the background, so that a TERM resumes the workers at once and not
# when the sleep ends (the shell acts on a signal only between commands
# or during "wait").
sleep "$STOP" &
SL=$!
wait $SL
SL=
# Read before the resume: the counters cover only the pause.
utime || UT=$UTD
UTE=$UT
irqs
ESP1=$ESP TMR1=$TMR
states
SB=$STATES
up
TE=$UP
WAS=$PAUSED
resume
states
SA=$STATES
CS=$((UPC - UPC0))
[ "$CS" -gt 0 ] || CS=1
espr=$(((ESP1 - ESP0) * 1000 / CS))
tmrr=$(((TMR1 - TMR0) * 1000 / CS))
say "computing at $TD after $polls reads (CPU time $UTP -> $UTD in one read, $UT0 at the start)"
if [ "$MODE" = stop ]; then
	say "paused ${WAS:-nothing (no workers)} at $TD, resumed at $TE"
else
	say "watch only: nothing paused; window $TD to $TE"
fi
say "Mac thread CPU time $UTD -> $UTE in the window ($((UTE - UTD)) hundredths)"
say "start to resume, $((CS / 100)).$(printf '%02d' $((CS % 100))) s: ESP $((ESP1 - ESP0)) ($((espr / 10)).$((espr % 10))/s), timer $((TMR1 - TMR0)) ($((tmrr / 10)).$((tmrr % 10))/s)"
say "workers before the resume: ${SB:-none}; after: ${SA:-none}"
exit 0
