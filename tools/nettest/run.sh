#!/bin/bash
# End-to-end Mac networking test in QEMU (see docs/networking.md).
#   tools/nettest/run.sh [OUTDIR]          default out/nettest-run
# Boots out/vmlinux + out/initramfs.cpio.gz with a COPY of the Mac disk that
# has NetTest in Startup Items (tools/nettest/make-disk.sh), with
# MACBOX_NET_TRACE=1 (TRACE=0 turns it off) so /var/log/macbox.log lists every frame. Linux runs
# two listeners: 7777 answers NetTest's hello, 7778 receives its report.
# When the report arrives (or after ~8 min) the macbox log, the report and
# the frame counters are printed on the serial console (OUTDIR/serial.log).
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-out/nettest-run}
tools/nettest/build.sh >/dev/null
tools/nettest/make-disk.sh 'hdel ":Shutdown Check"' >/dev/null
WAIT='for i in $(seq 96); do [ -s /tmp/tcp7778.txt ] && grep -q "report to Linux" /tmp/tcp7778.txt && break; sleep 5; done; sleep 5'
SHOW='kill -USR2 $(pidof macbox); sleep 2; echo ==macbox.log; grep -v "^  [ad][0-7] \|^   [0-9a-f]\|TCP 77[78][09] ->\|-> 77[78][09]$" /var/log/macbox.log; echo "(bulk-transfer frames traced: $(grep -c "TCP 77[78][09] ->\|-> 77[78][09]$" /var/log/macbox.log))"; echo ==7777; cat /tmp/tcp7777.txt; echo ==7778; cat /tmp/tcp7778.txt; echo "==7780 bytes received by Linux: $(wc -c < /tmp/tcp7780.bin)"; P=$(pidof macbox); for t in /proc/$P/task/*; do echo "  task ${t##*/} $(grep -E "^(SigBlk|voluntary_ctxt_switches)" $t/status | tr "\n\t" "  ")"; done; echo "==e""nd"'
python3 scripts/qemu-test.py --ram 128 --disk out/net/sys-net.dsk --append "macbox $([ "${TRACE:-1}" = 1 ] && echo MACBOX_NET_TRACE=1) ${NET_APPEND:-}" \
    --out "$OUT" --timeout 300 \
    -c '(echo "hello Mac, this is Linux $(uname -r)"; sleep 30) | nc -l -p 7777 > /tmp/tcp7777.txt 2>&1 &' \
    -c 'sleep 900 | nc -l -p 7778 > /tmp/tcp7778.txt 2>&1 &' \
    -c '(dd if=/dev/zero bs=1024 count=300 2>/dev/null; sleep 60) | nc -l -p 7779 > /dev/null 2>&1 &' \
    -c 'sleep 900 | nc -l -p 7780 > /tmp/tcp7780.bin 2>/dev/null &' \
    --at "5:$WAIT; $SHOW" --shots 120 --wait-for "==end" >/dev/null 2>&1 || true
sed -n '/^==macbox.log/,/^==end/p' "$OUT/serial.log"
echo "screenshots: $OUT/shot-120s.png $OUT/screen.png (at the end)"
