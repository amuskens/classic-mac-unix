#!/bin/bash
set -euo pipefail
umask 077
cd "$(dirname "$0")/.."
base=out/powerpc-lab
src=platform/powerpc/classic
export variant=snapshots
disks=classic
if [ "${PHOTOSHOP5:-0}" = 1 ]; then
    variant=photoshop5
    disks=photoshop5
    test -s "$base/$disks/cd92"
fi
qemu-img info "$base/$disks/92" | grep -qw ready
[ -s "$base/initramfs.cpio.gz" ]
for v in 81 753; do
    qemu-img info "$base/classic/$v" | grep -qw ready
done
docker run --rm -e variant -v "$PWD/$base":/out -v "$PWD/$src":/code:ro \
    -v "$PWD/$base/$disks":/guest:ro -v "$PWD/desktop/src":/desk:ro -v copland-ppc-work:/work copland-ppc-build bash -ec '
    set -o pipefail
    mkdir -p /tmp/add/{opt/classic,usr/bin,etc/desk}
    cd /tmp/add
    cp -r /out/classic/{keymaps,lib} opt/classic/
    cp /out/classic/{753,81,qemu,vmlinux,initramfs.cpio.gz} opt/classic/
    powerpc-linux-gnu-gcc -Wall -Os -static -s -I/desk /code/viewer.c /work/desktop/{deskc,gfx,clip,vt}.o -o opt/classic/viewer
    install /code/classic usr/bin/
    printf "deskfinder\nclassic boot\n" >etc/desk/session
    pack() {
        cat /out/initramfs.cpio.gz > "$1"
        find . | cpio --quiet --owner=0:0 -o -H newc | gzip -1 >>"$1"
        chmod 600 "$1"
    }
    if [ "$variant" = photoshop5 ]; then
        pack /out/quadra.gz
        mkdir /tmp/quadra
        mv opt/classic/{753,81,qemu,vmlinux,initramfs.cpio.gz} /tmp/quadra/
    fi
    cp /guest/{92,cd92} /out/classic/{ppc,openbios-ppc,vgabios-stdvga.bin} opt/classic/
    pack /out/classic-$variant.gz
'
docker run --rm -e variant -v "$PWD/$base":/out \
    -v "$PWD/$src/grub.cfg":/grub.cfg:ro copland-ppc-cd bash -ec '
    # Keep this development CD independent of the internal drives.
    if grep -Eq "^CONFIG_(ATA|SCSI|USB_STORAGE|BLK_DEV_NVME)=[ym]" /out/kernel.config; then
        echo "Unexpected disk support in live kernel" >&2
        exit 1
    fi
    mkdir -p /tmp/cd/boot/grub
    grub-script-check /grub.cfg
    cp /grub.cfg /tmp/cd/boot/grub/
    if [ "$variant" = photoshop5 ]; then
        cp /out/quadra.gz /tmp/cd/boot/
        sed -i "/classic=81\|classic=753/{n;s/initrd.gz/quadra.gz/;}" /tmp/cd/boot/grub/grub.cfg
        grub-script-check /tmp/cd/boot/grub/grub.cfg
    fi
    cp /out/vmlinux /tmp/cd/boot/
    cp /out/classic-$variant.gz /tmp/cd/boot/initrd.gz
    cd /out
    grub-mkrescue -d /usr/lib/grub/powerpc-ieee1275 -o /tmp/live.iso /tmp/cd -volid COPLAND_G4
    xorriso -indev /tmp/live.iso -report_system_area plain > /tmp/partitions
    grep Apple_HFS /tmp/partitions
    xorriso -osirrox on -indev /tmp/live.iso -extract /System/Library/CoreServices/BootX /tmp/BootX
    test -s /tmp/BootX
    cp /tmp/live.iso copland-g4-$variant.iso
    sha256sum copland-g4-$variant.iso >copland-g4-$variant.iso.sha256
    cat copland-g4-$variant.iso.sha256
'
chmod 600 "$base"/{classic-$variant.gz,copland-g4-$variant.iso}
