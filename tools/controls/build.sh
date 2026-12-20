#!/bin/bash
# Optional capture using Retro68, hfsutils and the current 68k initramfs.
# The HFS copy, toolchain output, and QEMU overlay are disposable.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/rom-check
work=$(mktemp -d "$PWD/out/rom-check/build.XXXXXXXX")
trap 'rm -rf -- "$work"' EXIT
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -o "$work/Controls.code.bin" tools/controls/capture.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy "$work/Controls.code.bin" -o "$work/Capture.bin" -t APPL -c MCtl
cp images/system753.dsk "$work/boot.dsk"
chmod u+w "$work/boot.dsk"
(
    export HOME="$work"
    hmount "$work/boot.dsk" >/dev/null
    trap 'humount' EXIT
    hcopy -m "$work/Capture.bin" ":System Folder:Startup Items:Capture Controls"
)
python3 tools/controls/capture.py "$work"
