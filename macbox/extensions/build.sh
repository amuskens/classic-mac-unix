#!/bin/bash
# Build macbox-extensions (docs/control-panels.md, "Startup extensions")
# with libhfs, after the m68k build has fetched and checked hfsutils.
#   macbox/extensions/build.sh HFSUTILS_DIR DEST [CC]
# CC: the static musl compiler of tools/accounts/build.sh in the image
# build (about a fifth of the size of a static glibc program), plain
# m68k-linux-gnu-gcc by default, "gcc" for the host test.
# libhfs's os/unix.c is left out: the program has its own medium layer,
# the System 7 base on standard input with the user's overlay over it.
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
    "$src/macbox-extensions.c" -o "$dest"
