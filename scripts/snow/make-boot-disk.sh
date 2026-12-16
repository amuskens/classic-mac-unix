#!/bin/bash
# Build a Snow boot disk for the SE/30 / IIcx: a System 7 device image
# (partition map + driver + HFS) with a "Linux" folder holding Penguin 19,
# the kernel and the initramfs.
#
#   scripts/snow/make-boot-disk.sh [OUT.hda]      (default images/se30-boot.hda)
#
# Env:
#   BASE_HDA   System 7 device image to clone (never modified; cp -c clone)
#   KERNEL     kernel ELF to copy        (default out/vmlinux.stripped)
#   INITRD     initramfs                 (default out/initramfs.cpio.gz)
#   PREFS      "Penguin Prefs" (MacBinary) saved once through Penguin's GUI
#              (docs/se30-boot.md); default scripts/snow/penguin/Penguin-Prefs.macbin.
#              Its aliases point at :Linux:vmlinux and :Linux:initrd.gz on a
#              clone of the default BASE_HDA. PREFS=none leaves it out (Penguin
#              then starts with blank settings and waits for clicks).
#   CMDLINE    kernel command line to write into the prefs
#   NO_RAMDISK 1: untick Penguin's "Ram Disk" (boot with root= on a disk;
#              see make-rootfs-disk.sh). initrd.gz is still copied.
#   AUTOBOOT   1 (default with prefs): copy Penguin into Startup Items, so the
#              Mac goes straight from the Finder into Linux
#
# hfsutils keeps its "current volume" in ~/.hcwd, which other sessions on
# this Mac share, so it runs with a private HOME.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-$root/images/se30-boot.hda}
base=${BASE_HDA:-$HOME/repo/toolchain/snow/plus-net/plusnet-7.0.1-netok.hda}
kernel=${KERNEL:-$root/out/vmlinux.stripped}
initrd=${INITRD:-$root/out/initramfs.cpio.gz}
penguin=$here/penguin/Penguin-19.hqx
prefs=${PREFS:-$here/penguin/Penguin-Prefs.macbin}
[ "$prefs" = none ] && prefs=
autoboot=${AUTOBOOT:-1}

for f in "$base" "$kernel" "$initrd" "$penguin"; do
    [ -f "$f" ] || { echo "missing: $f" >&2; exit 1; }
done
mkdir -p "$(dirname "$out")"
rm -f "$out"
cp -c "$base" "$out" 2>/dev/null || cp "$base" "$out"

hfshome=$(mktemp -d "${TMPDIR:-/tmp}/hfshome.XXXXXX")
trap 'HOME=$hfshome humount "$out" >/dev/null 2>&1 || true; rm -rf "$hfshome"' EXIT
export HOME=$hfshome

hmount "$out" >/dev/null
vol=$(hvol | sed -n 's/^Volume name is "\(.*\)"$/\1/p' | head -1)
sysf=$(hls -1 ":" | grep '^System Folder' | head -1)
echo "volume: $vol, system folder: $sysf"

hmkdir ":Linux" 2>/dev/null || true
hcopy -b "$penguin" ":Linux:"
# Kernel and initrd as raw data forks. Type/creator do not matter to
# Penguin's file dialogs (they list all files), but TEXT-less binaries keep
# the Finder from offering to open them in TeachText.
hcopy -r "$kernel" ":Linux:vmlinux"
hcopy -r "$initrd" ":Linux:initrd.gz"
hattrib -t BINA -c 'PNGN' ":Linux:vmlinux" 2>/dev/null || true
hattrib -t BINA -c 'PNGN' ":Linux:initrd.gz" 2>/dev/null || true

if [ -n "$prefs" ]; then
    p=$hfshome/Penguin-Prefs.macbin
    cp "$prefs" "$p"
    opts=()
    [ -n "${CMDLINE:-}" ] && opts+=(--cmdline "$CMDLINE")
    [ "${NO_RAMDISK:-0}" = 1 ] && opts+=(--no-ramdisk)
    "$here/penguin-prefs.py" "$prefs" "$p" ${opts[@]+"${opts[@]}"}
    hmkdir ":$sysf:Preferences" 2>/dev/null || true
    hdel ":$sysf:Preferences:Penguin Prefs" 2>/dev/null || true
    hcopy -m "$p" ":$sysf:Preferences:Penguin Prefs"
    "$here/penguin-prefs.py" "$p" | sed 's/^/prefs: /'
    if [ "$autoboot" = 1 ]; then
        hmkdir ":$sysf:Startup Items" 2>/dev/null || true
        hcopy -b "$penguin" ":$sysf:Startup Items:"
        echo "Penguin in Startup Items: boots Linux after the Finder starts"
    fi
fi

hls -l ":Linux"
humount "$out" >/dev/null
echo "wrote $out"
