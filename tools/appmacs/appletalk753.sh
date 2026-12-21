#!/bin/bash
# appletalk753.sh DISK.dsk EASY.dsk PRINTING.dsk: add AppleTalk printing to a
# private build copy of a MacBox System 7.5.3 disk (docs/appletalk.md):
#
#   from EASY      (your Easy Install donor, out/install753/extras.dsk):
#                  Extensions:EtherTalk Phase 2 and Control Panels:Network,
#                  classic AppleTalk's Ethernet link and its selector, and
#                  the Chooser (Apple Menu Items) if the disk has none
#   from PRINTING  (a local disk with Apple's printing software, such as
#                  images/system753.dsk): Extensions:LaserWriter 8,
#                  PrintMonitor and the LaserWriter 16/600 PS description
#                  in Extensions:Printer Descriptions
#
# Each item is taken from the donor's folder or its "(Disabled)" twin.
# Nothing is downloaded: without the files on your own disks this fails.
# Both donors are only read, through copies. DISK is changed in place and
# only when every step has succeeded, so pass a staging copy and never a
# base that a Mac, snapshot or overlay already uses.
set -euo pipefail
[ $# -eq 3 ] || { sed -n 2,18p "$0" >&2; exit 2; }
disk=$1 easy=$2 printing=$3
for f in "$disk" "$easy" "$printing"; do [ -f "$f" ] || { echo "appletalk753: no $f" >&2; exit 1; }; done
[ -w "$disk" ] || { echo "appletalk753: $disk is not writable (use a staging copy)" >&2; exit 1; }

tmp=$(mktemp -d)
H() { HOME="$tmp" LC_ALL=C "$@"; }
trap 'H humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
has() { H hls -d "$1" 2>/dev/null | grep -q .; }

# DONOR|FOLDER|NAME, FOLDER relative to the System Folder
items=(
    "easy|Extensions|EtherTalk Phase 2"
    "easy|Control Panels|Network"
    "easy|Apple Menu Items|Chooser"
    "printing|Extensions|LaserWriter 8"
    "printing|Extensions|PrintMonitor"
    "printing|Extensions:Printer Descriptions|LaserWriter 16/600 PS"
)

n=0
for d in easy printing; do
    src=$easy; [ $d = printing ] && src=$printing
    cp -c "$src" "$tmp/donor.dsk" 2>/dev/null || cp "$src" "$tmp/donor.dsk"
    chmod u+w "$tmp/donor.dsk"
    H hmount "$tmp/donor.dsk" >/dev/null
    for item in "${items[@]}"; do
        [ "${item%%|*}" = $d ] || continue
        rest=${item#*|}; folder=${rest%%|*}; name=${rest#*|}
        top=${folder%%:*}; sub=${folder#"$top"}
        found=
        for f in ":System Folder:$top$sub:$name" ":System Folder:$top (Disabled)$sub:$name"; do
            if has "$f"; then found=$f; break; fi
        done
        [ -n "$found" ] || { echo "appletalk753: $name is not on $src" >&2; exit 1; }
        n=$((n + 1))
        H hcopy -m "$found" "$tmp/$n.bin"
        printf '%s\t%s\t%s\n' "$n" "$folder" "$name" >> "$tmp/plan"
    done
    H humount >/dev/null
    rm -f "$tmp/donor.dsk"
done

work="$tmp/work.dsk"
cp -c "$disk" "$work" 2>/dev/null || cp "$disk" "$work"
chmod u+w "$work"
H hmount "$work" >/dev/null
while IFS=$'\t' read -r i folder name; do
    path=":System Folder"
    IFS=: read -ra parts <<< "$folder"
    for p in "${parts[@]}"; do
        path="$path:$p"
        has "$path" || H hmkdir "$path"
    done
    if has "$path:$name"; then
        echo "kept $folder:$name"
        continue
    fi
    H hcopy -m "$tmp/$i.bin" "$path:"
    echo "added $folder:$name"
done < "$tmp/plan"
H humount >/dev/null
cp "$work" "$disk"
