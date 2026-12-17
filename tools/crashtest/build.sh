#!/bin/bash
# Build Crasher with Retro68 into out/crashtest/Crasher.bin (MacBinary).
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/crashtest
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -Wno-array-bounds -o out/crashtest/Crasher.code.bin tools/crashtest/crasher.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy out/crashtest/Crasher.code.bin -o out/crashtest/Crasher.bin -t APPL -c MBCR
ls -l out/crashtest/Crasher.bin
