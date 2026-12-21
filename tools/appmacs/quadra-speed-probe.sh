#!/bin/sh
# Where does a Quadra's CPU time go while a Mac app computes?
#
# Run on the Mac itself, over SSH, as the ordinary user. BusyBox sh and
# awk are enough. Reads /proc only and never touches the framebuffer.
#
#   quadra-speed-probe.sh [-s SECONDS] [-n] [-p PID]
#     -s SECONDS  length of the MacBox sample (default 10)
#     -n          skip speedprobe (only sample the running MacBoxes)
#     -p PID      sample only this MacBox (default: every macbox process)
#
# 1. Machine state: CPU, clock source, load, runnable tasks.
# 2. speedprobe (macbox/speedprobe.c, /usr/bin/speedprobe or
#    /tmp/speedprobe): loops with known 68040 cycle counts, from the
#    program's own memory and from mappings made the way MacBox makes
#    Mac RAM. Takes about a minute.
# 3. Each running MacBox over SECONDS: user and system time per thread,
#    faults, context switches, the kernel's MacBoxSamples split, and the
#    machine's interrupt and context-switch rates over the same interval.
#
# Start the Mac benchmark first, then run this while a test is computing.
# Timed parts hold /tmp/bench.lock (a directory) so two people measuring
# the same Mac do not overlap.

seconds=10
probe=1
only=
while getopts s:np: o; do
	case $o in
	s) seconds=$OPTARG ;;
	n) probe=0 ;;
	p) only=$OPTARG ;;
	*) echo "usage: $0 [-s SECONDS] [-n] [-p PID]" >&2; exit 2 ;;
	esac
done
case $seconds in ''|*[!0-9]*|0) echo "$0: bad -s value" >&2; exit 2 ;; esac

tmp=$(mktemp -d /tmp/speedprobe.XXXXXX) || exit 1
lock=/tmp/bench.lock
held=0
cleanup() {
	[ $held = 1 ] && rmdir "$lock" 2>/dev/null
	rm -rf "$tmp"
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

take_lock() {
	n=0
	until mkdir "$lock" 2>/dev/null; do
		n=$((n + 1))
		if [ $n -gt 10 ]; then
			echo "$lock still held after 10 minutes: not measuring" >&2
			exit 1
		fi
		echo "waiting for $lock ..." >&2
		sleep 60
	done
	held=1
}
drop_lock() { rmdir "$lock" 2>/dev/null; held=0; }

echo "== machine"
uname -a
cat /proc/cpuinfo 2>/dev/null
echo "uptime and idle seconds: $(cat /proc/uptime 2>/dev/null)"
echo "load: $(cat /proc/loadavg 2>/dev/null)"
cs=/sys/devices/system/clocksource/clocksource0
[ -r $cs/current_clocksource ] &&
	echo "clock source: $(cat $cs/current_clocksource) (available: $(cat $cs/available_clocksource))"
# Tasks that are running or waiting uninterruptibly. Both count in the
# load average. Field 3 follows the parenthesised name.
echo "runnable (R) and uninterruptible (D) tasks:"
for f in /proc/[0-9]*/task/[0-9]*/stat; do
	[ -r "$f" ] || continue
	sed -n 's/^\([0-9]*\) (\(.*\)) \([RD]\) .*/  \3 \1 \2/p' "$f" 2>/dev/null
done

if [ $probe = 1 ]; then
	echo
	echo "== speedprobe"
	sp=$(command -v speedprobe 2>/dev/null)
	[ -z "$sp" ] && [ -x /tmp/speedprobe ] && sp=/tmp/speedprobe
	if [ -z "$sp" ]; then
		echo "speedprobe not found in PATH or /tmp: skipped"
	else
		take_lock
		"$sp"
		drop_lock
	fi
fi

if [ -n "$only" ]; then
	pids=$only
else
	pids=$(pidof macbox 2>/dev/null)
fi
echo
echo "== MacBox over $seconds s"
if [ -z "$pids" ]; then
	echo "no macbox process is running"
	exit 0
fi

# One line per fact: "key value...". Thread stat fields are taken after
# the last ")" because the name may contain spaces.
snapshot() {
	echo "uptime $(cut -d' ' -f1 /proc/uptime)"
	sed -n 's/^cpu  */stat /p; s/^ctxt /ctxt /p' /proc/stat
	sed -n 's/^ *\([0-9A-Za-z]*\): *\([0-9]*\) .* \([^ ]*\)$/irq \1 \3 \2/p' /proc/interrupts
	for p in $pids; do
		for t in /proc/$p/task/[0-9]*; do
			[ -r $t/stat ] || continue
			tid=${t##*/}
			# after ")": state=1 minflt=8 majflt=10 utime=12 stime=13 nice=17
			sed 's/^.*) //' $t/stat | awk -v p=$p -v t=$tid \
				'{ print "thread", p, t, $8, $10, $12, $13, $17, $1 }'
			awk -v p=$p -v t=$tid '
				/^voluntary_ctxt/ { v = $2 }
				/^nonvoluntary_ctxt/ { n = $2 }
				/^MacBoxSamples/ { print "samples", p, t, $3, $5, $7, $9 }
				/^MacBoxFP040/ { print "fp040", p, t, $3, $5 }
				END { print "switch", p, t, v, n }' $t/status 2>/dev/null
		done
	done
}

take_lock
snapshot > $tmp/a
sleep $seconds
snapshot > $tmp/b
drop_lock

awk -v hz="$(getconf CLK_TCK 2>/dev/null || echo 100)" '
function d32(b, a) { b -= a; if (b < 0) b += 4294967296; return b }
function pct(x, total) { return total > 0 ? 100 * x / total : 0 }
FNR == NR {
	if ($1 == "uptime") up0 = $2
	else if ($1 == "stat") for (i = 2; i <= 9; i++) st0[i] = $i
	else if ($1 == "ctxt") cx0 = $2
	else if ($1 == "irq") irq0[$2 " " $3] = $4
	else if ($1 == "thread" || $1 == "samples" || $1 == "fp040" || $1 == "switch")
		for (i = 4; i <= NF; i++) old[$1, $2, $3, i] = $i
	next
}
$1 == "uptime" { secs = $2 - up0; if (secs <= 0) secs = 1 }
$1 == "stat" {
	total = 0
	for (i = 2; i <= 9; i++) { st[i] = $i - st0[i]; total += st[i] }
	printf "machine: %.1f s, user %.1f%%, nice %.1f%%, system %.1f%%, idle %.1f%%, iowait %.1f%%, irq %.1f%%, softirq %.1f%%\n",
		secs, pct(st[2], total), pct(st[3], total), pct(st[4], total), pct(st[5], total),
		pct(st[6], total), pct(st[7], total), pct(st[8], total)
	ticks = total
}
$1 == "ctxt" { printf "machine: %.0f context switches a second\n", ($2 - cx0) / secs }
$1 == "irq" {
	k = $2 " " $3
	if ((k in irq0) && $4 != irq0[k])
		printf "machine: interrupt %s (%s) %.0f a second\n", $2, $3, ($4 - irq0[k]) / secs
}
$1 == "thread" {
	if (!(($1, $2, $3, 4) in old)) { printf "MacBox %s thread %s: new in this interval\n", $2, $3; next }
	u = $6 - old[$1, $2, $3, 6]; s = $7 - old[$1, $2, $3, 7]
	printf "MacBox %s thread %s%s nice %d state %s: user %.1f%%, system %.1f%% of one CPU; %d minor and %d major faults\n",
		$2, $3, ($2 == $3 ? " (Mac)" : ""), $8, $9, pct(u, ticks), pct(s, ticks),
		$4 - old[$1, $2, $3, 4], $5 - old[$1, $2, $3, 5]
}
$1 == "switch" && (($1, $2, $3, 4) in old) {
	v = $4 - old[$1, $2, $3, 4]; n = $5 - old[$1, $2, $3, 5]
	if (v || n)
		printf "MacBox %s thread %s: %.0f voluntary and %.0f involuntary switches a second\n",
			$2, $3, v / secs, n / secs
}
$1 == "samples" && (($1, $2, $3, 4) in old) {
	a = d32($4, old[$1, $2, $3, 4]); b = d32($5, old[$1, $2, $3, 5])
	c = d32($6, old[$1, $2, $3, 6]); e = d32($7, old[$1, $2, $3, 7])
	t = a + b + c + e
	if (t)
		printf "MacBox %s thread %s samples: %d, user %.0f%%, trap assembly %.0f%%, 040 FP package %.0f%%, other kernel %.0f%%\n",
			$2, $3, t, pct(a, t), pct(b, t), pct(c, t), pct(e, t)
}
$1 == "fp040" && (($1, $2, $3, 4) in old) {
	a = d32($4, old[$1, $2, $3, 4]); b = d32($5, old[$1, $2, $3, 5])
	if (a || b)
		printf "MacBox %s thread %s: %.0f F-line and %.0f unsupported-data exceptions a second\n",
			$2, $3, a / secs, b / secs
}
' $tmp/a $tmp/b
