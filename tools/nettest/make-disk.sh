#!/bin/bash
# Make a COPY of images/system753.dsk with NetTest in
# "System Folder:Startup Items". The original image is never written.
#   [DISK=out/net/sys-net.dsk] tools/nettest/make-disk.sh [extra hfsutils commands run after mounting]
# hfsutils keeps its "current volume" in $HOME/.hcwd, so HOME points at a
# directory next to the disk: parallel runs with different DISKs don't collide.
set -euo pipefail
cd "$(dirname "$0")/../.."
DISK=${DISK:-out/net/sys-net.dsk}
[ -f out/nettest/NetTest.bin ] || tools/nettest/build.sh
mkdir -p "$(dirname "$DISK")" "$DISK.hfshome"
cp images/system753.dsk "$DISK"
export HOME="$(cd "$(dirname "$DISK")" && pwd)/$(basename "$DISK").hfshome"	# DISK may be absolute
hmount "$DISK" >/dev/null
hcopy -m out/nettest/NetTest.bin ":System Folder:Startup Items:NetTest"
for c in "$@"; do eval "$c"; done
hls -l ":System Folder:Startup Items"
humount
rm -rf "$HOME"
