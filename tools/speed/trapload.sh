#!/bin/bash
# TrapLoad run for the 68030 speed work (docs/performance-030.md). Like
# tools/trapload/run.sh, plus: a chosen kernel/initramfs, MACBOX_* words on
# the kernel command line, and the MACBOX_PROFILE dumps copied to the log.
#   tools/speed/trapload.sh OUTDIR [kernel command line words...]
# Environment: ICOUNT (default 6), INITRD, KERNEL, TIMEOUT (mbload, s).
# Prints the mbload lines; OUTDIR/serial.log has everything, including the
# profile dumps (between "==prof N" lines) when MACBOX_PROFILE=1 is given.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=$1; shift
mkdir -p "$OUT"
[ -f out/trapload/sys-load.dsk ] || { echo "run tools/trapload/make-disk.sh first"; exit 1; }
# The serial login can beat the MacBox supervisor to the first process.
READY='for i in 1 2 3 4 5; do macbox-pid >/dev/null && break; sleep 1; done'
SHOW="$READY; "'if mbload '${TIMEOUT:-600}'; then sleep 3; fi; echo ==macbox.log; grep -v "^  [ad][0-7] " /var/log/macbox.log; for f in /var/log/macbox.prof.* /home/*/macbox.prof.*; do [ -f $f ] && { echo "==prof $f"; cat $f; }; done; echo "==e""nd"'
# rootshell: mbload reads /proc/PID/mem of macbox, which runs as the login
# user (not dumpable after the privilege drop): only root can read it
python3 scripts/qemu-test.py --ram 128 --disk out/trapload/sys-load.dsk --append "macbox rootshell $*" \
    --kernel "${KERNEL:-out/vmlinux}" --initrd "${INITRD:-out/initramfs.cpio.gz}" \
    --out "$OUT" --timeout 600 -c "sleep 1" --icount "${ICOUNT:-6}" \
    --at "1:$SHOW" --wait-for "==end" --wait-secs 3000 >/dev/null 2>&1 || true
rm -f "$OUT/disk-overlay.qcow2"
grep -a "^mbload" "$OUT/serial.log" || echo "no mbload result (see $OUT/serial.log)"
grep -aq '^mbload: rounds:' "$OUT/serial.log" || exit 1
grep -a "kernel personality (\|per second" "$OUT/serial.log" | tail -4
