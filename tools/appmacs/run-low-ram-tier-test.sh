#!/bin/bash
# The low-RAM tiers in QEMU q800 (docs/low-ram.md):
#   tools/appmacs/run-low-ram-tier-test.sh [RAM_MB...] (default: 20 16 12)
# Run from the repository root after scripts/build.sh. Each size boots a
# disk root made from out/initramfs.cpio.gz, set up as the universal image
# sets up the IIcx (MAC_ON_DEMAND, the minimal 2 MB SimpleText profile,
# desk's low-overhead mode), with the test password for mac, and the
# profiles Notes and Notes2: SimpleText again, for the second and third Mac. NOSWAP=1 adds
# /etc/copland/no-swap. BASE=DISK: an app base disk made before (else
# out/system753/minimal.dsk, else one made from images/system753.dsk with
# hfsutils). Results: out/low-ram-MB[-noswap]/report.txt.
# QEMU writes only to overlays; the disks are made in a temporary folder.
set -euo pipefail
cd "$(dirname "$0")/../.."
sizes=${*:-20 16 12}
tmp=$(mktemp -d out/lowram-XXXXXX)
trap 'rm -rf "$tmp"' EXIT
clean=${COPLAND_SYSTEM753:-out/system753}
if [ -n "${BASE:-}" ]; then
    base=$BASE
elif [ -f "$clean/minimal.dsk" ]; then
    base=$clean/minimal.dsk
else
    base=$tmp/base.dsk
    tools/appmacs/mkappdisk.sh --set minimal images/system753.dsk "$base" ":Apple Extras:SimpleText"
fi
# (testpassword.py's hash for "Copland-test1": a disk keeps its own shadow)
hash=$(python3 -c 'import sys; sys.path.insert(0, "tools/accounts"); import testpassword; print(testpassword.TEST_HASH)')
docker run --rm -v "$PWD/out:/out" -w "/$tmp" -e HASH="$hash" -e NOSWAP="${NOSWAP:-0}" apple-linux-build sh -ec '
    mkdir /tmp/root
    cd /tmp/root
    gzip -dc /out/initramfs.cpio.gz | cpio -idmu --quiet
    profile=etc/macbox/apps/SimpleText
    sed -i "s|^disk .*|disk /dev/sda|; s/^ramsize .*/ramsize 2/" "$profile"
    echo "#@set minimal" >> "$profile"
    # Two more applications for the second and third Mac (macbox-app runs
    # one launch of each profile unless /etc/macbox/allow-duplicates):
    # the same SimpleText, each with its own snapshot
    for p in Notes Notes2; do cp -p "$profile" "etc/macbox/apps/$p"; done
    # the console Mac is not used; its disk must not be the app disk
    sed -i "s|^disk .*|disk /dev/sdz|" etc/macbox/prefs
    sed -i "/macbox-local --prepare/d" etc/desk/session
    touch etc/desk/low-overhead
    sed -i "s|^mac::|mac:$HASH:|" etc/shadow
    [ "$NOSWAP" != 1 ] || { mkdir -p etc/copland; touch etc/copland/no-swap; }
    truncate -s 192M /tmp/root.img
    mke2fs -q -t ext2 -b 1024 -d . /tmp/root.img
    cp /tmp/root.img "$OLDPWD/root.img"'
for mb in $sizes; do
    o=out/low-ram-$mb; [ "${NOSWAP:-0}" != 1 ] || o=$o-noswap
    python3 tools/appmacs/low-ram-tier-test.py "$base" "$tmp/root.img" --ram "$mb" --out "$o" || :
done
