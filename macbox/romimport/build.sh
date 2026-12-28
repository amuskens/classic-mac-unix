#!/bin/bash
# Build macrom-import (docs/universal-image.md, "Beta images without a ROM")
# with libhfs, after the m68k build has fetched and checked hfsutils.
#   macbox/romimport/build.sh HFSUTILS_DIR DEST [CC]
# CC: the static musl compiler of tools/accounts/build.sh in the image
# build (about 100 KB against 600 KB with static glibc, which matters in
# an initramfs), plain m68k-linux-gnu-gcc by default, "gcc" for the host
# test. libhfs's os/unix.c is left out: macrom-import has its own medium
# layer on a descriptor that root opened read-only.
set -euo pipefail
lib=$1/libhfs
dest=$2
cc=${3:-m68k-linux-gnu-gcc}
src=$(cd "$(dirname "$0")" && pwd)
flags=(-Os -fno-strict-aliasing -static -s)
[ "$cc" = gcc ] || flags=(-m68030 "${flags[@]}")
cd "$lib"
"$cc" "${flags[@]}" -I. \
    -DSTDC_HEADERS -DHAVE_MKTIME -DHAVE_UNISTD_H -DHAVE_FCNTL_H \
    data.c block.c low.c medium.c file.c btree.c node.c record.c volume.c hfs.c version.c \
    "$src/macrom-import.c" "$src/../../tools/installer/core.c" -o "$dest"
