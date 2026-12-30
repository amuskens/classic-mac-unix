#!/bin/bash
# Build the standalone File Manager diagnostic with an existing Retro68.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
O=out/hfs-file-probe
mkdir -p "$O"
"$R/bin/m68k-apple-macos-gcc" -O1 -Wall -Wextra -Wno-multichar -Wno-pointer-sign -Wno-array-bounds \
    -o "$O/HFSProbe.code.bin" tools/hfs-file-probe/main.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy "$O/HFSProbe.code.bin" -o "$O/HFSProbe.bin" -t APPL -c HFPr
ls -l "$O/HFSProbe.bin"
