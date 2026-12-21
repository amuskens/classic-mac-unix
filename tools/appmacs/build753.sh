#!/bin/bash
# Publish a fresh family of disks. Never change a live QEMU backing file.
set -euo pipefail
cd "$(dirname "$0")/../.."
src=${1:?Usage: tools/appmacs/build753.sh MINIMAL.dsk EXTRAS.dsk [OUTPUT_DIRECTORY]}
extras=${2:?Supply the Apple Easy Install disk with ImageWriter}
dest=${3:-out/system753}
# Apple components for the MacBox guests (docs/system753.md, "Component
# sets"). COMPONENTS=minimal builds the bare roles of earlier releases.
components=${COMPONENTS:-baseline}
case "$components" in minimal|baseline|standard) ;; *) echo "COMPONENTS must be minimal, baseline or standard" >&2; exit 1;; esac
[ ! -e "$dest" ] || { echo "Choose a fresh output directory to preserve $dest" >&2; exit 1; }
mkdir -p "$(dirname "$dest")"
tmp=$(mktemp -d "$dest.tmp.XXXXXX")
mkdir "$tmp/hfs"
H() { HOME="$tmp/hfs" "$@"; }
trap 'H humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
# hfsutils can update a mounted volume. Use a copy even for extraction.
cp "$extras" "$tmp/extras.dsk"
H hmount "$tmp/extras.dsk"
H hcopy -m ':System Folder:Extensions:Finder Scripting Extension' "$tmp/hfs/finder.bin"
H hcopy -m :SimpleText "$tmp/hfs/text.bin"
H hcopy -m ':System Folder:Control Panels:MacTCP' "$tmp/hfs/tcp.bin"
H hcopy -m ':System Folder:Extensions:ImageWriter' "$tmp/hfs/print.bin"
H humount
rm "$tmp/extras.dsk"
tools/appmacs/mkappdisk.sh --set minimal "$src" "$tmp/system.dsk"
# Keep the physical startup volume minimal. All guest roles inherit the
# Easy Install suitcases before any MacBox boots or saves a snapshot.
cp "$tmp/system.dsk" "$tmp/minimal.dsk"
python3 tools/appmacs/standard_fonts.py --install-from "$extras" "$tmp/minimal.dsk"
# Every guest role inherits the application set. Finder roles add theirs below.
tools/appmacs/components753.sh "$components" app "$extras" "$tmp/minimal.dsk"
cp "$tmp/minimal.dsk" "$tmp/console.dsk"
# SimpleText is also the default app snapshot test, launched by startupapp.
H hmount "$tmp/minimal.dsk"
H hcopy -m "$tmp/hfs/text.bin" ':System Folder:SimpleText'
H humount
for role in network printing; do
    cp "$tmp/minimal.dsk" "$tmp/$role.dsk"
    H hmount "$tmp/$role.dsk"
    if [ "$role" = network ]; then
        H hcopy -m "$tmp/hfs/tcp.bin" ':System Folder:Control Panels:MacTCP'
    else
        H hcopy -m "$tmp/hfs/print.bin" ':System Folder:Extensions:ImageWriter'
    fi
    H humount
done
# The console needs SimpleText at the existing shared-launch path.
H hmount "$tmp/console.dsk"
H hmkdir ':Apple Extras'
H hcopy -m "$tmp/hfs/text.bin" ':Apple Extras:SimpleText'
H humount
cp "$tmp/network.dsk" "$tmp/finder.dsk"
H hmount "$tmp/finder.dsk"
H hmkdir ":MacBox Applications"
H humount
for role in console finder; do
    # Finder must handle the Toolbox agent's open-document Apple events.
    H hmount "$tmp/$role.dsk"
    H hrename ':System Folder:Extensions (Disabled):ObjectSupportLib' ':System Folder:Extensions:ObjectSupportLib'
    H hcopy -m "$tmp/hfs/finder.bin" ':System Folder:Extensions:'
    H humount
    tools/appmacs/components753.sh "$components" finder "$extras" "$tmp/$role.dsk"
    HFS_HOME="$tmp/hfs" scripts/install-mac-apps.sh "$tmp/$role.dsk"
    size=512x384
    if [ "$role" = finder ]; then size=800x600; fi
    python3 scripts/mac-display-colors.py "$tmp/$role.dsk" --colors --size "$size"
done
rm -rf "$tmp/hfs"
shasum -a 256 "$src" "$extras" >"$tmp/source.sha256"
echo "$components" >"$tmp/components"
chmod 0444 "$tmp"/*.dsk
mv "$tmp" "$dest"
echo "Prepared System 7.5.3 disks in $dest ($components components)"
