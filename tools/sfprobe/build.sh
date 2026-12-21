#!/bin/bash
# Build SF Probe, the native Standard File test application, with Retro68
# into out/sfprobe/SFProbe.bin (MacBinary). tools/desktop/file-dialog-test.py
# installs it in Startup Items of a copy of the System 7.5.3 disk.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
O=out/sfprobe
mkdir -p "$O"
"$R/bin/m68k-apple-macos-gcc" -O1 -Wall -Wno-multichar -Wno-pointer-sign -o "$O/SFProbe.code.bin" tools/sfprobe/main.c
"$R/bin/Rez" tools/sfprobe/sfprobe.r -I"$R/RIncludes" \
    --copy "$O/SFProbe.code.bin" -o "$O/SFProbe.bin" -t APPL -c SFPR
ls -l "$O/SFProbe.bin"
