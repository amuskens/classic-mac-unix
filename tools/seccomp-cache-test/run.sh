#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-or-later
# Run tools/seccomp-cache-test/seccomp-cache-test.c as /init in QEMU's q800
# (68040) on a kernel with patches/kernel/0124, e.g. out/vmlinux or
# out/quadra-speed/vmlinux from scripts/build.sh. The program sweeps every
# system call number under a test filter at seccomp_cache_first=0, 1 and 2
# and powers off; the log ends in PASS or FAIL. QEMU timings in the bench
# lines are not measurements of a real Mac.
#   tools/seccomp-cache-test/run.sh [vmlinux] [log] [extra kernel args]
# Host check (any Linux, no 0124): the same program natively in docker:
#   tools/seccomp-cache-test/run.sh --host
set -euo pipefail
cd "$(dirname "$0")/../.."
D=out/seccomp-cache-test
mkdir -p "$D"
if [ "${1:-}" = --host ]; then
    docker run --rm -v "$PWD":/src -w /src apple-linux-build bash -c '
        gcc -O1 -Wall -Wextra -o /tmp/sct tools/seccomp-cache-test/seccomp-cache-test.c && /tmp/sct'
    exit
fi
KERNEL=${1:-out/vmlinux}
LOG=${2:-$D/qemu.log}
EXTRA=${3:-}
docker run --rm -v "$PWD":/src -w /src apple-linux-build bash -c '
    set -e
    m68k-linux-gnu-gcc -m68030 -O1 -static -Wall -o out/seccomp-cache-test/seccomp-cache-test \
        tools/seccomp-cache-test/seccomp-cache-test.c
    rm -rf /tmp/r && mkdir -p /tmp/r/dev && cp out/seccomp-cache-test/seccomp-cache-test /tmp/r/init
    (cd /tmp/r && printf "init\ndev\n" | cpio -o -H newc --quiet) > out/seccomp-cache-test/initrd.cpio'
timeout 600 qemu-system-m68k -audio none -M q800 -m 64 -kernel "$KERNEL" \
    -initrd "$D/initrd.cpio" -append "console=ttyS0 rdinit=/init $EXTRA" \
    -display none -serial stdio -monitor none -no-reboot </dev/null > "$LOG" 2>&1 || true
grep -E "seccomp-cache-test|Kernel panic|Oops|BUG" "$LOG" || true
grep -q "seccomp-cache-test: PASS" "$LOG"
