#!/bin/bash
# Add the G4 test environment to the private RAM root, without changing an ISO.
set -euo pipefail
umask 077
lab=/src/out/powerpc-lab
out=$lab/experimental
grep -qx CONFIG_KVM_BOOK3S_32=y "$out/kernel.config"
if grep -Eq '^CONFIG_(ATA|SCSI|USB_STORAGE|BLK_DEV_NVME)=[ym]' "$out/kernel.config"; then
    echo "Internal storage must remain disabled." >&2
    exit 1
fi
root=$(mktemp -d)
cd "$root"
umask 022
mkdir -p usr/bin opt/classic etc/desk
install /src/platform/powerpc/init init
install /src/platform/powerpc/classic/classic usr/bin/classic
install "$out/probe/init" usr/bin/kvm-smoke
install /work/g4test-bin/desk usr/bin/desk
cp -r "$lab/classic"/{92,cd92,keymaps,lib,openbios-ppc,vgabios-stdvga.bin} opt/classic/
install "$out"/{ppc,viewer} opt/classic/
chmod -R a+rX opt/classic
printf 'deskfinder\nclassic boot\n' >etc/desk/session
umask 077
cat "$lab/initramfs.cpio.gz" >"$out/live.gz.tmp"
find . -mindepth 1 | cpio --quiet --owner=0:0 -o -H newc | gzip -1 >>"$out/live.gz.tmp"
mv "$out/live.gz.tmp" "$out/live.gz"
