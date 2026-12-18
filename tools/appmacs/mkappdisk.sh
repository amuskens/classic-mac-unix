#!/bin/bash
# mkappdisk.sh SYSTEM.dsk OUT.dsk APP-PATH...: make the frozen base disk for
# app Macs (docs/app-macs.md) from a System 7 disk image, on a build host
# with hfsutils. Each APP-PATH (an HFS path such as ":Apple Extras:SimpleText")
# is copied into the System Folder, where the Process Manager looks for the
# startup application. The invisible "Shutdown Check" file is removed, so a
# cold boot of an app Mac does not stop at "not shut down properly". The
# boot blocks still name the Finder: macbox puts the app's name in as the
# Mac reads them ("startupapp"). SYSTEM.dsk is only read.
#   tools/appmacs/mkappdisk.sh images/system753.dsk out/appbase.dsk ":Apple Extras:SimpleText"
set -euo pipefail
[ $# -ge 3 ] || { sed -n 2,10p "$0"; exit 2; }
src=$1 out=$2; shift 2
[ "$(cd "$(dirname "$src")" && pwd)/$(basename "$src")" != "$(cd "$(dirname "$out")" && pwd)/$(basename "$out")" ] || { echo "OUT must not be SYSTEM.dsk" >&2; exit 1; }
tmp=$(mktemp -d)
trap 'humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
export HOME=$tmp		# hfsutils keeps its "current volume" in ~/.hcwd
cp "$src" "$out.new"	# (macOS: cp -c clones)
chmod 644 "$out.new"
hmount "$out.new" > /dev/null
for app in "$@"; do
    name=${app##*:}
    hcopy -m "$app" "$tmp/app.bin"
    hcopy -m "$tmp/app.bin" ":System Folder:$name"
    rm -f "$tmp/app.bin"
    echo "copied $app to :System Folder:$name"
done
hdel ":Shutdown Check" 2>/dev/null && echo "removed :Shutdown Check" || true
hls -l ":System Folder" | grep " APPL/" || true
humount
mv "$out.new" "$out"
echo "made $out"
