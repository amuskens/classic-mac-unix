#!/bin/bash
# Working across Macs on the desktop, in QEMU: makes the disks, then runs
# tools/appmacs/across-test.py (through HEAVY, a command prefix such as a
# limiter, when set).
#   tools/appmacs/run-across-test.sh [OUTDIR] [PARTS]   (default out/across-test, switch,open)
#   tools/appmacs/run-across-test.sh --interactive   (manual session, temporary overlays)
# out/across-console.dsk: images/system753.dsk with Linux Toolbox in Startup
# Items (scripts/install-mac-apps.sh --copy), the console Mac's disk;
# out/appbase.dsk: the app base disk (tools/appmacs/mkappdisk.sh). The test
# reads both through qcow2 overlays.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p out
if [ "${1:-}" = --interactive ]; then
    shift
    session=$(mktemp -d out/across-demo.XXXXXX)
    trap 'rm -rf "$session"' EXIT
    scripts/install-mac-apps.sh --copy "$session/console.dsk"
    python3 scripts/mac-display-colors.py "$session/console.dsk" --colors --size 512x384
    tools/appmacs/mkfinderbase.sh images/system753.dsk "$session/apps.dsk" 800x600
    ${HEAVY:-} python3 tools/appmacs/across-test.py --interactive --finder --out "$session" \
        --disk "$session/console.dsk" --base "$session/apps.dsk" "$@"
    exit
fi
if [ ! -f out/appbase.dsk ] || [ images/system753.dsk -nt out/appbase.dsk ] || [ tools/appmacs/mkappdisk.sh -nt out/appbase.dsk ]; then
    tools/appmacs/mkappdisk.sh images/system753.dsk out/appbase.dsk ":Apple Extras:SimpleText"
fi
if [ ! -f out/across-console.dsk ] || [ tools/toolbox/main.c -nt out/across-console.dsk ] ||
   [ macbox/rtb_proto.h -nt out/across-console.dsk ] || [ images/system753.dsk -nt out/across-console.dsk ]; then
    rm -f out/across-console.dsk
    scripts/install-mac-apps.sh --copy out/across-console.dsk
fi
H=${HEAVY:-}
exec $H python3 tools/appmacs/across-test.py --out "${1:-out/across-test}" --parts "${2:-switch,open}"
