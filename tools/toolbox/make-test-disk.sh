#!/bin/bash
# Disk for tools/toolbox/qemu-test.py: a copy of the System 7.5.3 image with
# Linux Toolbox (and Linux Terminal) installed by scripts/install-mac-apps.sh,
# plus Note Pad in Startup Items so the clipboard test has a text window.
#   tools/toolbox/make-test-disk.sh [OUT.dsk]     (default out/rtb-test.dsk)
# images/system753.dsk itself is never written.
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-out/rtb-test.dsk}
scripts/install-mac-apps.sh --copy "$OUT"
TMP=$(mktemp -d)
trap 'humount >/dev/null 2>&1 || true; rm -rf "$TMP"' EXIT
hmount "$OUT" >/dev/null
hcopy -m ":System Folder:Apple Menu Items:Note Pad" "$TMP/notepad.bin"
hdel ":System Folder:Startup Items:Note Pad" 2>/dev/null || true
hcopy -m "$TMP/notepad.bin" ":System Folder:Startup Items:Note Pad"
hls -l ":System Folder:Startup Items"
humount >/dev/null
echo "test disk: $OUT"
