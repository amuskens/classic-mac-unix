#!/bin/bash
# Called from the m68k build after fetching and verifying hfsutils.
# Compile libhfs for the target directly. Its configure probes the build host.
set -euo pipefail
lib=$1/libhfs
dest=$2
src=$(cd "$(dirname "$0")" && pwd)
cd "$lib"
m68k-linux-gnu-gcc -m68030 -Os -fno-strict-aliasing -static -s -I. \
    -DSTDC_HEADERS -DHAVE_MKTIME -DHAVE_UNISTD_H -DHAVE_FCNTL_H \
    os/unix.c data.c block.c low.c medium.c file.c btree.c node.c record.c volume.c hfs.c version.c \
    "$src/macbox-folder.c" -o "$dest"
