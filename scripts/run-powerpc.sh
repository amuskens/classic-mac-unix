#!/bin/bash
# Direct boot, volatile development image. No host disk or networking.
set -euo pipefail
cd "$(dirname "$0")/.."
if [ "${1:-}" = --headless ]; then
    shift
    set -- -display none "$@"
fi
exec qemu-system-ppc -M mac99 -cpu G4 -m "${RAM:-256}" -g 800x600x32 \
    -kernel out/powerpc/vmlinux -initrd out/powerpc/initramfs.cpio.gz \
    -append "console=ttyS0,38400 ${APPEND:-}" -nic none -serial mon:stdio \
    -device usb-kbd -device usb-mouse -name "Copland PowerPC" "$@"
