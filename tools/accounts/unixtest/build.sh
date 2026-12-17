#!/bin/bash
# Build UnixTest with Retro68 into out/accounts/UnixTest.bin (MacBinary).
set -euo pipefail
cd "$(dirname "$0")/../../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
mkdir -p out/accounts
"$R/bin/m68k-apple-macos-gcc" -O2 -Wall -o out/accounts/UnixTest.code.bin tools/accounts/unixtest/unixtest.c
"$R/bin/Rez" "$R/RIncludes/Retro68APPL.r" -I"$R/RIncludes" \
    --copy out/accounts/UnixTest.code.bin -o out/accounts/UnixTest.bin -t APPL -c MBUX
ls -l out/accounts/UnixTest.bin
