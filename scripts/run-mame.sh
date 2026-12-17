#!/bin/bash
# Run a 68k Mac in MAME, for testing NuBus/PDS card drivers (docs/cards.md).
#   scripts/run-mame.sh maciicx -nb9 cb264 -hard1 out/test.hda [other MAME options]
#   scripts/run-mame.sh macqd610 -hard1 out/test.hda
#   scripts/run-mame.sh --check maciicx -nb9 cb264    # only list missing ROMs
# ROMs come from images/mame/roms/<folder>/ (gitignored); MAME names the folders
# it tried for each missing file. Machine and card ROMs are copyrighted and are
# not downloaded by this project: copy in your own dumps.
set -uo pipefail
cd "$(dirname "$0")/.."
ROMS=images/mame/roms
check=0
[ "${1:-}" = --check ] && { check=1; shift; }
sys=${1:?usage: run-mame.sh [--check] SYSTEM [MAME options]}; shift
out=$(mame "$sys" -rompath "$ROMS" "$@" -video none -sound none -seconds_to_run 1 -nothrottle 2>&1)
mrc=$?
# MAME's other refusals (unknown system, slot option or card) are not ROM
# problems: report them instead of "All ROMs present".
# Only a non-zero exit is a refusal: a run that works may still print lines
# with "error" in them.
if [ "$mrc" -ne 0 ] && ! grep -q "NOT FOUND\|WRONG" <<<"$out"; then
    echo "MAME refused: $sys $* (exit $mrc)"
    head -5 <<<"$out" | sed 's/^/  /'
    exit 2
fi
if grep -q "NOT FOUND\|WRONG" <<<"$out"; then
    echo "Missing or wrong ROM files for: $sys $*"
    grep "NOT FOUND\|WRONG" <<<"$out" | sed "s|^|  |; s|(tried in \([^ )]*\)|(put it in $ROMS/\1/|"
    echo "Expected checksums: mame -listroms $sys (cards: mame -listroms <card device>)"
    exit 1
fi
[ $check = 1 ] && { echo "All ROMs present for: $sys $*"; exit 0; }
exec mame "$sys" -rompath "$ROMS" -window -skip_gameinfo "$@"
