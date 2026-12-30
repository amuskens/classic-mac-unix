#!/bin/sh
# wifi-stop-guest.sh DIR TEST: one function test of wifi-stop.sh, run as
# root inside QEMU q800 by tools/speed/wifi-stop-qemu.sh. Never on a real
# Mac: it starts processes named bluescsi-wifi and macbox.
#
# DIR holds wifi-stop.sh. Stand-ins named like the real processes:
#   bluescsi-wifi  two of them, each a SCSI read of /dev/sda every 100 ms
#                  (ESP interrupts, as a polling worker makes: about 20
#                  commands a second in all, as the two real workers made
#                  on the Quadra when idle)
#   macbox         idle until DIR/go exists, then computes for 5 s, at
#                  nice -2 like the real Mac thread
# The real names matter: wifi-stop.sh finds them with pidof.
#
# Prints "RESULT TEST PASS|FAIL detail" lines and the job's report.
set -u
W=$1 T=$2
B=$W/bin L=/var/tmp/ws
mkdir -p "$B" "$L"
DIRECT=
dd if=/dev/sda of=/dev/null bs=512 count=1 iflag=direct 2>/dev/null && DIRECT=iflag=direct

cat >"$B/bluescsi-wifi" <<EOF
#!/bin/sh
# stand-in for a polling BlueSCSI Wi-Fi worker
n=\$\$
while :; do
	[ -n "$DIRECT" ] || blockdev --flushbufs /dev/sda 2>/dev/null
	dd if=/dev/sda of=/dev/null bs=512 count=1 skip=\$((n % 8000)) $DIRECT 2>/dev/null
	n=\$((n + 7))
	usleep 100000
done
EOF
cat >"$B/macbox" <<'EOF'
#!/bin/sh
# stand-in for macbox: the main thread computes for $2 s once $1 exists
while [ ! -e "$1" ]; do usleep 200000; done
read -r u x </proc/uptime
echo "$u" >"$1.began"
end=$((${u%.*} + $2))
while :; do
	read -r u x </proc/uptime
	[ ${u%.*} -lt $end ] || break
	i=0
	while [ $i -lt 300 ]; do i=$((i + 1)); done
done
while :; do sleep 5; done
EOF
chmod 755 "$B/bluescsi-wifi" "$B/macbox"

up() { read -r UP x </proc/uptime; }
esp() { ESP=0; while read -r a b c d; do case $d in ESP*) ESP=$b ;; esac; done </proc/interrupts; }
world() {
	stop_world
	rm -f "$W/go" "$W/go.began"
	"$B/bluescsi-wifi" </dev/null >/dev/null 2>&1 &
	"$B/bluescsi-wifi" </dev/null >/dev/null 2>&1 &
	nice -n -2 "$B/macbox" "$W/go" 5 </dev/null >/dev/null 2>&1 &
	usleep 300000
	WP=$(pidof bluescsi-wifi)
	MP=$(pidof macbox)
	echo "world: workers $WP, macbox $MP"
}
# Also ends what an earlier test left: jobs and watchdogs.
stop_world() {
	p="$(pgrep -f wifi-stop\.sh) $(pgrep -f wifi-resume-guard)"
	[ -z "${p# }" ] || kill -9 $p 2>/dev/null
	rm -rf $L/.wifi-stop.lock
	p=$(pidof bluescsi-wifi macbox)
	[ -z "$p" ] || { kill -CONT $p; kill $p; } 2>/dev/null
	usleep 200000
}
trap stop_world EXIT
# "T" if any worker is stopped, "R" if none is
wstate() {
	S=R
	for p in $WP; do
		while read -r k v r; do
			[ "$k" = State: ] && { case $v in T*) S=T ;; esac; break; }
		done <"/proc/$p/status"
	done
}
# Follow the workers for $1 seconds every 0.2 s: FIRST_T, LAST_T (first
# and last uptime seen stopped), ESP_T and ESP_R (ESP interrupts a second
# while stopped and while running), NT (samples stopped).
follow() {
	FIRST_T= LAST_T= NT=0 et=0 er=0 tt=0 tr=0
	up
	end=$(( ${UP%.*} + $1 ))
	esp
	pe=$ESP
	pu=${UP%.*}${UP#*.}
	while :; do
		usleep 200000
		wstate
		esp
		up
		u=${UP%.*}${UP#*.}
		d=$((u - pu))
		if [ $S = T ]; then
			[ -n "$FIRST_T" ] || FIRST_T=$UP
			LAST_T=$UP
			NT=$((NT + 1))
			et=$((et + ESP - pe)) tt=$((tt + d))
		else
			er=$((er + ESP - pe)) tr=$((tr + d))
		fi
		pe=$ESP pu=$u
		[ ${UP%.*} -lt $end ] || break
	done
	ESP_T=- ESP_R=-
	[ $tt -eq 0 ] || ESP_T=$((et * 100 / tt))
	[ $tr -eq 0 ] || ESP_R=$((er * 100 / tr))
}
# hundredths between two uptimes
dt() { [ -n "${1:-}" ] && [ -n "${2:-}" ] || { DT=99999; return; }; a=${1%.*}${1#*.} b=${2%.*}${2#*.}; DT=$((b - a)); }
result() { echo "RESULT $T $1 $2"; }
guards() { G=$(pgrep -f wifi-resume-guard | tr '\n' ' '); }
showlog() { echo "--- $1"; cat "$1"; echo "---"; }

export WIFI_STOP_TMPFS=0
X="sh $W/wifi-stop.sh"
case $T in
stop)
	world
	$X -m stop -s 8 -w 20 -o $L/stop.log
	usleep 1500000
	up; tgo=$UP; touch "$W/go"
	follow 14
	showlog $L/stop.log
	began=$(cat "$W/go.began")
	det=$(sed -n 's/^@@ computing at \([0-9.]*\) .*/\1/p' $L/stop.log)
	echo "go $tgo, Mac began $began, job saw it at $det, first seen stopped $FIRST_T, last $LAST_T, ESP/s stopped $ESP_T running $ESP_R"
	guards
	ok=1
	[ -n "$FIRST_T" ] || ok=0
	if [ $ok = 1 ]; then
		dt $began $det; lag=$DT
		dt $FIRST_T $LAST_T; held=$DT
		echo "the job paused the workers $lag hundredths after the Mac began; seen held $held hundredths"
		[ $lag -le 40 ] && [ $held -ge 700 ] && [ $held -le 900 ] || ok=0
		[ "$ESP_T" != - ] && [ "$ESP_R" != - ] && [ "$ESP_T" -lt 5 ] && [ "$ESP_R" -ge 20 ] || ok=0
	fi
	grep -q '^@@ paused [0-9]' $L/stop.log && grep -q '^@@ END' $L/stop.log || ok=0
	! grep -q '^@@ \(WATCHDOG\|WARNING\|ABORT\)' $L/stop.log || ok=0
	[ -z "$G" ] || ok=0
	wstate
	[ $S = R ] || ok=0
	[ $ok = 1 ] && result PASS "paused ${lag}/100 s after the Mac began computing, held ${held}/100 s, ESP/s $ESP_T stopped vs $ESP_R running, guard gone" ||
		result FAIL "lag ${lag:-?} held ${held:-?} ESP $ESP_T/$ESP_R guards '${G}' state $S"
	;;
watch)
	world
	$X -m watch -s 8 -w 20 -o $L/watch.log
	usleep 1500000
	touch "$W/go"
	follow 14
	showlog $L/watch.log
	guards
	ok=1
	[ "$NT" = 0 ] || ok=0
	grep -q '^@@ watch only' $L/watch.log && grep -q '^@@ computing at' $L/watch.log && grep -q '^@@ END' $L/watch.log || ok=0
	[ -z "$G" ] || ok=0
	[ $ok = 1 ] && result PASS "saw the Mac compute, nothing stopped (ESP/s $ESP_R), report complete" || result FAIL "stopped samples $NT, guards '$G'"
	;;
kill9)
	# The job dies during the pause: the watchdog resumes at WAIT+STOP+GRACE.
	world
	up; t0=$UP
	$X -m stop -s 30 -w 10 -g 5 -o $L/kill9.log
	usleep 1500000
	touch "$W/go"
	usleep 2500000
	wstate; s1=$S
	jp=$(cat $L/.wifi-stop.lock/pid)
	kill -9 "$jp"
	echo "killed job $jp with SIGKILL, workers were $s1"
	follow 50
	showlog $L/kill9.log
	dt $t0 $LAST_T
	echo "start $t0, last stopped $LAST_T ($DT hundredths after the start; limit 45 s)"
	ok=1
	[ "$s1" = T ] || ok=0
	[ $DT -ge 4300 ] && [ $DT -le 4700 ] || ok=0
	grep -q '^@@ WATCHDOG at .*after 45 s' $L/kill9.log || ok=0
	wstate
	[ $S = R ] || ok=0
	[ $ok = 1 ] && result PASS "job killed -9 while paused; the watchdog resumed the workers $DT/100 s after the start (limit 45)" || result FAIL "s1=$s1 DT=$DT state $S"
	;;
term)
	# TERM to the job during the pause: the workers resume at once.
	world
	$X -m stop -s 30 -w 10 -o $L/term.log
	usleep 1500000
	touch "$W/go"
	usleep 2500000
	wstate; s1=$S
	jp=$(cat $L/.wifi-stop.lock/pid)
	up; tk=$UP
	kill -TERM "$jp"
	follow 4
	showlog $L/term.log
	guards
	ok=1
	[ "$s1" = T ] || ok=0
	if [ -n "$LAST_T" ]; then dt $tk $LAST_T; else DT=0; fi
	[ $DT -le 50 ] || ok=0
	grep -q '^@@ INTERRUPTED' $L/term.log && grep -q '^@@ END' $L/term.log || ok=0
	[ -z "$G" ] || ok=0
	[ $ok = 1 ] && result PASS "TERM during the pause resumed the workers within $DT/100 s; guard stood down" || result FAIL "s1=$s1 DT=$DT guards '$G'"
	;;
guardterm)
	# The job is killed -9, then the watchdog is terminated: it resumes first.
	world
	$X -m stop -s 30 -w 10 -o $L/guardterm.log
	usleep 1500000
	touch "$W/go"
	usleep 2500000
	jp=$(cat $L/.wifi-stop.lock/pid)
	kill -9 "$jp"
	wstate; s1=$S
	guards
	up; tk=$UP
	kill -TERM $G
	follow 3
	showlog $L/guardterm.log
	ok=1
	[ "$s1" = T ] || ok=0
	if [ -n "$LAST_T" ]; then dt $tk $LAST_T; else DT=0; fi
	[ $DT -le 50 ] || ok=0
	grep -q '^@@ WATCHDOG at .*was terminated' $L/guardterm.log || ok=0
	[ $ok = 1 ] && result PASS "watchdog terminated with the job gone: it resumed the workers within $DT/100 s" || result FAIL "s1=$s1 DT=$DT"
	;;
hup)
	# The session that started the job goes away (an SSH drop): no effect.
	world
	setsid sh -c "$X -m stop -s 8 -w 20 -o $L/hup.log; sleep 60" </dev/null >/dev/null 2>&1 &
	lp=$!
	usleep 1500000
	touch "$W/go"
	usleep 2000000
	wstate; s1=$S
	kill -HUP -- -$lp 2>/dev/null || kill -HUP $lp
	follow 10
	showlog $L/hup.log
	ok=1
	[ "$s1" = T ] || ok=0
	grep -q '^@@ paused [0-9]' $L/hup.log && grep -q '^@@ END' $L/hup.log || ok=0
	! grep -q '^@@ \(WATCHDOG\|INTERRUPTED\)' $L/hup.log || ok=0
	wstate
	[ $S = R ] || ok=0
	[ $ok = 1 ] && result PASS "HUP to the starting session during the pause: the job carried on and resumed on time" || result FAIL "s1=$s1 state $S"
	;;
nostart)
	world
	$X -m stop -s 8 -w 4 -o $L/nostart.log
	follow 7
	showlog $L/nostart.log
	guards
	ok=1
	[ "$NT" = 0 ] || ok=0
	grep -q '^@@ NO-START' $L/nostart.log && grep -q '^@@ END' $L/nostart.log || ok=0
	[ -z "$G" ] || ok=0
	[ $ok = 1 ] && result PASS "Mac never computed: NO-START after 4 s, nothing paused, guard gone" || result FAIL "NT=$NT guards '$G'"
	;;
lock)
	world
	$X -m watch -s 5 -w 20 -o $L/lockA.log
	usleep 1000000
	$X -m stop -s 5 -w 20 -o $L/lockB.log
	usleep 1000000
	showlog $L/lockB.log
	ok=1
	grep -q '^@@ ABORT: job [0-9]* is running' $L/lockB.log || ok=0
	touch "$W/go"
	follow 8
	showlog $L/lockA.log
	[ "$NT" = 0 ] || ok=0
	grep -q '^@@ END' $L/lockA.log || ok=0
	# A stale lock (holder killed -9) is taken over.
	rm -f "$W/go"
	$X -m watch -s 5 -w 30 -o $L/lockC.log
	usleep 1000000
	jp=$(cat $L/.wifi-stop.lock/pid)
	kill -9 "$jp"
	$X -m watch -s 5 -w 3 -o $L/lockD.log
	usleep 5000000
	showlog $L/lockD.log
	grep -q '^@@ NO-START' $L/lockD.log || ok=0
	pk=$(pgrep -f wifi-resume-guard)
	[ -z "$pk" ] || kill -USR1 $pk
	[ $ok = 1 ] && result PASS "a second job refuses while one runs; a dead holder's lock is taken over" || result FAIL "see the logs"
	;;
badargs)
	ok=1
	for a in "-m pause" "-s 0" "-s 121" "-w x" "-g 2" "-p 5" "-o rel.log"; do
		if $X $a >/dev/null 2>&1; then echo "accepted: $a"; ok=0; fi
	done
	mkdir -p /run/wst
	$X -o /run/wst/x.log >/dev/null 2>&1 && { echo "accepted a tmpfs log"; ok=0; }
	[ $ok = 1 ] && result PASS "bad options and a tmpfs log refused" || result FAIL "see above"
	;;
snap)
	# The first snapshot exactly as speedometer-cpu.sh sends it (recorded on
	# the host by wifi-stop-qemu.sh with a fake ssh), run as user mac, whose
	# doas -n starts the job, as on the Quadra.
	world
	cp "$W/wifi-stop.sh" /var/tmp/wifi-stop.sh
	chmod 755 "$W"
	cmd=$(cat "$W/snap0.cmd")
	echo "remote command: $cmd" | head -c 300; echo
	su mac -s /bin/sh -c "$cmd" >$L/snap.0 2>&1
	grep -n 'wifi-stop' $L/snap.0
	usleep 1500000
	touch "$W/go"
	follow 12
	wl=$(sed -n "s/.*WL='\([^']*\)'.*/\1/p" "$W/snap0.cmd")
	cmd1=$(cat "$W/snap1.cmd")
	su mac -s /bin/sh -c "$cmd1" >$L/snap.wifi 2>&1
	showlog $L/snap.wifi
	ok=1
	grep -q '^wifi-stop: stop job [0-9]* started' $L/snap.0 || ok=0
	[ "$NT" -gt 0 ] || ok=0
	grep -q '^@@ paused [0-9]' $L/snap.wifi && grep -q '^@@ END' $L/snap.wifi || ok=0
	grep -q 'stop 8 s, wait 30 s' $L/snap.wifi || ok=0
	[ $ok = 1 ] && result PASS "speedometer-cpu.sh's own snapshot command, as mac through doas -n, started the job ($wl) and the fetch command returned its report" || result FAIL "NT=$NT"
	;;
mflag)
	# The pause check of PROCEDURE.md: no Mac, a shell busy loop given with
	# -M stands for the Mac thread. It starts computing 3 s late, as in the
	# procedure, so that the exec's reply is out before the pause.
	world
	kill $(pidof macbox)
	nohup sh -c 'sleep 3; i=0; while [ $i -lt 30000 ]; do i=$((i + 1)); done' >/dev/null 2>&1 &
	bp=$!
	$X -m stop -s 6 -w 15 -M $bp -o $L/mflag.log
	follow 12
	ts=$(sed -n 's/^@@ wifi-stop .* start \([0-9.]*\),.*/\1/p' $L/mflag.log)
	tc=$(sed -n 's/^@@ computing at \([0-9.]*\) .*/\1/p' $L/mflag.log)
	ok_delay=1
	[ -n "$ts" ] && [ -n "$tc" ] && [ $(( ${tc%.*}${tc#*.} - ${ts%.*}${ts#*.} )) -ge 250 ] || { echo "mflag: the pause did not wait for the delayed loop (start $ts, computing $tc)"; ok_delay=0; }
	showlog $L/mflag.log
	ok=1
	[ "$NT" -gt 0 ] || ok=0
	[ $ok_delay = 1 ] || ok=0
	grep -q '^@@ paused [0-9]' $L/mflag.log && grep -q '^@@ END' $L/mflag.log || ok=0
	wstate
	[ $S = R ] || ok=0
	kill $bp 2>/dev/null
	[ $ok = 1 ] && result PASS "-M with a busy loop: paused and resumed, report complete" || result FAIL "NT=$NT"
	;;
*)
	echo "unknown test $T"
	exit 2
	;;
esac
stop_world
