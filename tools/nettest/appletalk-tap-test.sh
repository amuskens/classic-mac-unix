#!/bin/bash
# macpapd on a real tap, in the build container (docs/appletalk.md):
# builds macpapd for the container's own CPU and runs appletalk-tap-test.py
# as root with /dev/net/tun. No QEMU, no Mac. Output in OUTDIR (default
# out/appletalk-tap): macpapd.log and the PostScript macprintd received.
#   tools/nettest/appletalk-tap-test.sh [OUTDIR]
set -euo pipefail
cd "$(dirname "$0")/../.."
out=${1:-out/appletalk-tap}
mkdir -p "$out"
docker run --rm --cap-add NET_ADMIN --device /dev/net/tun -v "$PWD":/src -w /src apple-linux-build \
    bash -c "gcc -O2 -Wall -o /tmp/macpapd appletalk/macpapd.c appletalk/at.c &&
             python3 tools/nettest/appletalk-tap-test.py /tmp/macpapd /src/$out"
