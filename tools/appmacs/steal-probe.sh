#!/bin/sh
# What takes the processor away from a computing process on this Mac?
#
# Run on the Mac itself, as root, with the desktop idle and the Macs to
# be judged in the background:
#
#   sh steal-probe.sh [-l LOG] [-p PROBE] [-s SECONDS] [-f] [-n] [-a] [-d] [-F]
#     -l LOG    append the report to LOG (default /var/log/steal-probe.log,
#               or /var/tmp/steal-probe.log when /var/log is a tmpfs)
#     -p PROBE  speedprobe to use (default: the first of PATH, /var/tmp
#               and /tmp that has the -s option)
#     -s SECONDS  length of the first sample, without the probe (default 10)
#     -f        first run the whole speedprobe table (about a minute)
#     -n        measure only; pause nothing (needs no root)
#     -a        pause every MacBox in turn, not only those in the background
#     -d        the last test also pauses the desktop and its clients
#     -F        stay in the foreground and write the report to the terminal
#
# It runs speedprobe's steal test (macbox/speedprobe.c: 2,500 runs of a
# 2 ms loop) again and again, each time with other processes paused by
# SIGSTOP, and reports how much of the time the loop got:
#
#   nothing paused
#   the BlueSCSI Wi-Fi workers paused (the network is down for 20 s)
#   each background MacBox paused, one at a time
#   all of them paused together
#   nothing paused, again
#
# Before that it prints the machine state and what the machine and each
# MacBox thread do over ten seconds without the probe. To see where a
# computing Mac application's time goes, start its work first and use
# "-n -s 20". docs/quadra-speed.md explains the figures.
#
# The work runs detached from the terminal, because pausing Wi-Fi can
# drop the SSH session that started it. The terminal only follows the
# log. Nothing is printed while a test runs: a line sent over SSH would
# itself restart fast Wi-Fi polling. A watchdog resumes whatever a test
# paused, even if this script is killed. PIDs come from pidof. Nothing is
# written to /tmp or /run, the log's directory may not be a tmpfs, and
# /proc is read with shell builtins only.

if [ -z "$STEAL_PROBE_CHILD" ]; then
	LOG=
	PROBE=
	FULL=0
	PAUSE=1
	EVERY=0
	DESK=0
	FG=0
	SAMPLE=10
	while getopts l:p:s:fnadF o; do
		case $o in
		l) LOG=$OPTARG ;;
		p) PROBE=$OPTARG ;;
		s) SAMPLE=$OPTARG ;;
		f) FULL=1 ;;
		n) PAUSE=0 ;;
		a) EVERY=1 ;;
		d) DESK=1 ;;
		F) FG=1 ;;
		*) echo "usage: $0 [-l LOG] [-p PROBE] [-s SECONDS] [-f] [-n] [-a] [-d] [-F]" >&2; exit 2 ;;
		esac
	done
	case $SAMPLE in '' | *[!0-9]* | 0) echo "$0: bad -s value" >&2; exit 2 ;; esac
	if [ -z "$PROBE" ]; then
		# An installed speedprobe may predate -s. Prefer one that has
		# it, and fall back to the first that runs at all.
		for c in "$(command -v speedprobe 2>/dev/null)" /var/tmp/speedprobe /tmp/speedprobe; do
			[ -n "$c" ] && [ -x "$c" ] || continue
			[ -n "$PROBE" ] || PROBE=$c
			case "$("$c" -h 2>&1)" in *"[-s]"*) PROBE=$c; break ;; esac
		done
		[ -n "$PROBE" ] || PROBE=/tmp/speedprobe
	fi
	[ -x "$PROBE" ] || { echo "$0: no speedprobe ($PROBE): give one with -p" >&2; exit 2; }
	# The log, the lock beside it and an old speedprobe's file must not
	# be in a tmpfs: kernels built before patches/kernel/0090 corrupt a
	# tmpfs directory in which files are created and deleted
	# (docs/known-issues.md). /var/log is one after a read-only-root boot.
	fstype() { # FST: the type of the filesystem that holds directory $1
		FST=
		fbest=
		while read -r fa fb fc fd; do
			case $1/ in "${fb%/}"/*) [ ${#fb} -lt ${#fbest} ] || { fbest=$fb; FST=$fc; } ;; esac
		done </proc/mounts
	}
	logdir() {
		DIR=${LOG%/*}
		[ "$DIR" != "$LOG" ] || DIR=.
		[ -n "$DIR" ] || DIR=/
		DIR=$(cd "$DIR" 2>/dev/null && pwd -P) || { echo "$0: no directory for $LOG" >&2; exit 2; }
		LOG=${DIR%/}/${LOG##*/}
		fstype "$DIR"
	}
	[ -n "$LOG" ] || { LOG=/var/log/steal-probe.log; logdir; case $FST in tmpfs | devtmpfs) LOG=/var/tmp/steal-probe.log ;; esac; }
	logdir
	case $FST in
	tmpfs | devtmpfs)
		if [ "${STEAL_PROBE_TMPFS:-0}" != 1 ]; then
			echo "$0: $DIR is a tmpfs, which this script must not write to on a kernel without patch 0090." >&2
			echo "$0: give a log on a disk with -l, such as -l /var/tmp/steal-probe.log, or set STEAL_PROBE_TMPFS=1 on a patched kernel." >&2
			exit 2
		fi
		;;
	esac
	if [ $PAUSE = 1 ] && [ "$(id -u)" != 0 ]; then
		echo "$0: pausing other processes needs root; use -n to measure only" >&2
		exit 2
	fi
	export STEAL_PROBE_CHILD=1 LOG PROBE FULL PAUSE EVERY DESK FG SAMPLE
	if [ $FG = 0 ]; then
		: >>"$LOG" || { echo "$0: cannot write $LOG" >&2; exit 2; }
		lines=$(wc -l <"$LOG")
		setsid sh "$0" </dev/null >/dev/null 2>&1 &
		echo "steal-probe: running detached. The report goes to $LOG and ends with \"@@ DONE\"."
		echo "steal-probe: Ctrl-C stops this view only."
		exec tail -n +$((lines + 1)) -f "$LOG"
	fi
fi
if [ "$FG" = 0 ]; then
	exec >>"$LOG" 2>&1 </dev/null
	trap '' HUP
fi

# The lock and the watchdog's marker sit beside the log, not in /tmp.
# The start of this script refused a log in a tmpfs.
LOCK=$LOG.lock
DIR=${LOG%/*}
[ "$DIR" != "$LOG" ] || DIR=.
SETTLE=4
WD=
RUN=
NAP=
ALL=
SUMMARY=
say() { echo "@@ $*"; }

mkdir "$LOCK" 2>/dev/null || {
	say "ABORT: $LOCK exists. Another run is measuring, or one was killed: rm -r $LOCK"
	exit 2
}

# Does this speedprobe have the steal-only test? Older ones run their
# whole quick table and make a file, which is sent to the log's directory.
OLDPROBE=
case "$("$PROBE" -h 2>&1)" in
*"[-s]"*) MODE=-s LIMIT=${STEAL_PROBE_LIMIT:-75} ;;
*) MODE="-q -d $DIR" LIMIT=${STEAL_PROBE_LIMIT:-240} OLDPROBE=1 ;;
esac

# ------------------------------------------------------------ watchdog
# A separate process that resumes $2 after $1 seconds unless it is told
# to stand down first, with SIGUSR1. It ignores hangups and outlives this
# script. Its command line names neither this script nor the lock (that
# comes in the environment), so "pkill -f" with this script's name, or a
# kill -9 of the script, leaves it running. If it is terminated all the
# same, it resumes what was paused before it goes.
arm() {
	WD_LOCK=$LOCK sh -c '
		trap "" HUP INT
		sleep "$1" &
		s=$!
		trap "kill $s 2>/dev/null; exit 0" USR1
		trap "kill $s 2>/dev/null; why=\"was terminated\"" TERM
		why="after $1 s"
		wait $s
		echo "@@ WATCHDOG $why: resuming ${2:-nothing} and ending the probe"
		[ -z "$2" ] || kill -CONT $2 2>/dev/null
		: >"$WD_LOCK/fired"
		p=$(pidof "$3") && kill -TERM $p 2>/dev/null
		exit 0
	' watchdog "$1" "$2" "${PROBE##*/}" &
	WD=$!
}
disarm() {
	[ -n "$WD" ] || return 0
	kill -USR1 "$WD" 2>/dev/null
	wait "$WD" 2>/dev/null
	WD=
}
finish() {
	trap - EXIT
	[ -z "$ALL" ] || kill -CONT $ALL 2>/dev/null
	[ -z "$RUN" ] || kill -TERM "$RUN" 2>/dev/null
	[ -z "$NAP" ] || kill -TERM "$NAP" 2>/dev/null
	disarm
	# Nothing may be left paused, whatever happened above. (No "read"
	# here: BusyBox ash can spin in it while it runs a signal trap.)
	for fp in $ALL; do
		if grep -q '^State:[[:space:]]*T' "/proc/$fp/status" 2>/dev/null; then
			say "WARNING: $fp is still stopped: kill -CONT $fp"
		fi
	done
	rm -f "$LOCK/fired" "$LOCK/out"
	rmdir "$LOCK" 2>/dev/null
	say "DONE"
}
trap finish EXIT
trap 'say INTERRUPTED; exit 130' INT TERM
# The shell acts on a signal only between commands, or during "wait".
nap() {
	sleep "$1" &
	NAP=$!
	wait $NAP
	NAP=
}

# ------------------------------------------------------------ counters
# All of these read /proc with shell builtins and start no process.
isnap() {
	ESP=0 TMR=0 CTX=0 CPU="0 0 0 0 0 0 0"
	while read -r ia ib ic id; do
		case $id in ESP*) ESP=$ib ;; timer*) TMR=$ib ;; esac
	done </proc/interrupts
	# cpu: user nice system idle iowait irq softirq, in ticks
	while read -r ia c1 c2 c3 c4 c5 c6 c7 ic; do
		case $ia in
		cpu) CPU="$c1 $c2 $c3 $c4 ${c5:-0} ${c6:-0} ${c7:-0}" ;;
		ctxt) CTX=$c1 ;;
		esac
	done </proc/stat
	read -r UP ic </proc/uptime
	UP=${UP%.*}${UP#*.}
}
# R: per second, one decimal, for a difference $1 over CS hundredths.
rate() {
	R=$(($1 * 1000 / CS))
	R=$((R / 10)).$((R % 10))
}
# Every MacBox thread into a variable named $1_TID: pid, voluntary and
# involuntary switches, user and system ticks, nice, state, the kernel's
# MacBoxSamples counts (user, trap assembly, 040 FP, other), its two
# MacBoxFP040 exception counts, and minor and major faults.
tsnap() {
	pre=$1
	TIDS=
	for mp in $MACS; do
		for td in /proc/$mp/task/[0-9]*; do
			[ -r "$td/stat" ] || continue
			tid=${td##*/}
			vol=0 inv=0 smp="0 0 0 0" fpx="0 0"
			while read -r k k1 k2 k3 k4 k5 k6 k7 k8; do
				case $k in
				voluntary_ctxt_switches:) vol=$k1 ;;
				nonvoluntary_ctxt_switches:) inv=$k1 ;;
				MacBoxSamples:) smp="${k2:-0} ${k4:-0} ${k6:-0} ${k8:-0}" ;;
				MacBoxFP040:) fpx="${k2:-0} ${k4:-0}" ;;
				esac
			done <"$td/status"
			ts=
			read -r ts <"$td/stat"
			ts=${ts##*) }
			# state=1 minflt=8 majflt=10 utime=12 stime=13 nice=17
			set -- $ts
			eval "${pre}_$tid='$mp $vol $inv ${12:-0} ${13:-0} ${17:-0} ${1:-?} $smp $fpx ${8:-0} ${10:-0}'"
			TIDS="$TIDS $tid"
		done
	done 2>/dev/null
}
# Differences between the snapshots A and B, CS hundredths apart.
treport() {
	for tid in $TIDS; do
		eval "x=\${A_$tid:-} y=\${B_$tid:-}"
		[ -n "$x" ] && [ -n "$y" ] || continue
		set -- $x
		tv=$2 ti=$3 tu=$4 tk=$5 ta=$8 tb=$9 tc=${10} te=${11} tf=${12} tg=${13} th=${14} tj=${15}
		set -- $y
		who=
		[ "$1" != "$tid" ] || who=" (Mac)"
		rate $(($2 - tv)); tv=$R
		rate $(($3 - ti)); ti=$R
		rate $(($4 - tu)); tu=$R
		rate $(($5 - tk)); tk=$R
		say "  MacBox $1 thread $tid$who nice $6 state $7: $tv voluntary and $ti involuntary switches a second, charged $tu% user $tk% system"
		ta=$(($8 - ta)) tb=$(($9 - tb)) tc=$((${10} - tc)) te=$((${11} - te))
		tn=$((ta + tb + tc + te))
		[ $tn -le 0 ] || [ $ta -lt 0 ] || [ $tb -lt 0 ] || [ $tc -lt 0 ] || [ $te -lt 0 ] ||
			say "  MacBox $1 thread $tid samples: $tn, user $((ta * 100 / tn))%, trap assembly $((tb * 100 / tn))%, 040 FP package $((tc * 100 / tn))%, other kernel $((te * 100 / tn))%"
		tf=$((${12} - tf)) tg=$((${13} - tg)) th=$((${14} - th)) tj=$((${15} - tj))
		[ $((tf + tg + th + tj)) -le 0 ] ||
			say "  MacBox $1 thread $tid: $tf F-line and $tg unsupported-data exceptions, $th minor and $tj major faults"
	done
}

# ------------------------------------------------------------ one test
# $1: what it is called. $2: the PIDs to pause for it.
phase() {
	say "=== $1"
	arm $LIMIT "$2"
	[ -z "$2" ] || kill -STOP $2 2>/dev/null
	nap $SETTLE
	tsnap A
	isnap
	up0=$UP
	# In the background, so that a signal to this script is acted on
	# at once and not when the probe ends.
	"$PROBE" $MODE >"$LOCK/out" 2>&1 &
	RUN=$!
	wait $RUN
	RUN=
	isnap
	tsnap B
	[ -z "$2" ] || kill -CONT $2 2>/dev/null
	disarm
	got=
	while IFS= read -r l; do
		case $l in
		steal*"the loop got"*)
			got=${l#*got }
			got=${got%%\%*}
			echo "$l"
			;;
		steal* | share* | *"(expected"*) echo "$l" ;;
		esac
	done <"$LOCK/out"
	rm -f "$LOCK/out"
	if [ -e "$LOCK/fired" ]; then
		rm -f "$LOCK/fired"
		say "$1: INVALID, the watchdog fired during this test"
		got=
	fi
	CS=$((UP - up0))
	[ $CS -gt 0 ] || CS=1
	treport
	SUMMARY="$SUMMARY
@@   ${got:-  ?}%  $1"
	# Let what was paused catch up before the next test.
	[ -z "$2" ] || nap 3
}

# --------------------------------------------------------------- state
say "=== steal-probe on $(uname -a)"
while IFS= read -r l; do
	case $l in CPU:* | MMU:* | FPU:* | Clocking:* | BogoMips:*) say "cpuinfo $l" ;; esac
done </proc/cpuinfo
cs=/sys/devices/system/clocksource/clocksource0/current_clocksource
[ ! -r $cs ] || { read -r l <$cs; say "clock source: $l"; }
read -r l </proc/uptime
say "uptime and idle seconds: $l"
read -r l </proc/loadavg
say "load: $l"
say "probe: $PROBE $MODE"
[ -z "$OLDPROBE" ] || say "WARNING: this speedprobe has no -s. Each test runs its whole quick table with the processes paused for up to $LIMIT s, and makes a file in $DIR. Copy a current speedprobe to /var/tmp or give one with -p."
# A task in D state waits uninterruptibly. Several of them point at the
# tmpfs fault of docs/known-issues.md, and nothing measured then is valid.
for f in /proc/[0-9]*/stat; do
	st=
	read -r st <"$f" 2>/dev/null || continue
	state=${st##*) }
	case $state in D*) say "blocked (D state): ${st%%)*})" ;; esac
done
if [ "$(id -u)" = 0 ] && dmesg 2>/dev/null | grep -q 'TRAP #7'; then
	say "WARNING: this boot logged a kernel TRAP #7. Reboot before trusting any figure."
fi

WIFI=$(pidof bluescsi-wifi)
MACS=$(pidof macbox)
DESKTOP=
[ $DESK = 0 ] || DESKTOP=$(pidof desk)
BG=
for p in $MACS; do
	st=
	read -r st <"/proc/$p/stat" 2>/dev/null || continue
	st=${st##*) }
	set -- $st
	nice=${17:-0}
	c=
	read -r c <"/proc/$p/cmdline" 2>/dev/null
	inst=${c#*--instance}
	[ "$inst" != "$c" ] || inst=
	inst=${inst%%--*}
	title=$(tr '\0' '\n' <"/proc/$p/environ" 2>/dev/null | sed -n 's/^MACBOX_DESKTOP_TITLE=//p')
	where=front
	if [ "$nice" -gt 0 ]; then where=background; fi
	if [ "$nice" -gt 0 ] || [ $EVERY = 1 ]; then BG="$BG $p"; fi
	say "MacBox $p: ${title:-no title} (${inst:-no instance}), nice $nice, $where"
done
BG=${BG# }
say "bluescsi-wifi pids: ${WIFI:-none}; background MacBox pids: ${BG:-none}"
if [ $PAUSE = 1 ]; then
	ALL="$WIFI $BG $DESKTOP"
	case $ALL in *[0-9]*) ;; *) ALL= ;; esac
fi

if [ $FULL = 1 ]; then
	say "=== the whole speedprobe table"
	arm 600 ""
	"$PROBE" -d "$DIR" 2>&1
	disarm
	rm -f "$LOCK/fired"
fi

# ------------------------------------------------- without the probe
# With nothing competing: what Linux charges, how often each MacBox
# thread wakes, and how many SCSI commands the Wi-Fi workers issue (three
# ESP interrupts each). Linux charges a whole tick to whatever runs when
# the timer interrupts, so a thread that sleeps between ticks shows less
# than it used.
say "=== $SAMPLE seconds, nothing paused, no probe"
nap $SETTLE
tsnap A
isnap
esp0=$ESP tmr0=$TMR ctx0=$CTX up0=$UP cpu0=$CPU
nap "$SAMPLE"
isnap
tsnap B
CS=$((UP - up0))
[ $CS -gt 0 ] || CS=1
rate $((ESP - esp0)); esp=$R
rate $((TMR - tmr0)); tmr=$R
rate $((CTX - ctx0)); ctx=$R
set -- $cpu0 $CPU
c1=$(($8 - $1)) c2=$(($9 - $2)) c3=$((${10} - $3)) c4=$((${11} - $4))
c5=$((${12} - $5)) c6=$((${13} - $6)) c7=$((${14} - $7))
ct=$((c1 + c2 + c3 + c4 + c5 + c6 + c7))
[ $ct -gt 0 ] || ct=1
say "  machine: user $((c1 * 100 / ct))%, nice $((c2 * 100 / ct))%, system $((c3 * 100 / ct))%, idle $((c4 * 100 / ct))%, iowait $((c5 * 100 / ct))%, irq $((c6 * 100 / ct))%, softirq $((c7 * 100 / ct))%"
say "  interrupts a second: ESP $esp, timer $tmr; context switches a second: $ctx"
treport

# ------------------------------------------------------------ the tests
phase "nothing paused" ""
if [ $PAUSE = 1 ]; then
	[ -z "$WIFI" ] || phase "Wi-Fi workers paused" "$WIFI"
	macs=0
	for m in $BG; do
		macs=$((macs + 1))
		phase "MacBox $m paused" "$m"
	done
	if [ -n "$WIFI" ] && [ $macs -gt 0 ]; then
		phase "Wi-Fi workers and every background MacBox paused" "$WIFI $BG"
	elif [ $macs -gt 1 ]; then
		phase "every background MacBox paused" "$BG"
	fi
	[ -z "$DESKTOP" ] || phase "all of those and the desktop paused" "$ALL"
	[ -z "$ALL" ] || phase "nothing paused, again" ""
fi

say "=== share of the processor the loop got$SUMMARY"
exit 0
