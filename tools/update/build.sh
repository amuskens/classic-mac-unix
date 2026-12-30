#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Build the update tools (docs/update-repo.md, docs/update-client.md).
#   tools/update/build.sh [OUT]       host copland-sig, default out/update/copland-sig
#   tools/update/build.sh --mac DIR [CC]
#                                     copland-sig and copland-slot for the Mac, into DIR
#                                     (scripts/build-in-container.sh: the static musl
#                                     compiler of tools/accounts/build.sh)
set -eu
here=$(cd "$(dirname "$0")" && pwd)
mc=$here/../../third_party/monocypher
desk=$here/../../desktop/src
if [ "${1:-}" = --mac ]; then
    dir=$2 cc=${3:-m68k-linux-gnu-gcc}
    flags="-m68030 -Os -static -s -std=c99 -D_GNU_SOURCE -Wall"
    mkdir -p "$dir"
    $cc $flags -I"$mc" -o "$dir/copland-sig" "$here/copland-sig.c" "$mc/monocypher.c" "$mc/monocypher-ed25519.c"
    $cc $flags -I"$desk" -o "$dir/copland-slot" "$here/copland-slot.c" "$desk/startup_media.c"
    exit 0
fi
out=${1:-$here/../../out/update/copland-sig}
mkdir -p "$(dirname "$out")"
${CC:-cc} ${CFLAGS:--O2} -std=c99 -D_POSIX_C_SOURCE=200809L -Wall -Wextra -I"$mc" \
    -o "$out" "$here/copland-sig.c" "$mc/monocypher.c" "$mc/monocypher-ed25519.c"
