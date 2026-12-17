#!/bin/bash
# Build TrapLoad with Retro68 into out/trapload/TrapLoad.bin (MacBinary).
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/trapload
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -Wno-array-bounds -o out/trapload/TrapLoad.code.bin tools/trapload/trapload.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy out/trapload/TrapLoad.code.bin -o out/trapload/TrapLoad.bin -t APPL -c MBTL
ls -l out/trapload/TrapLoad.bin
