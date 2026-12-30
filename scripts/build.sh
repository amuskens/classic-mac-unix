#!/bin/bash
# Build kernel + initramfs in docker. Output lands in ./out.
#   scripts/build.sh                 # everything
#   SKIP_KERNEL=1 scripts/build.sh   # only userland/initramfs
#   M68K_PROFILE=quadra scripts/build.sh  # 68040 only, out/quadra-speed
#   M68K_HZ=100 scripts/build.sh     # kernel tick rate (default 60 on both profiles)
#   NO_ROM=1 scripts/build.sh        # no Mac ROM in the initramfs, for images
#                                    # that leave the owner's hands (beta)
set -euo pipefail
cd "$(dirname "$0")/.."
docker build -q -t apple-linux-build docker >/dev/null
# BUILD_VOLUME: docker volume holding sources and objects. Use a separate one
# per worktree so parallel builds never share /work.
VOL=${BUILD_VOLUME:-apple-linux-work}
docker volume create "$VOL" >/dev/null
docker run --rm \
    -e SKIP_KERNEL="${SKIP_KERNEL:-0}" -e SKIP_MACBOX="${SKIP_MACBOX:-0}" -e JOBS \
    -e LINUX_APPS -e KERNEL_VERSION -e BUSYBOX_VERSION -e KERNEL_EXTRA -e M68K_PROFILE -e M68K_HZ -e NO_ROM \
    -v "$PWD":/src -v "$VOL":/work \
    apple-linux-build bash /src/scripts/build-in-container.sh
