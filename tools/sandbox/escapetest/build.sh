#!/bin/bash
# Build EscapeTest with Retro68 into out/sandbox/EscapeTest.bin (MacBinary).
set -euo pipefail
cd "$(dirname "$0")/../../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/sandbox
"$R/bin/m68k-apple-macos-gcc" -O1 -Wall -Wno-pointer-to-int-cast -Wno-int-conversion -o out/sandbox/EscapeTest.code.bin tools/sandbox/escapetest/escapetest.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy out/sandbox/EscapeTest.code.bin -o out/sandbox/EscapeTest.bin -t APPL -c MBES
ls -l out/sandbox/EscapeTest.bin
