#!/bin/bash
# Build Linux Terminal with Retro68 into out/terminal/LinuxTerminal.bin
# (MacBinary, creator LTRM) and run the host unit test of the VT100 core.
# Install it with scripts/install-mac-apps.sh.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
O=out/terminal
mkdir -p "$O"
# VT100 core unit test on the host (skip with NO_TEST=1)
if [ "${NO_TEST:-0}" != 1 ]; then
    cc -Wall -O1 -o "$O/test_vt" tools/terminal/test_vt.c tools/terminal/vt.c
    "$O/test_vt"
fi
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -Wno-multichar -Wno-array-bounds -ffunction-sections -Wl,-gc-sections \
    -o "$O/LinuxTerminal.code.bin" tools/terminal/main.c tools/terminal/vt.c tools/terminal/pty.c
"$R/bin/Rez" tools/terminal/terminal.r -I"$R/RIncludes" \
    --copy "$O/LinuxTerminal.code.bin" -o "$O/LinuxTerminal.bin" -t APPL -c LTRM
ls -l "$O/LinuxTerminal.bin"
