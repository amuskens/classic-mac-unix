#!/bin/bash
# Run from the repository root after scripts/build.sh. Use fresh disks in
# a temporary folder. QEMU writes only to the overlays in the test output.
set -euo pipefail
clean=${COPLAND_SYSTEM753:-out/system753}
tmp=$(mktemp -d out/low-XXXXXX)
trap 'rm -rf "$tmp"' EXIT
if [ -n "${COPLAND_SYSTEM753:-}" ] || [ -d "$clean" ]; then
    console=${1:-"$clean/console.dsk"}
    base="$clean/minimal.dsk"
else
    base="$tmp/base.dsk"
    console=${1:-"$tmp/console.dsk"}
    if [ $# = 0 ]; then scripts/install-mac-apps.sh --copy "$console"; fi
    tools/appmacs/mkappdisk.sh --set minimal images/system753.dsk "$tmp/base.dsk" ":Apple Extras:SimpleText"
fi
docker run --rm -v "$PWD/out:/out" -w "/$tmp" apple-linux-build sh -ec '
    mkdir /tmp/root
    cd /tmp/root
    gzip -dc /out/initramfs.cpio.gz | cpio -idmu --quiet
    profile=etc/macbox/apps/SimpleText
    sed -i "s|^disk .*|disk /dev/sdb|" "$profile"
    for mode in shared private; do
        if [ "$mode" = private ]; then
            echo "#@set minimal" >> "$profile"
            sed -i "s/^ramsize .*/ramsize 2/" "$profile"
        fi
        truncate -s 112M "/tmp/$mode.img"
        mke2fs -q -t ext2 -b 1024 -d . "/tmp/$mode.img"
        cp "/tmp/$mode.img" "$OLDPWD/"
    done'
python3 tools/appmacs/low-memory-test.py "$console" "$base" "$tmp/private.img" --private --out out/low-private
python3 tools/appmacs/low-memory-test.py "$console" "$base" "$tmp/shared.img" --out out/low-shared
