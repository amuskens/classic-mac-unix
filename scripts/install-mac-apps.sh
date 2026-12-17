#!/bin/bash
# Install the apple-linux Mac applications into a Mac disk: Linux Terminal
# into "System Folder:Apple Menu Items" (the Apple menu), and the Remote
# Toolbox agent Linux Toolbox into "System Folder:Startup Items" (starts
# with the Mac, runs in the background). Builds them first if needed
# (tools/terminal/build.sh, tools/toolbox/build.sh).
#
#   scripts/install-mac-apps.sh                 # into the run-desktop.sh overlay
#                                               # (out/desktop-overlay.qcow2), keeping
#                                               # every change already made in it
#   scripts/install-mac-apps.sh --copy OUT.dsk  # a fresh copy of the base image + apps
#   scripts/install-mac-apps.sh IMAGE.dsk       # a raw HFS image you own, in place
#
# images/system753.dsk itself is never written. Stop QEMU first: the
# overlay is locked while it runs (qemu-img then refuses, nothing changes).
# Needs hfsutils (hmount/hcopy) and, for the overlay, qemu-img.
set -euo pipefail
cd "$(dirname "$0")/.."
BASE=${DISK:-images/system753.dsk}
OVL=${OVL:-out/desktop-overlay.qcow2}
APP=out/terminal/LinuxTerminal.bin
DEST=":System Folder:Apple Menu Items"
# Remote Toolbox agent (docs/remote-toolbox.md)
TBX=out/toolbox/LinuxToolbox.bin
TBX_DEST=":System Folder:Startup Items"

[ -f "$APP" ] && [ "$APP" -nt tools/terminal/main.c ] && [ "$APP" -nt tools/terminal/vt.c ] ||
    tools/terminal/build.sh >/dev/null
[ -f "$TBX" ] && [ "$TBX" -nt tools/toolbox/main.c ] && [ "$TBX" -nt macbox/rtb_proto.h ] ||
    NO_TEST=1 tools/toolbox/build.sh >/dev/null

install_into() { # raw image
    local img=$1
    case "$(cd "$(dirname "$img")" && pwd -P)/$(basename "$img")" in
        "$(cd "$(dirname "$BASE")" && pwd -P)/$(basename "$BASE")")
            echo "refusing to modify the base image $BASE (use --copy)"; exit 1;;
    esac
    hmount "$img" >/dev/null
    trap 'humount >/dev/null 2>&1 || true' RETURN
    hdel "$DEST:Linux Terminal" 2>/dev/null || true
    hcopy -m "$APP" "$DEST:Linux Terminal"
    hattrib -t APPL -c LTRM "$DEST:Linux Terminal"
    echo "installed Linux Terminal in $img:"
    hls -l "$DEST" | grep -i "linux terminal"
    hdel "$TBX_DEST:Linux Toolbox" 2>/dev/null || true
    hcopy -m "$TBX" "$TBX_DEST:Linux Toolbox"
    hattrib -t APPL -c LTBX "$TBX_DEST:Linux Toolbox"
    echo "installed Linux Toolbox in $img:"
    hls -l "$TBX_DEST" | grep -i "linux toolbox"
    humount >/dev/null
    trap - RETURN
}

case "${1:-}" in
    --copy)
        OUT=${2:?usage: $0 --copy OUT.dsk}
        mkdir -p "$(dirname "$OUT")"
        cp "$BASE" "$OUT"
        install_into "$OUT"
        ;;
    "")
        # The overlay is qcow2 on top of the base image. Flatten it to a
        # temporary raw image, install there, then write a new overlay that
        # holds only the differences from the base (old changes + the app).
        mkdir -p out
        TMP=out/.install-mac-apps.raw
        rm -f "$TMP"
        if [ -f "$OVL" ]; then
            qemu-img convert -O raw "$OVL" "$TMP"
        else
            cp "$BASE" "$TMP"
        fi
        install_into "$TMP"
        qemu-img convert -O qcow2 -B "$PWD/$BASE" -F raw "$TMP" "$OVL.new"
        rm -f "$TMP"
        mv "$OVL.new" "$OVL"
        echo "updated $OVL (base $BASE); start it with scripts/run-desktop.sh"
        ;;
    *)
        install_into "$1"
        ;;
esac
