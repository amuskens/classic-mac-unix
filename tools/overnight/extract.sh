#!/bin/bash
# Copy the overnight results off a card's disk image, without the Mac:
#   tools/overnight/extract.sh HD00_512.hda [OUT]   (default out/overnight/from-disk)
# Finds the Linux root (Apple_UNIX_SVR2) in the Apple partition map and
# runs debugfs rdump on /var/lib/copland-test in the build image. Read only.
set -euo pipefail
cd "$(dirname "$0")/../.."
img=${1:?usage: extract.sh IMAGE [OUT]}
out=${2:-out/overnight/from-disk}
[ -f "$img" ] || { echo "extract: no $img" >&2; exit 1; }
mkdir -p "$out"
# Apple partition map: 512-byte blocks, entries from block 1
read -r start count < <(python3 - "$img" <<'PY'
import struct, sys
f = open(sys.argv[1], "rb")
f.seek(512)
n = struct.unpack(">I", f.read(8)[4:8])[0]
for i in range(1, n + 1):
    f.seek(512 * i)
    e = f.read(512)
    if e[:2] != b"PM":
        break
    start, count = struct.unpack(">II", e[8:16])
    ptype = e[48:80].split(b"\0")[0]
    if ptype == b"Apple_UNIX_SVR2":
        print(start, count)
        break
PY
)
[ -n "${start:-}" ] || { echo "extract: no Linux root partition in $img" >&2; exit 1; }
dir=$(cd "$(dirname "$img")" && pwd); base=$(basename "$img")
abs_out=$(cd "$out" && pwd)
docker run --rm -v "$dir:/img:ro" -v "$abs_out:/out" -e HUID="$(id -u)" -e HGID="$(id -g)" apple-linux-build sh -ec "
  command -v debugfs >/dev/null || { apt-get update -qq && apt-get install -y -qq e2fsprogs; } >/dev/null 2>&1
  dd if='/img/$base' of=/tmp/root.ext2 bs=512 skip=$start count=$count status=none
  debugfs -R 'rdump /var/lib/copland-test /out' /tmp/root.ext2
  chown -R \$HUID:\$HGID /out"
echo "results in $out/copland-test"
