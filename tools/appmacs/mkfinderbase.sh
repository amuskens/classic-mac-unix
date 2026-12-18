#!/bin/bash
# Prepare an app disk from the user's own System 7 image. The original
# applications and plug-ins on the console volume remain untouched.
set -euo pipefail
src=$1
out=$2
tmp=$(mktemp -d)
export RETRO68=${RETRO68:-$HOME/repo/toolchain/Retro68-build/toolchain}
export HOME=$tmp
trap 'humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
tools/appmacs/mkappdisk.sh "$src" "$tmp/apps.dsk" ":Apple Extras:SimpleText"
scripts/install-mac-apps.sh "$tmp/apps.dsk" >/dev/null
hmount "$tmp/apps.dsk" >/dev/null
folder=':Applications:Adobe Photoshop 3.0'
if hls -ld "$folder:Adobe Photoshop*" 2>/dev/null | grep -q 'APPL/8BIM'; then
    # bbShellName holds 15 characters. Move within this private image
    # so both forks, flags and the whole plug-in tree survive.
    hrename "$folder:Adobe Photoshop*" ':System Folder:Photoshop'
    if hls -d "$folder:Plug-ins" >/dev/null 2>&1; then
        hrename "$folder:Plug-ins" ':System Folder:Plug-ins'
    fi
    hls -l ':System Folder:Photoshop'
fi
humount
# System 7 defaults to grays when the display record does not match.
# Set the color flag on the disposable copy, including for indexed mode.
python3 scripts/mac-display-colors.py "$tmp/apps.dsk" --colors --size "${3:-800x600}"
mv "$tmp/apps.dsk" "$out"
