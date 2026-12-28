#!/bin/bash
# Boot out/vmlinux + out/initramfs.cpio.gz on QEMU's Quadra 800.
#   scripts/run-qemu.sh                # window + serial on this terminal
#   scripts/run-qemu.sh --headless     # serial only (Ctrl-A X to quit)
#   RAM=16 scripts/run-qemu.sh         # RAM in MB (default 32)
# Extra args after -- go straight to qemu.
set -euo pipefail
cd "$(dirname "$0")/.."
RAM=${RAM:-32}
DISPLAY_ARGS=()
APPEND="console=ttyS0 console=tty0"
while [ $# -gt 0 ]; do
    case "$1" in
        --headless) DISPLAY_ARGS=(-display none); shift;;
        --) shift; break;;
        *) break;;
    esac
done
exec qemu-system-m68k -audio none -M q800 -m "$RAM" \
    -kernel out/vmlinux -initrd out/initramfs.cpio.gz \
    -append "$APPEND" \
    -serial mon:stdio \
    -nic user,model=dp83932 \
    -g 800x600x8 \
    "${DISPLAY_ARGS[@]}" "$@"
