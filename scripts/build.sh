#!/bin/bash
# Build kernel + initramfs in docker. Output lands in ./out.
#   scripts/build.sh                 # everything
#   SKIP_KERNEL=1 scripts/build.sh   # only userland/initramfs
set -euo pipefail
cd "$(dirname "$0")/.."
docker build -q -t apple-linux-build docker >/dev/null
docker volume create apple-linux-work >/dev/null
docker run --rm \
    -e SKIP_KERNEL="${SKIP_KERNEL:-0}" -e KERNEL_VERSION -e BUSYBOX_VERSION \
    -v "$PWD":/src -v apple-linux-work:/work \
    apple-linux-build bash /src/scripts/build-in-container.sh
