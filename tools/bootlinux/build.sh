#!/bin/bash
# Build "Boot Linux" (Startup Items launcher for Penguin) with Retro68 into
# tools/bootlinux/BootLinux.bin (MacBinary, committed: the docker build has
# no Retro68). scripts/make-hda.sh copies it into the System Folder.
set -euo pipefail
cd "$(dirname "$0")"
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
"$R/bin/m68k-apple-macos-gcc" -Os -Wall -Wno-multichar -o "$tmp/code.bin" bootlinux.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy "$tmp/code.bin" -o BootLinux.bin -t APPL -c BtLx
ls -l BootLinux.bin
