#!/bin/bash
# Add the G4 environment to the private RAM root in the build container.
set -euo pipefail
umask 077
lab=/src/out/powerpc-lab
out=$lab/experimental
src=/src/platform/powerpc
grep -qx CONFIG_KVM_BOOK3S_32=y "$out/kernel.config"
grep -qx CONFIG_ALTIVEC=y "$out/kernel.config"
if grep -Eq '^CONFIG_(ATA|SCSI|USB_STORAGE|BLK_DEV_NVME)=[ym]' "$out/kernel.config"; then
    echo "Internal storage must remain disabled." >&2
    exit 1
fi
root=$(mktemp -d)
pack() {
    local name=$1
    chmod -R a+rX opt/classic
    (
        umask 077
        cat "$lab/initramfs.cpio.gz"
        find . -mindepth 1 | cpio --quiet --owner=0:0 -o -H newc | gzip -1
    ) >"$root/$name.gz"
    install -m 600 "$root/$name.gz" "$out/$name.gz"
}
umask 022
mkdir -p "$root/common"/{usr/bin,opt/classic,etc/desk}
cd "$root/common"
install "$src/init" init
install "$src/g4-info" "$src/pci-report" "$src/classic/classic" usr/bin/
install "$out/probe/init" usr/bin/kvm-smoke
# Optional static kexec for loading test kernels over SSH on lab boots.
if [ -x /work/kexec-ppc ]; then install /work/kexec-ppc usr/bin/kexec; fi
install /work/g4test-bin/desk usr/bin/desk
cp -r "$lab/classic"/{keymaps,lib} opt/classic/
install "$out/viewer" opt/classic/
printf 'deskfinder\nclassic boot\n' >etc/desk/session

if [ "${G4_CD:-0}" = 1 ]; then
    cp -a "$root/common" "$root/quadra"
    cd "$root/quadra"
    cp "$lab/classic"/{753,81,qemu,vmlinux,initramfs.cpio.gz} opt/classic/
    pack quadra
fi
cd "$root/common"
cp "$lab/classic"/{openbios-ppc,vgabios-stdvga.bin} opt/classic/
install "$out/ppc" opt/classic/
if [ "${G4_CD:-0}" != 1 ]; then
    cp "$lab/classic"/{92,cd92} opt/classic/
    pack live
    exit 0
fi
install "$out/ppcfuse" opt/classic/
cp -a "$root/common" "$root/photo"
cd "$root/photo"
cp "$lab/photoshop5"/{92,cd92} opt/classic/
# Optional machine state saved under KVM on the Quicksilver.
if [ -s "$lab/photoshop5/92kvm" ]; then cp "$lab/photoshop5/92kvm" opt/classic/; fi
pack photo

cd "$root/common"
install "$out/finder-time" opt/classic/
install "$src/classic/classic-time" usr/bin/
cp "$out/cold"/{cold,tools,quick,quicktools}.qcow2 opt/classic/
chmod 444 opt/classic/*.qcow2
pack bench
