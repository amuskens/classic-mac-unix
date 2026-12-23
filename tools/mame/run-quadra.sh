#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run a Copland disk image on MAME's Quadra 610 (macqd610, 68040), as a second
# 68040 emulator beside QEMU q800. See docs/mame-quadra.md.
#
#   tools/mame/run-quadra.sh [options] [DISK.hda]
#
#   DISK              raw SCSI disk image (default out/quadra-hda-main/HD30_512.hda).
#                     It is never written: MAME runs on a copy-on-write clone
#                     (cp -c on APFS) in $WORK/disks/, made fresh unless --keep.
#   --machine SET     MAME set (default macqd610; macqd650, macqd800, macct610,
#                     macct650 use the same ROMs)
#   --ram SIZE        RAM, MAME syntax (default 64M; 8M ... 640M)
#   --seconds N       stop after N emulated seconds (default: run until closed)
#   --nothrottle      run as fast as the host allows (tests; uses a whole core)
#   --snap N          save a screen snapshot every N emulated seconds
#   --pc N            print the 68040 PC every N emulated seconds
#   --serial FILE     connect the modem port (Linux ttyS0) to FILE through a
#                     null modem (MAME bitbanger)
#   --chd             convert the clone to CHD (chdman createhd) instead of
#                     passing the raw image (slow: a whole-disk read and write)
#   --keep            reuse the existing clone instead of making a fresh one
#   --stub-adb        no ADB transceiver ROM: use a blank stand-in and release
#                     the ROM's ADB wait loop from Lua. Debugging only: it
#                     does not get to the Happy Mac (docs/mame-quadra.md).
#   --check           set up the ROM path and disk, print the MAME command, stop
#   --low-power       run under taskpolicy -b and nice 20 (on battery)
#   -- ARGS           pass the remaining ARGS to MAME
#
# ROMs: the Quadra ROM (F1ACAD13) comes from images/quadra.rom or
# "$IMAGES"/mame/roms/macqd610/; the ADB transceiver ROM 342s0440-b.bin (1 KB,
# a PIC1654S dump) from "$IMAGES"/mame/roms/{macqd610,macqd800,adbmodem}/ or
# $WORK/roms/macqd800/. Nothing is downloaded. The ROM path is built under
# $WORK (default ~/copland-test/mame), outside the repository, from symlinks.
set -euo pipefail
cd "$(dirname "$0")/../.."
ROOT=$PWD
WORK=${COPLAND_MAME_WORK:-$HOME/copland-test/mame}
# images/ and out/ are gitignored: in a worktree, use the main checkout's.
MAIN=$(cd "$(git rev-parse --git-common-dir 2>/dev/null || echo .git)/.." 2>/dev/null && pwd -P || echo "$ROOT")
IMAGES=$ROOT/images
[ -d "$IMAGES" ] || IMAGES=$MAIN/images

machine=macqd610 ram=64M seconds="" nothrottle=0 snap=0 pc=0 serial=""
chd=0 keep=0 stub=0 check=0 lowpower=0 disk="" extra=()
while [ $# -gt 0 ]; do
    case $1 in
    --machine) machine=$2; shift 2 ;;
    --ram) ram=$2; shift 2 ;;
    --seconds) seconds=$2; shift 2 ;;
    --nothrottle) nothrottle=1; shift ;;
    --snap) snap=$2; shift 2 ;;
    --pc) pc=$2; shift 2 ;;
    --serial) serial=$2; shift 2 ;;
    --chd) chd=1; shift ;;
    --keep) keep=1; shift ;;
    --stub-adb) stub=1; shift ;;
    --check) check=1; shift ;;
    --low-power) lowpower=1; shift ;;
    --) shift; extra=("$@"); break ;;
    -h|--help) sed -n '3,36p' "$0"; exit 0 ;;
    -*) echo "run-quadra: unknown option $1" >&2; exit 2 ;;
    *) disk=$1; shift ;;
    esac
done
case $machine in
macqd610|macqd650|macqd800|macct610|macct650) ;;
*) echo "run-quadra: $machine is not a Quadra 610/650/800 or Centris 610/650 set" >&2; exit 2 ;;
esac
if [ -z "$disk" ]; then
    disk=out/quadra-hda-main/HD30_512.hda
    [ -f "$disk" ] || disk=$MAIN/$disk
fi
command -v mame >/dev/null || { echo "run-quadra: no mame (brew install mame)" >&2; exit 1; }

crc32() { python3 -I -c 'import sys,zlib; print("%08x" % zlib.crc32(open(sys.argv[1],"rb").read()))' "$1"; }

# The macqd610 family's parent set is macqd800: MAME looks in both folders.
romdir=$WORK/roms/macqd800
mkdir -p "$romdir"
find_rom() {    # NAME CRC CANDIDATE... -> link the first match into $romdir
    local name=$1 want=$2 f
    shift 2
    for f in "$@"; do
        [ -f "$f" ] || continue
        if [ "$(crc32 "$f")" = "$want" ]; then
            [ "$f" -ef "$romdir/$name" ] || ln -sf "$(cd "$(dirname "$f")" && pwd -P)/$(basename "$f")" "$romdir/$name"
            return 0
        fi
    done
    return 1
}
find_rom f1acad13.rom 4e70e3c0 "$romdir/f1acad13.rom" "$IMAGES/quadra.rom" \
        "$IMAGES"/mame/roms/macqd610/f1acad13.rom "$IMAGES"/mame/roms/macqd800/f1acad13.rom || {
    echo "run-quadra: no Quadra 610/650/800 ROM (F1ACAD13, CRC 4e70e3c0) in images/" >&2
    exit 1
}
# The second ROM in the set (F1A6F343, an earlier revision) is only needed
# for MAME's set to be complete; it is not used when F1ACAD13 is the BIOS.
find_rom f1a6f343.rom 3318a935 "$romdir/f1a6f343.rom" \
        "$IMAGES"/mame/roms/macqd610/f1a6f343.rom "$IMAGES"/mame/roms/macqd800/f1a6f343.rom || true

rompath=$WORK/roms
if ! find_rom 342s0440-b.bin cffb33eb "$romdir/342s0440-b.bin" \
        "$IMAGES"/mame/roms/macqd610/342s0440-b.bin "$IMAGES"/mame/roms/macqd800/342s0440-b.bin \
        "$IMAGES"/mame/roms/adbmodem/342s0440-b.bin; then
    if [ $stub = 0 ]; then
        cat >&2 <<EOF
run-quadra: no ADB transceiver ROM 342s0440-b.bin (1 KB, CRC cffb33eb).
MAME will not start a 68040 Mac without it, and this project does not
download it. Put your own copy in $IMAGES/mame/roms/macqd610/ (gitignored),
or use --stub-adb for a run that stops in the ROM's ADB start-up.
EOF
        exit 1
    fi
    # A blank stand-in, in a separate folder after the real one so that a
    # real dump always wins. MAME warns "WRONG CHECKSUMS" and runs; the PIC
    # then executes NOPs and never answers the VIA.
    mkdir -p "$WORK/stub/macqd800"
    [ -s "$WORK/stub/macqd800/342s0440-b.bin" ] ||
        head -c 1024 /dev/zero >"$WORK/stub/macqd800/342s0440-b.bin"
    rompath="$rompath;$WORK/stub"
fi

[ -f "$disk" ] || { echo "run-quadra: no disk $disk" >&2; exit 1; }
mkdir -p "$WORK/disks" "$WORK/state"
base=$(basename "$disk"); base=${base%.*}
clone=$WORK/disks/$base-work.hd
if [ $keep = 0 ] || [ ! -f "$clone" ]; then
    rm -f "$clone" "$WORK/disks/$base-work.chd"
    cp -c "$disk" "$clone" 2>/dev/null || cp "$disk" "$clone"
fi
hd=$clone
if [ $chd = 1 ]; then
    hd=$WORK/disks/$base-work.chd
    [ -f "$hd" ] || chdman createhd -i "$clone" -o "$hd" -c none
fi

args=("$machine" -rompath "$rompath" -ramsize "$ram"
      -scsi:0 harddisk -hard1 "$hd"
      -window -skip_gameinfo -sound none
      -nvram_directory "$WORK/state/nvram" -cfg_directory "$WORK/state/cfg"
      -snapshot_directory "$WORK/snap" -snapname '%g/%i')
[ -n "$seconds" ] && args+=(-seconds_to_run "$seconds")
[ $nothrottle = 1 ] && args+=(-nothrottle)
if [ -n "$serial" ]; then
    : >"$serial"   # MAME opens the bitbanger file for update: it must exist
    args+=(-modem null_modem -bitb1 "$serial")
fi
if [ "$snap" != 0 ] || [ "$pc" != 0 ] || [ $stub = 1 ]; then
    args+=(-autoboot_script "$ROOT/tools/mame/boot.lua")
fi
args+=(${extra[@]+"${extra[@]}"})

export SNAP_EVERY=$snap PC_EVERY=$pc ADB_KICK=$stub
echo "mame ${args[*]}"
[ $check = 1 ] && exit 0
if [ $lowpower = 1 ]; then
    exec taskpolicy -b nice -n 20 mame "${args[@]}"
fi
exec mame "${args[@]}"
