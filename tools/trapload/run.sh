#!/bin/bash
# Trap-path benchmark in QEMU (see docs/kernel-personality.md).
#   tools/trapload/run.sh [OUTDIR] [extra kernel command line words]
#   tools/trapload/run.sh out/tl-fast
#   tools/trapload/run.sh out/tl-slow nomacpers      # force the SIGILL path
# Boots out/vmlinux + out/initramfs.cpio.gz with a COPY of the Mac disk that
# has TrapLoad in Startup Items, then mbload (rootfs/usr/bin) reports the time
# from macbox start to TrapLoad's launch, the rounds' wall/Mac time and
# macbox's user/sys CPU; the SIGUSR2 sampler gives the trap rates.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-out/trapload-run}; shift || true
[ -f out/trapload/sys-load.dsk ] || tools/trapload/make-disk.sh >/dev/null
SHOW='if mbload 400; then sleep 3; echo ==macbox.log; grep -v "^  [ad][0-7] " /var/log/macbox.log; else echo ==macbox.log; cat /var/log/macbox.log; fi; echo "==e""nd"'
# ICOUNT=N: QEMU -icount shift=N (guest timings independent of host load)
# rootshell: mbload reads /proc/PID/mem of macbox, which runs as the login
# user (not dumpable after the privilege drop): only root can read it
python3 scripts/qemu-test.py --ram 128 --disk out/trapload/sys-load.dsk --append "macbox rootshell $*" \
    --out "$OUT" --timeout 600 -c "sleep 1" ${ICOUNT:+--icount $ICOUNT} \
    --at "1:$SHOW" --wait-for "==end" >/dev/null 2>&1 || true
sed -n '/^mbload/,/^==end/p' "$OUT/serial.log"
echo "screen: $OUT/screen.png"
