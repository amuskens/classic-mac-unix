#!/bin/bash
# Add optional components from local Mac disks to a NEW private Finder base.
# Neither the originals nor the active overlays may be edited in place.
set -euo pipefail
cd "$(dirname "$0")/../.."
finder=${1:?Usage: compat753.sh FINDER.dsk DONOR.dsk NEW.dsk [classic|media]}
donor=${2:?Supply a System 7 disk containing Appearance and QuickTime}
dest=${3:?Choose a new output file}
mode=${4:-classic}
case "$mode" in classic|media) ;; *) echo "Choose classic or media" >&2; exit 1;; esac
[ ! -e "$dest" ] && [ ! -L "$dest" ] || { echo "Output already exists" >&2; exit 1; }
mkdir -p "$(dirname "$dest")"
tmp=$(mktemp -d "$dest.tmp.XXXXXX")
H() { HOME="$tmp" LC_ALL=C "$@"; }
trap 'H humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
cp "$donor" "$tmp/source.dsk"
cp "$finder" "$tmp/result.dsk"
chmod u+w "$tmp/"*.dsk
H hmount "$tmp/source.dsk"
extract() {
    H hcopy -m ":System Folder:$1:$2" "$tmp/$3.bin" 2>/dev/null ||
        H hcopy -m ":System Folder:$1 (Disabled):$2" "$tmp/$3.bin"
}
extract 'Control Panels' Appearance panel
extract Extensions 'Appearance Extension' appearance
extract Extensions 'QuickTime*' quicktime
if [ "$mode" = classic ]; then
    extract 'Control Panels' MacTCP tcp
    H hcopy -m ':System Folder:MacTCP DNR' "$tmp/dnr.bin"
fi
H humount
H hmount "$tmp/result.dsk"
H hcopy -m "$tmp/panel.bin" ':System Folder:Control Panels:'
H hcopy -m "$tmp/appearance.bin" ':System Folder:Extensions:'
H hcopy -m "$tmp/quicktime.bin" ':System Folder:Extensions:'
if [ "$mode" = classic ]; then
    H hdel ':System Folder:Control Panels:MacTCP'
    H hcopy -m "$tmp/tcp.bin" ':System Folder:Control Panels:'
    H hcopy -m "$tmp/dnr.bin" ':System Folder:'
fi
# Easy Install may omit an empty Startup Items directory.
H hls -1 ':System Folder:' | grep -Fx 'Startup Items' >/dev/null || H hmkdir ':System Folder:Startup Items'
H hls -1 : | grep -Fx 'MacBox Applications' >/dev/null || H hmkdir ':MacBox Applications'
H humount
python3 tools/appmacs/standard_fonts.py --install-from "${FONT_SOURCE:-$donor}" "$tmp/result.dsk"
HFS_HOME="$tmp" scripts/install-mac-apps.sh "$tmp/result.dsk"
chmod 0444 "$tmp/result.dsk"
ln "$tmp/result.dsk" "$dest"
