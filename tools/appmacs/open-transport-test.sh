#!/bin/bash
# Boot a normal Quadra HDA in a disposable overlay. Use the ordinary mac account.
set -euo pipefail
cd "$(dirname "$0")/../.."
disk=${1:?Usage: open-transport-test.sh IMAGE.hda [OUTPUT]}
out=${2:-out/ot-boot}
mkdir -p "$out"
python3 scripts/qemu-rom-boot.py --hda "$disk" --out "$out" \
    --pram "$out/pram" --pram32 --every 10 --total 200 \
    --wait-for 'rcS: done' --after 60 \
    --at '+6:doas -n /usr/sbin/macbox-app OpenTransport --prepare && desk-app OpenTransport >/tmp/ot.log 2>&1 &' \
    --at '+45:grep "first idle" /var/log/macbox-app-mac-OpenTransport-*.log' \
    --at '+48:MACBOX_INSTANCE=app501-OpenTransport-1 mactool launch "Copland System:System Folder:Control Panels:TCP/IP"'
grep -Fq 'macbox-app: OpenTransport Ready' "$out/serial.log"
grep -q 'macbox: restore: first idle point .*front app "Finder"' "$out/serial.log"
echo "Finder snapshot restored. Inspect $out/final.png for Ethernet and DHCP."
