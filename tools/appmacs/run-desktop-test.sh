#!/bin/bash
# App Macs in desktop windows, in QEMU (docs/app-macs.md): makes the app
# base disk (as run-test.sh), then runs tools/appmacs/desktop-test.py
# (through HEAVY, a command prefix such as a limiter, when set).
#   tools/appmacs/run-desktop-test.sh [OUTDIR]   (default out/appmacs-desktop)
# The console Mac runs on a qcow2 overlay of images/system753.dsk; the app
# base disk out/appbase.dsk is read through an overlay as well.
set -euo pipefail
clean=${COPLAND_SYSTEM753:-out/system753}
cd "$(dirname "$0")/../.."
if [ -z "${COPLAND_SYSTEM753:-}" ] && [ ! -d "$clean" ] &&
   { [ ! -f out/appbase.dsk ] || [ tools/appmacs/mkappdisk.sh -nt out/appbase.dsk ]; }; then
    tools/appmacs/mkappdisk.sh images/system753.dsk out/appbase.dsk ":Apple Extras:SimpleText"
fi
H=${HEAVY:-}
exec $H python3 tools/appmacs/desktop-test.py --out "${1:-out/appmacs-desktop}"
