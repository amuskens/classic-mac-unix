#!/bin/bash
# Make out/trapload/sys-load.dsk: a COPY of images/system753.dsk with TrapLoad
# in "System Folder:Startup Items". The original image is never written.
set -euo pipefail
cd "$(dirname "$0")/../.."
[ -f out/trapload/TrapLoad.bin ] || tools/trapload/build.sh
mkdir -p out/trapload
cp images/system753.dsk out/trapload/sys-load.dsk
hmount out/trapload/sys-load.dsk >/dev/null
hcopy -m out/trapload/TrapLoad.bin ":System Folder:Startup Items:TrapLoad"
hls -l ":System Folder:Startup Items"
humount
