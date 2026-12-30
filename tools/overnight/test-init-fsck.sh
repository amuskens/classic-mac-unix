#!/bin/bash
# Host test of root_clean in rootfs/init under BusyBox (alpine): the ext2
# superblock fields that decide whether /init can leave out "e2fsck -p",
# on images made with mke2fs and changed with tune2fs and debugfs. Each
# case also runs e2fsck -n, which must agree: an image root_clean calls
# clean is one e2fsck -p would only call clean.
#   tools/overnight/test-init-fsck.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/init:/init.sh:ro" alpine sh -s <<'SH'
set -u
apk add -q e2fsprogs e2fsprogs-extra > /dev/null 2>&1 || { echo "FAIL: apk add e2fsprogs"; exit 1; }
sed -n '/^root_clean() {$/,/^}$/p' /init.sh > /root_clean.sh
[ -s /root_clean.sh ] || { echo "FAIL: no root_clean in /init"; exit 1; }
. /root_clean.sh
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
img() { rm -f /i.img; mke2fs -q -t "${1:-ext2}" -b 1024 -m 0 -L aux68root /i.img 8M; }
ssv() { debugfs -w -R "ssv $1 $2" /i.img > /dev/null 2>&1; }
# e2fsck -p's view: exit 0 and "clean" in its output, with no forced check
fsck_clean() { e2fsck -n /i.img 2>&1 | grep -q ": clean, "; }

img
check "fresh mke2fs root: clean, as e2fsck says" 'root_clean /i.img && fsck_clean'
ssv state 0
check "state 0 (mounted read-write, not unmounted): not clean" '! root_clean /i.img && ! fsck_clean'
ssv state 3
check "state valid + errors: not clean" '! root_clean /i.img && ! fsck_clean'
ssv state 1
check "state valid again: clean" 'root_clean /i.img && fsck_clean'
tune2fs -c 20 /i.img > /dev/null; ssv mnt_count 20
check "maximal mount count reached: not clean" '! root_clean /i.img && ! fsck_clean'
ssv mnt_count 5
check "mount count below the maximum: clean" 'root_clean /i.img && fsck_clean'
tune2fs -c -1 /i.img > /dev/null; ssv mnt_count 300
check "no maximal mount count (-1): clean at any count" 'root_clean /i.img && fsck_clean'
tune2fs -i 1d /i.img > /dev/null
check "a check interval: e2fsck is run (not judged here)" '! root_clean /i.img'
tune2fs -i 0 /i.img > /dev/null
check "no check interval again: clean" 'root_clean /i.img'
ssv last_orphan 12
check "an orphan list: not clean" '! root_clean /i.img'
img ext3
check "ext3 (a journal): not clean" '! root_clean /i.img'
img; printf '\000\000' | dd of=/i.img bs=1 seek=1080 conv=notrunc 2> /dev/null
check "no ext2 magic: not clean" '! root_clean /i.img'
head -c 1100 /dev/zero > /i.img
check "too short to read: not clean" '! root_clean /i.img'
check "no such device: not clean" '! root_clean /nonexistent'
echo "failures: $fails"
exit $fails
SH
