#!/bin/bash
# Build macrom-import (docs/universal-image.md, "Beta images without a ROM")
# with libhfs, after the m68k build has fetched and checked hfsutils.
#   macbox/romimport/build.sh HFSUTILS_DIR DEST [CC]
# CC defaults to the m68k cross compiler; the host test passes "gcc".
# libhfs's os/unix.c is left out: macrom-import has its own medium layer
# on a descriptor that root opened read-only.
set -euo pipefail
lib=$1/libhfs
dest=$2
cc=${3:-m68k-linux-gnu-gcc}
src=$(cd "$(dirname "$0")" && pwd)
flags=(-Os -fno-strict-aliasing -static -s)
[ "$cc" = m68k-linux-gnu-gcc ] && flags=(-m68030 "${flags[@]}")
cd "$lib"
"$cc" "${flags[@]}" -I. \
    -DSTDC_HEADERS -DHAVE_MKTIME -DHAVE_UNISTD_H -DHAVE_FCNTL_H \
    data.c block.c low.c medium.c file.c btree.c node.c record.c volume.c hfs.c version.c \
    "$src/macrom-import.c" "$src/../../tools/installer/core.c" -o "$dest"
