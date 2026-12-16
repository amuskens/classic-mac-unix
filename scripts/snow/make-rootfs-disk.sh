#!/bin/bash
# Make a raw ext2 disk image (no partition map) holding the initramfs's
# contents, to attach as a second SCSI disk in Snow and boot with
# root=/dev/sdb. On an 8 MB SE/30 the initramfs does not fit next to the
# kernel (OOM while unpacking: docs/se30-boot.md); a disk root costs no RAM.
#
#   scripts/snow/make-rootfs-disk.sh [OUT.img] [SIZE_MB]
#   INITRD=... (default out/initramfs.cpio.gz)
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
out=${1:-$root/images/se30-rootfs.img}
size=${2:-16}
initrd=${INITRD:-$root/out/initramfs.cpio.gz}
work=$(mktemp -d "${TMPDIR:-/tmp}/rootfs.XXXXXX")
trap 'rm -rf "$work"' EXIT
cp "$initrd" "$work/initrd.gz"
mkdir -p "$(dirname "$out")"
# A throwaway container: e2fsprogs is not in the build image.
docker run --rm -v "$work:/w" apple-linux-build sh -ec "
  (apt-get update -qq && apt-get install -y -qq e2fsprogs) >/dev/null 2>&1
  mkdir /r && cd /r && gzip -dc /w/initrd.gz | cpio -idm --quiet
  mkdir -p proc sys dev tmp run mnt root
  mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /w/rootfs.img ${size}M
  chown $(id -u):$(id -g) /w/rootfs.img"
mv "$work/rootfs.img" "$out"
ls -l "$out"
