#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Host test of the memory chunk checks of patches/kernel/0202 (the header
# arch/m68k/mac/mac_memory.h it adds): RAM lost below chunk 0, a frame
# buffer inside a RAM chunk, the mac_ram= cap. Needs only a C compiler.
#   tools/mac-memory-test/run.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
D=out/mac-memory-test
mkdir -p "$D"
patch=$(ls patches/kernel/0202-*.patch)
# the header is a new file in the patch: its "+" lines up to the next file
awk '/^\+\+\+ b\/arch\/m68k\/mac\/mac_memory.h/ { on = 1; next }
     on && /^(--- |diff )/ { exit }
     on && /^@@/ { next }
     on { print substr($0, 2) }' "$patch" > "$D/mac_memory.h"
[ -s "$D/mac_memory.h" ] || { echo "no mac_memory.h in $patch" >&2; exit 1; }
cc=${CC:-cc}
for bits in -m32 ""; do
    [ -n "$bits" ] && ! echo 'int main(void){return 0;}' | $cc $bits -x c - -o "$D/probe" 2>/dev/null && continue
    $cc $bits -O1 -Wall -Wextra -Werror -DMAC_MEMORY_H="\"$PWD/$D/mac_memory.h\"" \
        -o "$D/mac-memory-test${bits}" tools/mac-memory-test/mac-memory-test.c
    "$D/mac-memory-test${bits}"
done
