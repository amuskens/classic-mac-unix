#!/bin/bash
# Make out/crashtest/sys-crash.dsk: a COPY of images/system753.dsk with
# Crasher in "System Folder:Startup Items". The original is never written.
# hfsutils keeps its current volume in $HOME/.hcwd: use a private HOME.
set -euo pipefail
cd "$(dirname "$0")/../.."
[ -f out/crashtest/Crasher.bin ] || tools/crashtest/build.sh
mkdir -p out/crashtest/home
cp images/system753.dsk out/crashtest/sys-crash.dsk
export HOME=$PWD/out/crashtest/home
hmount out/crashtest/sys-crash.dsk >/dev/null
hcopy -m out/crashtest/Crasher.bin ":System Folder:Startup Items:Crasher"
hls -l ":System Folder:Startup Items"
humount
