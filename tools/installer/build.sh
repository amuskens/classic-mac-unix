#!/bin/bash
# Build Copland Installer (docs/installer.md) with Retro68 into
# out/installer/CoplandInstaller.bin (MacBinary, type APPL, creator CpIn),
# after running the host unit test of its Mac-free core (skip: NO_TEST=1).
# Emulator test: tools/installer/qemu-test.py.
# The code is plain 68000 code (Retro68's default) so that the "needs
# System 7" alert can appear on any Macintosh.
# -Wno-array-bounds: the low-memory globals (LMGetROMBase, LMGetDrvQHdr) are
# read at fixed addresses near zero, which GCC reports as out of bounds.
# The output differs from build to build (MacBinary carries the time); the
# binary is not committed.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
O=out/installer
mkdir -p "$O"
if [ "${NO_TEST:-0}" != 1 ]; then
    cc -Wall -Wextra -O1 -o "$O/test_core" tools/installer/test_core.c tools/installer/core.c
    "$O/test_core"
fi
"$R/bin/m68k-apple-macos-gcc" -Os -m68000 -Wall -Wno-multichar -Wno-array-bounds -ffunction-sections -Wl,-gc-sections \
    -o "$O/CoplandInstaller.code.bin" tools/installer/main.c tools/installer/core.c
"$R/bin/Rez" tools/installer/installer.r -I"$R/RIncludes" \
    --copy "$O/CoplandInstaller.code.bin" -o "$O/CoplandInstaller.bin" -t APPL -c CpIn
ls -l "$O/CoplandInstaller.bin"
