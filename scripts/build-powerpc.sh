#!/bin/bash
# Keep all generated PowerPC objects separate from the Quadra build.
set -euo pipefail
cd "$(dirname "$0")/.."
docker build -q -t apple-linux-build docker >/dev/null
docker build -q -t copland-ppc-build -f docker/Dockerfile.powerpc docker >/dev/null
access=()
if [ "${G4_LAB:-0}" = 1 ]; then
    test -s out/g4-access/shadow && test -s out/g4-access/id.pub || { echo "Missing private test settings" >&2; exit 1; }
    access=(-v "$PWD/out/g4-access:/access:ro")
fi
docker run --rm ${access[@]+"${access[@]}"} -v "$PWD":/src -v copland-ppc-work:/work \
    -e JOBS -e KERNEL_VERSION -e BUSYBOX_VERSION -e SKIP_KERNEL \
    copland-ppc-build bash /src/scripts/build-powerpc-in-container.sh
