#!/bin/bash
# Install the apple-linux Mac applications into a Mac disk: Linux Terminal
# into "System Folder:Apple Menu Items" (the Apple menu), the Remote
# Toolbox agent Linux Toolbox into "System Folder:Startup Items" (starts
# with the Mac, runs in the background) and the System Folder (a private
# Mac's startup application instead of the Finder), and the PDF Printer driver into
# "System Folder:Extensions" (the Chooser lists it). Builds them first if
# needed (tools/terminal/build.sh, tools/toolbox/build.sh,
# tools/pdfprinter/build.sh).
#
#   scripts/install-mac-apps.sh                 # into the run-desktop.sh overlay
#                                               # (out/desktop-overlay.qcow2), keeping
#                                               # every change already made in it
#   scripts/install-mac-apps.sh --copy OUT.dsk  # a fresh copy of the base image + apps
#   scripts/install-mac-apps.sh IMAGE.dsk       # a raw HFS image you own, in place
#
# images/system753.dsk itself is never written. Stop QEMU first: the
# overlay is locked while it runs (qemu-img then refuses, nothing changes).
# Needs hfsutils (hmount/hcopy) and, for the overlay, qemu-img, qemu-io and python3.
# HFS_HOME: HOME for the hfsutils commands only (they keep their current
# volume in $HOME/.hcwd); scripts/make-hda.sh passes its own.
set -euo pipefail
cd "$(dirname "$0")/.."
BASE=${DISK:-images/system753.dsk}
OVL=${OVL:-out/desktop-overlay.qcow2}
APP=out/terminal/LinuxTerminal.bin
DEST=":System Folder:Apple Menu Items"
# Remote Toolbox agent (docs/remote-toolbox.md)
TBX=out/toolbox/LinuxToolbox.bin
TBX_DEST=":System Folder:Startup Items"
# PDF Printer, a Chooser printer driver (docs/pdf-printer.md)
PDF=out/pdfprinter/PDFPrinter.bin
PDF_DEST=":System Folder:Extensions"

[ -f "$APP" ] && [ "$APP" -nt tools/terminal/main.c ] && [ "$APP" -nt tools/terminal/vt.c ] ||
    tools/terminal/build.sh >/dev/null
[ -f "$TBX" ] && [ "$TBX" -nt tools/toolbox/main.c ] && [ "$TBX" -nt macbox/rtb_proto.h ] ||
    NO_TEST=1 tools/toolbox/build.sh >/dev/null
pdf_fresh() {
    local f
    [ -f "$PDF" ] || return 1
    for f in tools/pdfprinter/*.c tools/pdfprinter/*.h tools/pdfprinter/*.S tools/pdfprinter/*.r \
             tools/pdfprinter/*.py macbox/print_proto.h; do
        [ "$PDF" -nt "$f" ] || return 1
    done
}
pdf_fresh || NO_TEST=1 tools/pdfprinter/build.sh >/dev/null

H() { HOME=${HFS_HOME:-$HOME} "$@"; }
install_into() { # raw image
    local img=$1
    case "$(cd "$(dirname "$img")" && pwd -P)/$(basename "$img")" in
        "$(cd "$(dirname "$BASE")" && pwd -P)/$(basename "$BASE")")
            echo "refusing to modify the base image $BASE (use --copy)"; exit 1;;
    esac
    H hmount "$img" >/dev/null
    trap 'H humount >/dev/null 2>&1 || true' RETURN
    H hdel "$DEST:Linux Terminal" 2>/dev/null || true
    H hcopy -m "$APP" "$DEST:Linux Terminal"
    H hattrib -t APPL -c LTRM "$DEST:Linux Terminal"
    echo "installed Linux Terminal in $img:"
    H hls -l "$DEST" | grep -i "linux terminal"
    H hdel "$TBX_DEST:Linux Toolbox" 2>/dev/null || true
    H hcopy -m "$TBX" "$TBX_DEST:Linux Toolbox"
    H hattrib -t APPL -c LTBX "$TBX_DEST:Linux Toolbox"
    echo "installed Linux Toolbox in $img:"
    H hls -l "$TBX_DEST" | grep -i "linux toolbox"
    # A second copy in the System Folder: a private Mac (macbox-local) can
    # boot with it as the startup application instead of the Finder
    # (docs/app-macs.md). The Finder never launches it from there.
    H hdel ":System Folder:Linux Toolbox" 2>/dev/null || true
    H hcopy -m "$TBX" ":System Folder:Linux Toolbox"
    H hattrib -t APPL -c LTBX ":System Folder:Linux Toolbox"
    H hdel "$PDF_DEST:PDF Printer" 2>/dev/null || true
    H hcopy -m "$PDF" "$PDF_DEST:PDF Printer"
    H hattrib -t PRER -c CPDF "$PDF_DEST:PDF Printer"
    echo "installed PDF Printer in $img:"
    H hls -l "$PDF_DEST" | grep -i "pdf printer"
    H humount >/dev/null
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
        # The overlay is qcow2 on top of the base image, which hfsutils
        # cannot open. Flatten it to a temporary raw image, install there,
        # and write only the 64 KB clusters that changed back into the
        # overlay (qemu-io), so it keeps every earlier change and stays small.
        mkdir -p out
        TMP=out/.install-mac-apps.raw
        BEFORE=$BASE
        rm -f "$TMP" out/.install-mac-apps.before
        if [ -f "$OVL" ]; then
            BEFORE=out/.install-mac-apps.before
            qemu-img convert -O raw "$OVL" "$BEFORE"
        else
            BASE_ABS="$(cd "$(dirname "$BASE")" && pwd)/$(basename "$BASE")"
            qemu-img create -q -f qcow2 -F raw -b "$BASE_ABS" "$OVL"
        fi
        cp "$BEFORE" "$TMP"
        install_into "$TMP"
        python3 - "$BEFORE" "$TMP" "$OVL" <<'PY'
import os, subprocess, sys
before, after, ovl = sys.argv[1:4]
CH = 65536
cmds, chunks, off = [], [], 0
with open(before, "rb") as fa, open(after, "rb") as fb:
    while True:
        x, y = fa.read(CH), fb.read(CH)
        if not y:
            break
        if x != y:
            name = f"out/.install-mac-apps.{len(chunks)}"
            open(name, "wb").write(y)
            chunks.append(name)
            cmds += ["-c", f"write -q -s {name} {off} {len(y)}"]
        off += len(y)
try:
    if cmds:
        subprocess.run(["qemu-io", "-f", "qcow2"] + cmds + [ovl], check=True)
finally:
    for c in chunks:
        os.unlink(c)
print(f"{len(chunks)} changed 64 KB clusters written to {ovl}")
PY
        rm -f "$TMP" out/.install-mac-apps.before
        echo "updated $OVL (base $BASE); start it with scripts/run-desktop.sh"
        ;;
    *)
        install_into "$1"
        ;;
esac
