#!/bin/bash
# components753.sh SET ROLE DONOR.dsk DISK.dsk: add Apple's own System 7.5.3
# components to a private build copy of a MacBox disk (docs/system753.md,
# "Component sets"). DONOR is your local Easy Install disk and is only read
# through a copy. DISK is changed in place, and only when every step has
# succeeded, so pass a staging copy and never a base that a Mac, snapshot or
# overlay already uses.
#
# SET   minimal   change nothing
#       baseline  files without an INIT resource: nothing loads at
#                 startup, no System heap, about 0.4 MB more disk
#       standard  baseline plus QuickTime, AppleScript with its scripting
#                 additions and Color Picker (Finder roles only). These load
#                 at startup and ask for System heap.
# ROLE  app       a Mac that boots straight into one application. It has no
#                 Finder to open control panels, so it gets the Chooser only.
#       finder    a Mac with the Finder (console, private Finder disks)
#
# An item that is already active is left alone. An item waiting in the
# matching "(Disabled)" folder is moved back. Anything else comes from DONOR.
set -euo pipefail
usage() { sed -n 2,20p "$0" >&2; exit 2; }
[ $# -eq 4 ] || usage
setname=$1 role=$2 donor=$3 disk=$4
case "$setname" in minimal|baseline|standard) ;; *) usage;; esac
case "$role" in app|finder) ;; *) usage;; esac
[ "$setname" != minimal ] || exit 0
[ -f "$donor" ] && [ -f "$disk" ] && [ -w "$disk" ] || { echo "components753: need a donor and a writable staging disk" >&2; exit 1; }
[ ! "$donor" -ef "$disk" ] || { echo "components753: use a separate donor disk" >&2; exit 1; }

# FOLDER|NAME, relative to the System Folder. An empty FOLDER is the System
# Folder itself. \xaa is the trademark sign in Mac Roman. Names are exact,
# because hfsutils would take a * for every file with that prefix. A trailing
# colon copies a folder and everything in it.
items=("Apple Menu Items|Chooser")
if [ "$role" = finder ]; then
    items+=(
        "Apple Menu Items|Calculator"
        "Apple Menu Items|Key Caps"
        "Apple Menu Items|Note Pad"
        "Apple Menu Items|Scrapbook"
        "|Scrapbook File"
        "Control Panels|Color"
        "Control Panels|Labels"
        "Control Panels|Map"
        "Control Panels|Monitors"
        "Control Panels|Numbers"
        "Control Panels|Sound"
        "Control Panels|Text"
        "Control Panels|Views"
        "Extensions|Clipping Extension"
        "Extensions|Finder Help"
    )
    if [ "$setname" = standard ]; then
        items+=(
            $'Extensions|QuickTime\xaa'
            $'Extensions|AppleScript\xaa'
            "Extensions|Scripting Additions:"
            "Extensions|Color Picker"
        )
    fi
fi

tmp=$(mktemp -d)
H() { HOME="$tmp" LC_ALL=C "$@"; }
trap 'H humount >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
# hls exits 0 for a missing path. Its output tells them apart.
has() { H hls -d "$1" 2>/dev/null | grep -q .; }
isdir() { H hls -ld "$1" 2>/dev/null | grep -q '^d'; }
path() { if [ -n "$1" ]; then echo ":System Folder:$1:$2"; else echo ":System Folder:$2"; fi; }
show() { printf '%s' "$1" | LC_ALL=C tr -d '\252'; } # a name without its trademark sign

# All changes go to a work copy. DISK is replaced at the end, so a failure
# on the way leaves it as it was.
work="$tmp/work.dsk"
cp -c "$disk" "$work" 2>/dev/null || cp "$disk" "$work"
chmod u+w "$work"

# Pass 1: decide what the disk lacks.
H hmount "$work" >/dev/null
need=()
enabled=0
for item in "${items[@]}"; do
    folder=${item%%|*} name=${item#*|}
    here=$(path "$folder" "${name%:}")
    if has "$here"; then continue; fi
    if [ -n "$folder" ] && has ":System Folder:$folder (Disabled):${name%:}"; then
        # Without the folder, hrename would turn the item into a file of that name.
        isdir ":System Folder:$folder" || H hmkdir ":System Folder:$folder"
        H hrename ":System Folder:$folder (Disabled):${name%:}" ":System Folder:$folder:"
        echo "enabled $folder:$(show "${name%:}")"
        enabled=$((enabled + 1))
        continue
    fi
    need+=("$item")
done
H humount >/dev/null

# Pass 2: read the missing items from a copy of the donor.
if [ ${#need[@]} -gt 0 ]; then
    cp -c "$donor" "$tmp/donor.dsk" 2>/dev/null || cp "$donor" "$tmp/donor.dsk"
    chmod u+w "$tmp/donor.dsk"
    H hmount "$tmp/donor.dsk" >/dev/null
    n=0
    lists=0
    : > "$tmp/plan"
    fetch() { # HFS source path, destination folder on the disk
        n=$((n + 1))
        H hcopy -m "$1" "$tmp/$n.bin"
        printf 'file\t%s\t%s\n' "$n" "$2" >> "$tmp/plan"
    }
    tree() { # HFS source folder, destination path of the same folder
        local entry list
        printf 'dir\t%s\n' "$2" >> "$tmp/plan"
        # Its own list file: a subfolder's listing must not replace this one.
        lists=$((lists + 1))
        list="$tmp/list.$lists"
        H hls -1a "$1" > "$list"
        while IFS= read -r entry; do
            if isdir "$1:$entry"; then
                tree "$1:$entry" "$2:$entry"
            else
                fetch "$1:$entry" "$2:"
            fi
        done < "$list"
    }
    for item in "${need[@]}"; do
        folder=${item%%|*} name=${item#*|}
        from=$(path "$folder" "${name%:}")
        has "$from" || from=$(path "$folder (Disabled)" "${name%:}")
        has "$from" || { echo "components753: the donor has no $(show "${name%:}"). Use an Easy Install disk." >&2; exit 1; }
        case "$name" in
            *:) tree "$from" "$(path "$folder" "${name%:}")";;
            *) fetch "$from" "$(path "$folder" "")";;
        esac
    done
    H humount >/dev/null
    rm "$tmp/donor.dsk"

    # Pass 3: write them. Easy Install may omit an empty folder.
    H hmount "$work" >/dev/null
    for folder in "Apple Menu Items" "Control Panels" Extensions; do
        isdir ":System Folder:$folder" || H hmkdir ":System Folder:$folder"
    done
    while IFS=$'\t' read -r kind a b; do
        if [ "$kind" = dir ]; then
            H hmkdir "$a"
        else
            H hcopy -m "$tmp/$a.bin" "$b"
        fi
    done < "$tmp/plan"
    H humount >/dev/null
fi
if [ $((enabled + ${#need[@]})) -gt 0 ]; then cp "$work" "$disk"; fi
echo "$(basename "$disk"): $setname components for a $role Mac (${#need[@]} from the donor)"
