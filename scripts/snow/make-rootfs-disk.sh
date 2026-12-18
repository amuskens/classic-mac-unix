#!/bin/bash
# Make a raw ext2 disk image (no partition map) holding the initramfs's
# contents, to attach as a second SCSI disk in Snow and boot with
# root=/dev/sdb. On an 8 MB SE/30 the initramfs does not fit next to the
# kernel (OOM while unpacking: docs/se30-boot.md); a disk root costs no RAM.
#
#   scripts/snow/make-rootfs-disk.sh [OUT.img] [SIZE_MB]
#   DESK_DOUBLE_CLICK_MS=2500 for interactive, uncapped Snow at ~5x speed.
#   INITRD=... (default out/initramfs.cpio.gz)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-$root/images/se30-rootfs.img}
size=${2:-16}
initrd=${INITRD:-$root/out/initramfs.cpio.gz}
click_ms=${DESK_DOUBLE_CLICK_MS:-}
if [[ -n $click_ms && ! $click_ms =~ ^([1-9][0-9]{2}|[1-4][0-9]{3}|5000)$ ]]; then
    echo "Expected a click interval from 100 to 5000 milliseconds" >&2
    exit 1
fi
work=$(mktemp -d "${TMPDIR:-/tmp}/rootfs.XXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$initrd" "$work/initrd.gz"
mkdir -p "$(dirname "$out")"
# Older build images may lack e2fsprogs.
docker run --rm -v "$work:/w" apple-linux-build sh -ec "
  command -v mke2fs >/dev/null || (apt-get update -qq && apt-get install -y -qq e2fsprogs) >/dev/null 2>&1
  mkdir /r && cd /r && gzip -dc /w/initrd.gz | cpio -idm --quiet
  if [ -n '$click_ms' ]; then
    sed -i '2i export DESK_DOUBLE_CLICK_MS=$click_ms' etc/init.d/S49desktop
  fi
  mkdir -p proc sys dev tmp run mnt root
  mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /w/rootfs.img ${size}M
  chown $(id -u):$(id -g) /w/rootfs.img"
mv "$work/rootfs.img" "$out"
ls -l "$out"
