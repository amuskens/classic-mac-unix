#!/bin/bash
# Smoke-test the private RAM image with no host disks or network.
set -euo pipefail
umask 077
cd /src/out/powerpc-lab/experimental
work=$(mktemp -d)
# Exercise the real early init path up to (but excluding) networking.
sed '/authorized_keys/,$d' /src/platform/powerpc/init >"$work/check"
cat >>"$work/check" <<'EOF'
su mac -c '
    set -e
    test "$(id -u)" = 501
    cd /opt/classic
    test -r cd92 && test -r 92 || exit 1
    test -x viewer
    ./lib/ld.so.1 --library-path ./lib ./ppc -accel help | grep -qx kvm
    /usr/bin/kvm-smoke && echo G4-USER-PASS
'
poweroff -f
EOF
chmod 755 "$work/check"
cat live.gz >"$work/check.gz"
(cd "$work"; echo check | cpio --quiet -o -H newc | gzip -1) >>"$work/check.gz"
timeout -k 5 90 /work/build-arm/qemu-system-ppc -L ../classic \
    -M mac99,via=pmu -cpu G4 -m 768 -kernel vmlinux -initrd "$work/check.gz" \
    -append 'console=ttyS0,38400 rdinit=/check copland_kvm=1' \
    -nic none -display none -serial stdio -monitor none >user-test.log 2>&1
grep 'G4-USER-PASS' user-test.log
