#!/bin/bash
# Prepare an app disk from the user's own System 7 image. The original
# applications and plug-ins on the console volume remain untouched.
set -euo pipefail
src=$1
out=$2
tmp=$(mktemp -d)
export HOME=$tmp
trap 'humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
tools/appmacs/mkappdisk.sh "$src" "$tmp/apps.dsk" ":Apple Extras:SimpleText"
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
mv "$tmp/apps.dsk" "$out"
