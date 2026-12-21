#!/bin/bash
# Build the PDF Printer driver with Retro68 into out/pdfprinter/PDFPrinter.bin
# (MacBinary, type PRER, creator CPDF) and run the host test of the macbox
# bridge's packets. Install it with scripts/install-mac-apps.sh.
# docs/pdf-printer.md.
#
# Each code resource (PDEF 0/4/5/7, DRVR -8192, PACK -4096) is one flat
# piece of position-independent code (-mpcrel), linked without Retro68's
# runtime: the Printing Manager may load, purge and move a PDEF between
# calls, so nothing in it may need relocating. The link is checked for
# absolute relocations.
set -euo pipefail
cd "$(dirname "$0")/../.."
R=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
S=tools/pdfprinter
O=out/pdfprinter
mkdir -p "$O/obj"
B=$R/bin/m68k-apple-macos

if [ "${NO_TEST:-0}" != 1 ]; then
    cc -Wall -O1 -o "$O/test_bridge" $S/test_bridge.c
    "$O/test_bridge"
fi

CFLAGS="-Os -m68020 -mpcrel -ffreestanding -fno-builtin -fno-tree-loop-distribute-patterns
        -fno-exceptions -fno-asynchronous-unwind-tables -ffunction-sections
        -Wall -Wno-multichar -Wno-array-bounds"
for f in common pdef_doc pdef_dlg pdef_gen; do
    $B-gcc $CFLAGS -c $S/$f.c -o "$O/obj/$f.o"
done

# link NAME ENTRY-DEFINE OBJECTS...: a flat binary $O/NAME.bin
link() {
    local name=$1 def=$2; shift 2
    $B-gcc -m68020 -D$def -c $S/${src:-entry.S} -o "$O/obj/entry_$name.o"
    $B-ld.real -T $S/pdef.ld --gc-sections -q -o "$O/obj/$name.elf" "$O/obj/entry_$name.o" "$@"
    # position independence: only PC-relative relocations may remain
    if $B-readelf -r "$O/obj/$name.elf" | grep -E 'R_68K_(32|16|8)[^A-Z]' | grep -v '^$'; then
        echo "$name: absolute relocations (above); it would break when the resource moves" >&2
        exit 1
    fi
    if [ -n "$($B-objdump -h "$O/obj/$name.elf" | awk '$2==".data" && $3!="00000000"')" ]; then
        echo "$name: has writable data" >&2
        exit 1
    fi
    $B-objcopy -O binary -j .text "$O/obj/$name.elf" "$O/$name.bin"
}
link pdef_doc PDEF_DOC "$O/obj/pdef_doc.o" "$O/obj/common.o"
link pdef_dlg PDEF_DLG "$O/obj/pdef_dlg.o" "$O/obj/common.o"
link pdef_pic PDEF_PIC "$O/obj/pdef_gen.o" "$O/obj/common.o"
link pdef_gen PDEF_GEN "$O/obj/pdef_gen.o" "$O/obj/common.o"
src=drvr.S link drvr DRVR
src=drvr.S link pack PACK

python3 $S/make-icon.py "$O/pdfprinter-icons.r"
(cd "$O" && "$R/bin/Rez" "$OLDPWD/$S/pdfprinter.r" -I"$R/RIncludes" -I"$PWD" \
    -o PDFPrinter.bin -t PRER -c CPDF)
ls -l $O/pdef_*.bin $O/drvr.bin $O/pack.bin $O/PDFPrinter.bin
