#!/bin/bash
# Direct or optical boot. No host disk or networking.
set -euo pipefail
cd "$(dirname "$0")/.."
if [ "${1:-}" = --cd ]; then
    shift
    boot=(-boot d -cdrom out/powerpc/copland-g4.iso)
else
    boot=(-kernel out/powerpc/vmlinux -initrd out/powerpc/initramfs.cpio.gz
          -append "console=ttyS0,38400 ${APPEND:-}")
fi
if [ "${1:-}" = --headless ]; then
    shift
    set -- -display none "$@"
fi
exec qemu-system-ppc -M mac99 -cpu G4 -m "${RAM:-256}" -g 800x600x32 \
    "${boot[@]}" -nic none -serial mon:stdio \
    -device usb-kbd -device usb-mouse -name "Copland PowerPC" "$@"
