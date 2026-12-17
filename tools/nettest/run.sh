#!/bin/bash
# End-to-end Mac networking test in QEMU (see docs/networking.md).
#   tools/nettest/run.sh [OUTDIR]          default out/nettest-run
# Boots out/vmlinux + out/initramfs.cpio.gz with a COPY of the Mac disk that
# has NetTest in Startup Items (tools/nettest/make-disk.sh), made as
# OUTDIR/sys-net.dsk (so parallel runs don't share it; deleted at the end
# unless KEEP_DISK=1), with MACBOX_NET_TRACE=1 (TRACE=0 turns it off) so
# /var/log/macbox.log lists every frame. Linux runs listeners: 7777 answers
# NetTest's hello, 7778 receives its report, 7779/7780 bulk transfers.
# When the report arrives (or after WAIT_LOOPS x 5 s, default 96) the macbox
# log, the report and the frame counters are printed on the serial console
# (OUTDIR/serial.log) and here.
# Environment:
#   NET_APPEND   extra kernel command line (e.g. MACBOX_NET_TICKS=1)
#   QEMU_ARGS    extra QEMU arguments (e.g. "-icount shift=8" for a slow CPU)
#   GUEST_CMD    extra shell command run on the guest before the test
#                (e.g. a CPU hog: "nice -n 5 sh -c 'while :; do :; done' &")
#   INITRD       initramfs (default out/initramfs.cpio.gz)
# Exit status: 0 if the Mac's report reached Linux with 10/10 ping replies,
# the full 256 KB download and Linux received the full 256 KB upload;
# 1 otherwise. MIN_PINGS (default 10) lowers the ping threshold.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-out/nettest-run}
mkdir -p "$OUT"
DISK=$OUT/sys-net.dsk
tools/nettest/build.sh >/dev/null
DISK=$DISK tools/nettest/make-disk.sh 'hdel ":Shutdown Check"' >/dev/null
WAIT='for i in $(seq '${WAIT_LOOPS:-96}'); do [ -s /tmp/tcp7778.txt ] && grep -q "report to Linux" /tmp/tcp7778.txt && break; sleep 5; done; sleep 5'
# Cost of the idle TCP connection NetTest leaves open to 7781: per macbox
# thread, voluntary context switches (= wakeups) and CPU ticks over 30 s.
# Typed as a second line: busybox sh truncates very long command lines.
# (7781's nc reads a fifo the shell keeps open: with "sleep 900 |" as stdin
# busybox nc saw EOF early and closed its side.)
IDLE='P=$(pidof macbox); sleep 15; snap() { for t in /proc/$P/task/*; do echo "${t##*/}:$(cat $t/comm) $(grep ^voluntary_ctxt $t/status | cut -f2) $(cut -d" " -f14,15 $t/stat)"; done; }; snap > /tmp/s1; sleep 30; snap > /tmp/s2; echo "==idle TCP connection, 30 s: task wakeups utime stime"; paste /tmp/s1 /tmp/s2 | while read t v1 u1 s1 t2 v2 u2 s2; do echo "  task $t $((v2 - v1)) $((u2 - u1)) $((s2 - s1))"; done; netstat -tn 2>/dev/null | grep 7781 | sed "s/^/  Linux: /"; grep "TCP .*7781" /var/log/macbox.log | tail -4; echo "==e""nd"'
SHOW='kill -USR2 $(pidof macbox); sleep 2; echo ==macbox.log; grep -v "^  [ad][0-7] \|TCP 77[78][09] ->\|-> 77[78][09]$" /var/log/macbox.log; echo "(bulk-transfer frames traced: $(grep -c "TCP 77[78][09] ->\|-> 77[78][09]$" /var/log/macbox.log))"; echo ==7777; cat /tmp/tcp7777.txt; echo ==7778; cat /tmp/tcp7778.txt; echo "==7780 bytes received by Linux: $(wc -c < /tmp/tcp7780.bin)"; P=$(pidof macbox); for t in /proc/$P/task/*; do echo "  task ${t##*/} $(cat $t/comm) $(grep -E "^(SigBlk|voluntary_ctxt_switches)" $t/status | tr "\n\t" "  ")"; done; grep -E "^(VmPeak|VmSize|VmRSS|Threads)" /proc/$P/status | tr "\n\t" "  "; echo'
QARGS=()
for q in ${QEMU_ARGS:-}; do QARGS+=("--qemu-arg=$q"); done
CMDS=(-c '(echo "hello Mac, this is Linux $(uname -r)"; sleep 30) | nc -l -p 7777 > /tmp/tcp7777.txt 2>&1 &'
      -c 'sleep 900 | nc -l -p 7778 > /tmp/tcp7778.txt 2>&1 &'
      -c '(dd if=/dev/zero bs=1024 count=300 2>/dev/null; sleep 60) | nc -l -p 7779 > /dev/null 2>&1 &'
      -c 'sleep 900 | nc -l -p 7780 > /tmp/tcp7780.bin 2>/dev/null &'
      -c 'mkfifo /tmp/hold; nc -l -p 7781 < /tmp/hold > /dev/null 2>&1 & exec 7> /tmp/hold')
[ -n "${GUEST_CMD:-}" ] && CMDS+=(-c "$GUEST_CMD")
rc=0
python3 scripts/qemu-test.py --ram 128 --disk "$DISK" --initrd "${INITRD:-out/initramfs.cpio.gz}" \
    --append "macbox $([ "${TRACE:-1}" = 1 ] && echo MACBOX_NET_TRACE=1) ${NET_APPEND:-}" \
    --out "$OUT" --timeout 600 "${QARGS[@]+"${QARGS[@]}"}" "${CMDS[@]}" \
    --at "5:$WAIT; $SHOW" --at "6:$IDLE" --shots 120 --wait-for "==end" --wait-secs $((${WAIT_LOOPS:-96} * 5 + 300)) \
    >/dev/null 2>&1 || rc=$?
[ "${KEEP_DISK:-0}" = 1 ] || rm -f "$DISK" "$OUT/disk-overlay.qcow2"
sed -n '/^==macbox.log/,/^==end/p' "$OUT/serial.log" | tee "$OUT/result.txt"
echo "screenshots: $OUT/shot-120s.png $OUT/screen.png (at the end)"
# The report is the last thing NetTest sends; its first line is echoed in it
if ! sed -n '/^==7778/,/^==7780/p' "$OUT/result.txt" | grep -q "report to Linux"; then
    echo "FAIL: no report from the Mac (qemu-test.py exit $rc)"
    exit 1
fi
echo "summary:"
sed -n '/^==7778/,/^==7780/p' "$OUT/result.txt" | grep -E "replies|KB/s|ipctlGetAddr|example.com =|status line" | sed 's/^/  /'
grep -E "^==7780 bytes received" "$OUT/result.txt" | sed 's/^==/  /'
grep -E "rx gate:" "$OUT/result.txt" | tail -1 | sed 's/^ */  /'
fail=
pings=$(sed -n '/^==7778/,/^==7780/p' "$OUT/result.txt" | sed -n 's/.*ICMP echo [0-9.]*: \([0-9]*\)\/10 replies.*/\1/p' | head -1)
[ "${pings:-0}" -ge "${MIN_PINGS:-10}" ] || fail="$fail pings ${pings:-none}/10;"
down=$(sed -n '/^==7778/,/^==7780/p' "$OUT/result.txt" | sed -n 's/.*received \([0-9]*\) bytes in .* KB\/s.*/\1/p' | head -1)
# NetTest reads 4 KB at a time until it has 256 KB, so it may get a little more
[ "${down:-0}" -ge 262144 ] || fail="$fail download ${down:-none} bytes;"
up=$(sed -n 's/^==7780 bytes received by Linux: *\([0-9]*\).*/\1/p' "$OUT/result.txt" | head -1)
[ "${up:-0}" = 262144 ] || fail="$fail upload ${up:-none} bytes reached Linux;"
if [ -n "$fail" ]; then
    echo "FAIL:$fail (qemu-test.py exit $rc)"
    exit 1
fi
echo "PASS: report received, $pings/10 pings, download $down bytes, upload $up bytes (qemu-test.py exit $rc)"
