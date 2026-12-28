#!/bin/sh
# test-firewire-bus.sh QEMU OUT [KERNEL]: the way from the Mac's emulated
# FireWire port through Linux to a device, with no FireWire hardware.
#
# A G4 of QEMU's starts Copland OS's kernel. Its FireWire card is ours, with
# the stand-in for an audio interface plugged in, so Linux's own FireWire
# drivers have a bus with a device on it. In there test_fw_linux.cpp plays a
# Mac driver whose port passes that device on. Time is counted in
# instructions there, so a busy computer does not disturb the streams; the
# figures say nothing about the speed of a real G4.
#
# QEMU is a qemu-system-ppc built after platform/powerpc/firewire/install-qemu.sh,
# OUT an empty folder, KERNEL by default out/powerpc/vmlinux. Needs the
# packages g++-powerpc-linux-gnu and cpio. Takes about a minute.
set -eu
[ $# -ge 2 ] || { sed -n '2,17s/^# \{0,1\}//p' "$0"; exit 2; }
root=$(cd "$(dirname "$0")/.." && pwd)
qemu=$1
kernel=${3:-$root/out/powerpc/vmlinux}
src=$root/platform/powerpc/firewire
mkdir -p "$2/root/dev"
out=$(cd "$2" && pwd)
powerpc-linux-gnu-g++ -std=c++14 -O2 -Wall -Wextra -static -o "$out/root/init" \
    "$src/test_fw_linux.cpp" "$src/fw_linux.cpp" "$src/fw_ohci.cpp"
powerpc-linux-gnu-gcc -O2 -Wall -Wextra -static -o "$out/root/fw-probe" "$src/fw-probe.c"
[ -e "$out/root/dev/console" ] || mknod "$out/root/dev/console" c 5 1
(cd "$out/root" && find . | cpio --quiet -o -H newc | gzip) > "$out/test.cpio.gz"
timeout "${TIMEOUT:-150}" "$qemu" -audiodev none,id=mute -M mac99 -cpu G4 -m 256 \
    -kernel "$kernel" -initrd "$out/test.cpio.gz" -append 'console=ttyS0,38400 rdinit=/init' \
    -device copland-firewire,test-audio=on -nic none -icount shift=3,sleep=off \
    -display none -serial stdio -monitor none -no-reboot < /dev/null 2>&1 | tr -d '\r' > "$out/log" || true
sed -n '/\/dev\/fw/,$p' "$out/log"
grep -q '^[0-9]* checks, 0 failed$' "$out/log"
