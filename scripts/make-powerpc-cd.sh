#!/bin/bash
# New World Power Mac optical image. GRUB loads the entire system into RAM.
set -euo pipefail
cd "$(dirname "$0")/.."
out=out/powerpc
if [ "${G4_LAB:-0}" = 1 ]; then out=out/powerpc-lab; fi
scripts/build-powerpc.sh
docker build -q -t copland-ppc-cd -f docker/Dockerfile.powerpc-cd docker >/dev/null
docker run --rm -v "$PWD/$out":/out \
    -v "$PWD/platform/powerpc/grub.cfg":/grub.cfg:ro copland-ppc-cd bash -ec '
    # Keep this development CD independent of the internal drives.
    if grep -Eq "^CONFIG_(ATA|SCSI|USB_STORAGE|BLK_DEV_NVME)=[ym]" /out/kernel.config; then
        echo "Unexpected disk support in live kernel" >&2
        exit 1
    fi
    mkdir -p /tmp/cd/boot/grub
    grub-script-check /grub.cfg
    cp /grub.cfg /tmp/cd/boot/grub/
    cp /out/vmlinux /tmp/cd/boot/
    cp /out/initramfs.cpio.gz /tmp/cd/boot/initrd.gz
    cd /out
    grub-mkrescue -d /usr/lib/grub/powerpc-ieee1275 -o /tmp/live.iso /tmp/cd -volid COPLAND_G4
    xorriso -indev /tmp/live.iso -report_system_area plain > /tmp/partitions
    grep Apple_HFS /tmp/partitions
    xorriso -osirrox on -indev /tmp/live.iso -extract /System/Library/CoreServices/BootX /tmp/BootX
    test -s /tmp/BootX
    cp /tmp/live.iso copland-g4.iso
    sha256sum copland-g4.iso >copland-g4.iso.sha256
    cat copland-g4.iso.sha256
'
