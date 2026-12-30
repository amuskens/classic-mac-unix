#!/bin/sh
# wifi-stop-qemu.sh [OUTDIR]: function tests of the Wi-Fi pause tools,
# on this machine and in QEMU q800. Never a timing of a real Mac.
#
# 1. Host: speedometer-cpu.sh with WIFI=stop|watch, PRE and a bare run,
#    against a fake ssh, rfb.py and score-read.py. Checks the options it
#    refuses, records the remote commands it would send, and checks the
#    score line.
#    Then the driver, wifi-ab.sh, against a fake Quadra.
# 2. QEMU (scripts/qemu-test.py, rootshell; KERNEL and INITRD, default
#    out/vmlinux and out/initramfs.cpio.gz of this checkout or, in a
#    worktree without them, of the main checkout): tools/speed/wifi-stop-guest.sh runs wifi-stop.sh against
#    stand-in processes named bluescsi-wifi and macbox, and runs the
#    recorded first-snapshot command as user mac through doas -n.
#    RAM defaults to 128 MB so the full current initramfs fits; use
#    RAM=32 only with a smaller initramfs. This tests the pause protocol,
#    not a real Mac's memory budget or timing.
#
# Prints one RESULT line per test; exits 1 if any failed.
set -u
here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../.." && pwd)
O=${1:-$repo/out/wake-cost/exp-wifi/qemu}
case $O in /*) ;; *) O=$PWD/$O ;; esac
rm -rf "$O/host" "$O/pack"
mkdir -p "$O/host/bin" "$O/host/out" "$O/pack"
H=$O/host
fails=0
res() { echo "RESULT host-$1 $2 $3"; [ "$2" = PASS ] || fails=$((fails + 1)); }

# ------------------------------------------------------- host side
cp "$here/speedometer-cpu.sh" "$H/"
cat >"$H/rfb.py" <<'EOF'
import sys
a = sys.argv[2:]
if "shot" in a:
    open(a[a.index("shot") + 1], "wb").close()
EOF
cat >"$H/score-read.py" <<'EOF'
print("cpu 0.800")
EOF
cat >"$H/bin/ssh" <<'EOF'
#!/bin/sh
# fake ssh: record the remote command line, answer the report fetch
while [ $# -gt 0 ]; do case $1 in -S) shift 2 ;; quadra) shift; break ;; *) shift ;; esac; done
n=$(ls "$FAKE_SSH_DIR" | grep -c '^cmd\.')
printf '%s' "$*" >"$FAKE_SSH_DIR/cmd.$((n + 1))"
case "$*" in *'@@ END'*) echo "@@ END" ;; esac
exit 0
EOF
chmod 755 "$H/bin/ssh"
export FAKE_SSH_DIR=$H/rec
export SETTLE=0
cpu() { mkdir -p "$FAKE_SSH_DIR"; PATH=$H/bin:$PATH sh "$H/speedometer-cpu.sh" sock ctl "$H/out" "$@"; }

for bad in "WIFI=stop:minimised" "WIFI=stop WIFI_S=41:visible" "WIFI=pause:visible" "WIFI=watch WIFI_S=x:visible" "WIFI=stop SNAP0=early:visible"; do
	envs=${bad%%:*} mode=${bad#*:}
	rm -rf "$FAKE_SSH_DIR"
	if env $envs sh -c 'PATH=$0/bin:$PATH sh "$0/speedometer-cpu.sh" sock ctl "$0/out" T '"$mode" "$H" >/dev/null 2>&1; then
		res refuse FAIL "accepted $envs $mode"
	elif [ -n "$(ls "$FAKE_SSH_DIR" 2>/dev/null)" ]; then
		res refuse FAIL "$envs $mode sent an ssh command before refusing"
	else
		res refuse PASS "refused $envs $mode before any ssh"
	fi
done

rm -rf "$FAKE_SSH_DIR"
(WIFI=stop WIFI_S=8 cpu S1 visible) >"$H/stop.out" 2>&1
s0=$(grep -l "W='stop'" "$FAKE_SSH_DIR"/cmd.* | head -1)
s1=$(grep -l '@@ END' "$FAKE_SSH_DIR"/cmd.* | head -1)
line=$(tail -1 "$H/out/scores.txt")
if [ -n "$s0" ] && [ -n "$s1" ] && grep -q "WL='/var/tmp/wifi-stop/S1-1-visible.log'" "$s0" && grep -q "WS='8'" "$s0" &&
	grep -q "WW='30'" "$s0" && [ "$(grep -l "W='stop'" "$FAKE_SSH_DIR"/cmd.* | wc -l | tr -d ' ')" = 1 ] && grep -q '^@@ END' "$H/out/S1-1-visible.wifi" &&
	echo "$line" | grep -q ' S1 1 visible cpu=0.800 .* wifi=stop pre=0$'; then
	res stop-run PASS "only the first snapshot starts the job (stop, 8 s, wait 30 s), the report is fetched, score line: $line"
else
	res stop-run FAIL "s0=$s0 s1=$s1 line=$line"
fi
cp "$s0" "$O/pack/snap0.cmd"
cp "$s1" "$O/pack/snap1.cmd"

rm -rf "$FAKE_SSH_DIR"
(WIFI=watch PRE=2 cpu P1 visible) >"$H/pre.out" 2>&1
p0=$(grep -l "W='watch'" "$FAKE_SSH_DIR"/cmd.* | head -1)
line=$(tail -1 "$H/out/scores.txt")
if [ -n "$p0" ] && grep -q "WW='32'" "$p0" && echo "$line" | grep -q ' wifi=watch pre=2$'; then
	res pre-run PASS "PRE=2 waits 32 s for the Mac (PRE+30); score line: $line"
else
	res pre-run FAIL "p0=$p0 line=$line"
fi

rm -rf "$FAKE_SSH_DIR"
cpu B1 visible >"$H/bare.out" 2>&1
line=$(tail -1 "$H/out/scores.txt")
if grep -q "W='';" "$FAKE_SSH_DIR/cmd.2" && ! grep -l '@@ END' "$FAKE_SSH_DIR"/cmd.* >/dev/null 2>&1 &&
	echo "$line" | grep -q ' B1 1 visible cpu=0.800 mac_user=- utime=0 hz=100 INVALID snap0=early$'; then
	res bare-run PASS "no WIFI: no job, no fetch, score line unchanged: $line"
else
	res bare-run FAIL "line=$line"
fi

# The summary reads such a directory.
cp "$H/out/scores.txt" "$H/out/scores.all"
python3 "$here/wifi-ab-sum.py" "$H/out" >"$H/sum.out" 2>&1 && grep -q '^S1 ' "$H/sum.out" &&
	res summary PASS "wifi-ab-sum.py reads the run files" || res summary FAIL "$(tail -3 "$H/sum.out")"

# The driver, wifi-ab.sh, in a copy of the tools with a fake Quadra: the
# arms reach speedometer-cpu.sh with the right settings, and a report
# with a WATCHDOG line stops the series.
R=$H/tree
rm -rf "$R" "$H/abbin" "$H/abrec" "$H/ab1" "$H/ab2"
mkdir -p "$R/tools/speed" "$R/tools/quadra" "$H/abbin" "$H/abrec"
cp "$here/wifi-ab.sh" "$here/speedometer-cpu.sh" "$here/speedometer-start.sh" "$here/wifi-stop.sh" "$H/rfb.py" "$R/tools/speed/"
printf '#!/bin/sh\nexit 0\n' >"$R/tools/quadra/quadra-lock"
chmod 755 "$R/tools/quadra/quadra-lock"
printf 'import sys\nprint("cpu" if "--ticks" in sys.argv else "cpu 0.800")\n' >"$R/tools/speed/score-read.py"
cat >"$H/abbin/ssh" <<'EOF'
#!/bin/sh
# fake Quadra for wifi-ab.sh
while [ $# -gt 0 ]; do case $1 in -S) shift 2 ;; quadra) shift; break ;; *) shift ;; esac; done
c="$*"
n=$(ls "$FAKE_SSH_DIR" | grep -c '^cmd\.')
printf '%s' "$c" >"$FAKE_SSH_DIR/cmd.$((n + 1))"
case $c in
'sha256sum /var/tmp/wifi-stop.sh'*) shasum -a 256 "$FAKE_TREE/tools/speed/wifi-stop.sh" ;;
*'@@ END'*)
	tag=$(echo "$c" | sed -n 's|.*/var/tmp/wifi-stop/\([A-Za-z0-9]*\)-1-visible.log.*|\1|p' | head -1)
	case $tag in
	"$FAKE_FAIL") echo "@@ WATCHDOG at 99.00, after 90 s: sent SIGCONT to 195" ;;
	*S[0-9]*) echo "@@ paused 195 at 100.00, resumed at 140.10" ;;
	*) echo "@@ watch only: nothing paused; window 100.00 to 140.10" ;;
	esac
	echo "@@ Mac thread CPU time 11 -> 520 in the window (509 hundredths)"
	echo "@@ END" ;;
esac
exit 0
EOF
chmod 755 "$H/abbin/ssh"
ab() { o=$1; shift; FAKE_SSH_DIR=$H/abrec FAKE_TREE=$R PATH=$H/abbin:$PATH D=$H O=$o PRE_P=1 SETTLE=0 sh "$R/tools/speed/wifi-ab.sh" "$@"; }
ab "$H/ab1" S N P B >"$H/ab1.out" 2>&1
abrc=$?
sc=$(cut -d' ' -f2- "$H/ab1/scores.txt" | tr '\n' '|')
want='S1 1 visible cpu=0.800 mac_user=- utime=0 hz=100 INVALID snap0=late wifi=stop pre=0|N2 1 visible cpu=0.800 mac_user=- utime=0 hz=100 INVALID snap0=late wifi=watch pre=0|P3 1 visible cpu=0.800 mac_user=- utime=0 hz=100 INVALID snap0=late wifi=watch pre=1|B4 1 visible cpu=0.800 mac_user=- utime=0 hz=100 INVALID snap0=late|'
nw=$(grep -c '^launch warm-up' "$H/ab1/warmups.txt")
if [ $abrc = 0 ] && [ "$sc" = "$want" ] && [ "$nw" = 4 ] && grep -q 'launches done' "$H/ab1.out" && ! grep -q WARNING "$H/ab1.out"; then
	res driver PASS "S N P B: four launches, each arm's settings in its score line, four warm-ups"
else
	res driver FAIL "rc=$abrc scores='$sc' warmups=$nw; see $H/ab1.out"
fi
FAKE_FAIL=N2 ab "$H/ab2" S N S >"$H/ab2.out" 2>&1
abrc=$?
if [ $abrc != 0 ] && grep -q 'STOP: run N2 is not a clean N run' "$H/ab2.out" && [ "$(wc -l <"$H/ab2/scores.txt")" -eq 2 ]; then
	res driver-stop PASS "a WATCHDOG line in run N2's report stops the series before launch 3"
else
	res driver-stop FAIL "rc=$abrc; see $H/ab2.out"
fi
cp "$R/tools/speed/wifi-stop.sh" "$H/ws.keep"
echo '# changed' >>"$R/tools/speed/wifi-stop.sh"
FAKE_TREE=$H/keep-tree
mkdir -p "$H/keep-tree/tools/speed"
cp "$H/ws.keep" "$H/keep-tree/tools/speed/wifi-stop.sh"
FAKE_SSH_DIR=$H/abrec FAKE_TREE=$H/keep-tree PATH=$H/abbin:$PATH D=$H O=$H/ab3 SETTLE=0 sh "$R/tools/speed/wifi-ab.sh" S >"$H/ab3.out" 2>&1
abrc=$?
cp "$H/ws.keep" "$R/tools/speed/wifi-stop.sh"
if [ $abrc != 0 ] && grep -q 'copy it first' "$H/ab3.out" && [ ! -e "$H/ab3/scores.txt" ]; then
	res driver-sha PASS "a Quadra copy of wifi-stop.sh that differs from the checkout's stops the driver before any launch"
else
	res driver-sha FAIL "rc=$abrc; see $H/ab3.out"
fi

# HOST_ONLY reruns the command-generation fixtures without booting QEMU.
if [ "${HOST_ONLY:-0}" = 1 ]; then
    echo "host tests: $fails failures"
    [ "$fails" = 0 ]
    exit $?
fi

# ------------------------------------------------------- QEMU side
cp "$here/wifi-stop.sh" "$here/wifi-stop-guest.sh" "$O/pack/"
(cd "$O/pack" && tar -cf "$O/disk.raw" wifi-stop.sh wifi-stop-guest.sh snap0.cmd snap1.cmd)
dd if=/dev/zero of="$O/disk.raw" bs=1048576 count=0 seek=8 2>/dev/null
tests="badargs stop watch term kill9 guardterm hup nostart lock snap mflag"
set --
for t in $tests; do
	set -- "$@" -c "sh /tmp/w/wifi-stop-guest.sh /tmp/w $t >/tmp/w/r.$t 2>&1; cat /tmp/w/r.$t"
done
cd "$repo" || exit 1
main=$(cd "$(git rev-parse --git-common-dir)/.." && pwd)
for d in "$repo" "$main"; do
	[ -n "${KERNEL:-}" ] || [ ! -f "$d/out/vmlinux" ] || KERNEL=$d/out/vmlinux
	[ -n "${INITRD:-}" ] || [ ! -f "$d/out/initramfs.cpio.gz" ] || INITRD=$d/out/initramfs.cpio.gz
done
echo "QEMU kernel ${KERNEL:?no out/vmlinux}, initrd ${INITRD:?no out/initramfs.cpio.gz}"
python3 scripts/qemu-test.py --ram "${RAM:-128}" --kernel "$KERNEL" --initrd "$INITRD" --out "$O/qemu" --disk "$O/disk.raw" --append rootshell --timeout 240 \
	-c 'mkdir -p /tmp/w && tar -xf /dev/sda -C /tmp/w && ls /tmp/w && uname -a' \
	-c 'echo "permit nopass mac as root" >>/etc/doas.conf; su mac -s /bin/sh -c "doas -n true" && echo doas-ok' \
	-c 'grep -E "timer|ESP" /proc/interrupts; busybox | head -1' \
	"$@" >"$O/qemu-run.out" 2>&1
tr -d '\r' <"$O/qemu/serial.log" >"$O/serial.txt"
for t in $tests; do
	r=$(grep "^RESULT $t " "$O/serial.txt" | tail -1)
	if [ -z "$r" ]; then
		echo "RESULT $t FAIL no result"
		fails=$((fails + 1))
	else
		echo "$r"
		case $r in *" PASS "*) ;; *) fails=$((fails + 1)) ;; esac
	fi
done
pgrep -f "qemu-system-m68k.*$O/qemu" >/dev/null && echo "WARNING: QEMU still running"
echo "wifi-stop-qemu: $fails failed; serial log $O/serial.txt"
[ "$fails" = 0 ]
