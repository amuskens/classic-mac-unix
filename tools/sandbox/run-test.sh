#!/bin/bash
# Sandbox tests in QEMU (docs/sandbox.md). Makes the disks, then runs
# tools/sandbox/qemu-test.py through the shared limiter when HEAVY is set.
#   tools/sandbox/run-test.sh [OUTDIR]          two Macs, escapes, crash (default out/sandbox-test)
#   tools/sandbox/run-test.sh --measure OUTDIR [QEMU-TEST ARGS]   boot time and idle CPU
# Disk A: a copy of images/system753.dsk with Linux Terminal (Apple menu)
# and EscapeTest (Startup Items); disk B: images/system753.dsk itself through
# a qcow2 overlay; data.dsk: an 800 KB HFS volume "B Data" for Mac B.
# --measure: disk M, a copy with UnixTest in Startup Items.
# HEAVY: a command prefix for the QEMU run (e.g. a limiter: "python3 heavy.py --").
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p out/sandbox
tools/sandbox/escapetest/build.sh >/dev/null
tools/accounts/unixtest/build.sh >/dev/null
if [ ! -f out/sandbox/disk-a.dsk ] || [ out/sandbox/EscapeTest.bin -nt out/sandbox/disk-a.dsk ]; then
    scripts/install-mac-apps.sh --copy out/sandbox/disk-a.dsk >/dev/null
    export HOME=$PWD/out/sandbox/.hfshome; mkdir -p "$HOME"
    hmount out/sandbox/disk-a.dsk >/dev/null
    hdel ":Shutdown Check" 2>/dev/null || true
    hcopy -m out/sandbox/EscapeTest.bin ":System Folder:Startup Items:EscapeTest"
    humount >/dev/null
fi
if [ ! -f out/sandbox/disk-m.dsk ]; then
    cp images/system753.dsk out/sandbox/disk-m.dsk
    export HOME=$PWD/out/sandbox/.hfshome; mkdir -p "$HOME"
    hmount out/sandbox/disk-m.dsk >/dev/null
    hdel ":Shutdown Check" 2>/dev/null || true
    hcopy -m out/accounts/UnixTest.bin ":System Folder:Startup Items:UnixTest"
    humount >/dev/null
fi
if [ ! -f out/sandbox/data.dsk.gz.b64 ]; then
    dd if=/dev/zero of=out/sandbox/data.dsk bs=1024 count=800 2>/dev/null
    hformat -l "B Data" out/sandbox/data.dsk >/dev/null
    gzip -9c out/sandbox/data.dsk | base64 -b 76 > out/sandbox/data.dsk.gz.b64
fi
H=${HEAVY:-}
if [ "${1:-}" = --measure ]; then
    OUT=${2:?}; shift 2
    exec $H python3 tools/sandbox/qemu-test.py --measure --disk-a out/sandbox/disk-m.dsk --out "$OUT" "$@"
fi
exec $H python3 tools/sandbox/qemu-test.py --out "${1:-out/sandbox-test}"
