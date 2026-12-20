#!/bin/bash
# Run the local 68030 kernel and guest-access tests on an emulated 8 MB
# SE/30. The Mac boot disk, Linux root and kernel tests are disposable.
# See docs/se30-boot.md for the local ROM, HFS and Snow requirements.
set -euo pipefail
cd "$(dirname "$0")/../.."
work=$(mktemp -d "$PWD/out/snow-traps.XXXXXXXX")
disk=$work/media
mkdir -m 700 "$disk"
trap 'rm -rf -- "$disk"' EXIT
echo "Snow logs in $work"

# An 8 MB guest cannot unpack the initramfs. Load just the kernel with
# Penguin and run the test from a read-only second SCSI disk.
NO_RAMDISK=1 CMDLINE="console=ttyS0,38400 root=/dev/sdb rootfstype=ext2 ro rootwait init=/pt.sh coherent_pool=32K" \
    scripts/snow/make-boot-disk.sh "$disk/boot.hda"
cp "${INITRD:-out/initramfs.cpio.gz}" "$disk/initrd.gz"
cat > "$disk/pt.sh" <<'GUEST'
#!/bin/sh
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
mount -t proc proc /proc
cat /proc/cpuinfo
if [ -x /usr/bin/test-dirty ]; then
    test-dirty
    echo DIRTY-RC=$?
fi
personality_test --asm 200
echo SNOW-RC=$?
while :; do sleep 60; done
GUEST
docker run --rm -v "$PWD:/src:ro" -v "$disk:/w" -e SKIP_DIRTY="${SKIP_DIRTY:-0}" apple-linux-build sh -ec '
    mkdir /r; cd /r
    gzip -dc /w/initrd.gz | cpio -idm --quiet
    m68k-linux-gnu-gcc -m68030 -Os -static -Wall -o usr/bin/personality_test /src/macbox/personality_test.c
    if [ "$SKIP_DIRTY" = 0 ]; then
        m68k-linux-gnu-gcc -m68030 -Os -static -Wall -o usr/bin/test-dirty /src/tools/desktop/test-dirty.c
    fi
    cp /w/pt.sh pt.sh
    chmod 755 pt.sh
    mke2fs -q -t ext2 -b 1024 -m 0 -d /r /w/linux.img 48M
'
python3 scripts/snow/run-snow.py --disk "$disk/boot.hda" --scsi "1:$disk/linux.img" \
    --ram-mb 8 --total-ms 110000 --every-ms 15000 \
    --return-at 22000,26000,30000,34000,38000,42000,46000,52000,58000 --outdir "$work"
grep -q 'CPU:.*68030' "$work/serial-a.log"
grep -q 'PASS: 0 failure(s) (assembly path)' "$work/serial-a.log"
grep -q '^SNOW-RC=0' "$work/serial-a.log"
if [ "${SKIP_DIRTY:-0}" = 0 ]; then grep -q '^DIRTY-RC=0' "$work/serial-a.log"; fi
