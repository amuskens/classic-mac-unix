#!/bin/bash
# Make out/net/sys-net.dsk: a COPY of images/system753.dsk with NetTest in
# "System Folder:Startup Items". The original image is never written.
#   tools/nettest/make-disk.sh [extra hfsutils commands run after mounting]
set -euo pipefail
cd "$(dirname "$0")/../.."
[ -f out/nettest/NetTest.bin ] || tools/nettest/build.sh
mkdir -p out/net
cp images/system753.dsk out/net/sys-net.dsk
hmount out/net/sys-net.dsk >/dev/null
hcopy -m out/nettest/NetTest.bin ":System Folder:Startup Items:NetTest"
for c in "$@"; do eval "$c"; done
hls -l ":System Folder:Startup Items"
humount
