#!/bin/bash
# Diskless boot. Only G4_LAB enables Ethernet and localhost SSH forwarding.
set -euo pipefail
cd "$(dirname "$0")/.."
out=out/powerpc
nic=none
if [ "${G4_LAB:-0}" = 1 ]; then
    out=out/powerpc-lab
    nic=user,model=rtl8139,hostfwd=tcp:127.0.0.1:2224-:22
    set -- "$@" -device virtio-rng-pci
fi
if [ "${1:-}" = --cd ]; then
    shift
    boot=(-boot d -cdrom $out/copland-g4.iso)
else
    boot=(-kernel $out/vmlinux -initrd $out/initramfs.cpio.gz
          -append "console=ttyS0,38400 ${APPEND:-}")
fi
if [ "${1:-}" = --headless ]; then
    shift
    set -- -display none "$@"
fi
exec qemu-system-ppc -audio none -M mac99 -cpu G4 -m "${RAM:-256}" -g 800x600x32 \
    "${boot[@]}" -nic "$nic" -serial mon:stdio \
    -device usb-kbd -device usb-mouse -name "Copland PowerPC" "$@"
