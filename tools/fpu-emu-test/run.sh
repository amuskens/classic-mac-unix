#!/bin/bash
# TEST ONLY: run tools/fpu-emu-test/fpu-emu-test.c under the FPU emulator
# in QEMU's q800, on a test kernel built with
#   BUILD_VOLUME=apple-linux-work-fpu KERNEL_EXTRA=tools/fpu-emu-test/kernel scripts/build.sh
# (writes out/vmlinux-test). The program is the initramfs's /init; the
# kernel gets "fpu_emu_test" so the FPU counts as absent.
#   tools/fpu-emu-test/run.sh [vmlinux] [log]
set -euo pipefail
cd "$(dirname "$0")/../.."
KERNEL=${1:-out/vmlinux-test}
LOG=${2:-out/fpu-emu-sigill/qemu.log}
D=out/fpu-emu-sigill
mkdir -p "$D" "$(dirname "$LOG")"
docker run --rm -v "$PWD":/src -w /src apple-linux-build bash -c '
    set -e
    m68k-linux-gnu-gcc -m68030 -O1 -static -Wall -o out/fpu-emu-sigill/fpu-emu-test tools/fpu-emu-test/fpu-emu-test.c
    m68k-linux-gnu-objdump -d out/fpu-emu-sigill/fpu-emu-test | grep -A3 -E "<t_[a-z0-9]+>:" > out/fpu-emu-sigill/labels.txt || true
    rm -rf /tmp/r && mkdir -p /tmp/r/dev && cp out/fpu-emu-sigill/fpu-emu-test /tmp/r/init
    (cd /tmp/r && printf "init\ndev\n" | cpio -o -H newc --quiet) > out/fpu-emu-sigill/initrd.cpio'
timeout 120 qemu-system-m68k -audio none -M q800 -m 32 -kernel "$KERNEL" \
    -initrd "$D/initrd.cpio" -append "console=ttyS0 fpu_emu_test rdinit=/init" \
    -display none -serial stdio -monitor none -no-reboot </dev/null > "$LOG" 2>&1 || true
grep -E "fpu_emu_test|FPU|fpu-emu-test|not emulated| -> |Kernel panic|Oops" "$LOG" || true
