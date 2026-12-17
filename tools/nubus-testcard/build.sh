#!/bin/bash
# Build the test card's declaration ROM: out/nubus-testcard.rom
# (a QEMU nubus-macfb card with its own classic Mac OS video driver).
#   tools/nubus-testcard/build.sh
# Runs the m68k cross compiler from the apple-linux-build docker image.
set -euo pipefail
cd "$(dirname "$0")/../.."
mkdir -p out/nubus-testcard
docker run --rm -e DRVFLAGS -v "$PWD":/src -w /src/tools/nubus-testcard apple-linux-build bash -c '
set -e
O=/src/out/nubus-testcard
CF="-m68020 -Os -mpcrel -ffreestanding -fno-builtin -nostdlib -fno-jump-tables -fomit-frame-pointer -fno-tree-loop-distribute-patterns -Wall -Wno-array-bounds -Werror"
m68k-linux-gnu-gcc $CF ${DRVFLAGS:-} -c driver.c -o $O/driver.o
m68k-linux-gnu-gcc -m68020 ${DRVFLAGS:-} -c glue.S -o $O/glue.o
m68k-linux-gnu-ld -T driver.ld -o $O/driver.elf $O/glue.o $O/driver.o
# Any relocation left in the image would break when the Slot Manager copies it
m68k-linux-gnu-ld -T driver.ld -r -o $O/driver-r.o $O/glue.o $O/driver.o
if m68k-linux-gnu-objdump -r $O/driver-r.o | grep -E "R_68K_32\b" ; then echo "absolute relocations in the driver" >&2; exit 1; fi
m68k-linux-gnu-objcopy -O binary $O/driver.elf $O/driver.bin
m68k-linux-gnu-objdump -d $O/driver.elf > $O/driver.dis
'
python3 tools/nubus-testcard/mkrom.py out/nubus-testcard/driver.bin "${1:-out/nubus-testcard.rom}"
