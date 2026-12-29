#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build copland-sig (docs/update-repo.md).
#   tools/update/build.sh [OUT]          host build, default out/update/copland-sig
#   CC=m68k-linux-gnu-gcc CFLAGS="-m68030 -Os -static -s" tools/update/build.sh OUT
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mc=$here/../../third_party/monocypher
out=${1:-$here/../../out/update/copland-sig}
mkdir -p "$(dirname "$out")"
${CC:-cc} ${CFLAGS:--O2} -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -I"$mc" \
    -o "$out" "$here/copland-sig.c" "$mc/monocypher.c" "$mc/monocypher-ed25519.c"
