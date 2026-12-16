#!/bin/bash
# Build NetTest (MacTCP smoke test) with Retro68 into out/nettest/NetTest.bin
# (MacBinary). Install on a COPY of the Mac disk with tools/nettest/make-disk.sh.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/nettest
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -o out/nettest/NetTest.code.bin tools/nettest/nettest.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy out/nettest/NetTest.code.bin -o out/nettest/NetTest.bin -t APPL -c MBNT
ls -l out/nettest/NetTest.bin
