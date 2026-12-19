#!/bin/bash
# App Mac test in QEMU (docs/app-macs.md). Makes the disks, then runs
# tools/appmacs/qemu-test.py (through HEAVY, a command prefix such as a
# limiter, when set).
#   tools/appmacs/run-test.sh [OUTDIR]          (default out/appmacs-test)
# out/appbase.dsk: images/system753.dsk with SimpleText copied into the
# System Folder (tools/appmacs/mkappdisk.sh); the test reads it through a
# qcow2 overlay and checks afterwards that nothing was written to it.
# out/appmacs/console.dsk: a 1 MB stand-in for the console Mac's disk (sda,
# what /etc/macbox/prefs names; no console Mac runs in the test).
set -euo pipefail
clean=${COPLAND_SYSTEM753:-out/system753}
cd "$(dirname "$0")/../.."
mkdir -p out/appmacs
if [ -z "${COPLAND_SYSTEM753:-}" ] && [ ! -d "$clean" ] &&
   { [ ! -f out/appbase.dsk ] || [ tools/appmacs/mkappdisk.sh -nt out/appbase.dsk ]; }; then
    tools/appmacs/mkappdisk.sh images/system753.dsk out/appbase.dsk ":Apple Extras:SimpleText"
fi
[ -f out/appmacs/console.dsk ] || dd if=/dev/zero of=out/appmacs/console.dsk bs=1024 count=1024 2>/dev/null
H=${HEAVY:-}
exec $H python3 tools/appmacs/qemu-test.py --out "${1:-out/appmacs-test}"
