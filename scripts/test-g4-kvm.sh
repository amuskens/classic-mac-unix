#!/bin/bash
# Smoke-test the private RAM image with no host disks or network.
set -euo pipefail
umask 077
cd /src/out/powerpc-lab/experimental
work=$(mktemp -d)
archive=${1:-live}
kernel=${2:-vmlinux}
# Exercise the real early init path up to (but excluding) networking.
sed '/authorized_keys/,$d' /src/platform/powerpc/init >"$work/check"
cat >>"$work/check" <<'EOF'
test -s /etc/remote/authorized_keys || poweroff -f
su mac -c '
    set -e
    test "$(id -u)" = 501
    cd /opt/classic
    test -x viewer
    test -x /usr/bin/desk
    test -x /usr/bin/classic
    if test -r cold.qcow2; then
        test ! -w cold.qcow2
        test -r tools.qcow2
        test -r quick.qcow2
        test -r quicktools.qcow2
        test ! -w tools.qcow2
        test -x finder-time
        test -x /usr/bin/classic-time
        test -x ppcfuse
    elif test -r 81; then
        test -r 753
        test -x qemu
    else
        test -r cd92
        test -r 92
    fi
    if test -x ppc; then
        ./lib/ld.so.1 --library-path ./lib ./ppc -accel help | grep -qx kvm
        if test -x ppcfuse; then
            ./lib/ld.so.1 --library-path ./lib ./ppcfuse -accel help | grep -qx tcg
        fi
    fi
    /usr/bin/kvm-smoke --core && echo G4-USER-PASS
'
poweroff -f
EOF
chmod 755 "$work/check"
cat "$archive.gz" >"$work/check.gz"
(cd "$work"; echo check | cpio --quiet -o -H newc | gzip -1) >>"$work/check.gz"
log="user-$archive-$kernel.log"
timeout -k 5 140 /work/build-arm/qemu-system-ppc -L ../classic \
    -M mac99,via=pmu -cpu G4 -m 768 -kernel "$kernel" -initrd "$work/check.gz" \
    -append 'console=ttyS0,38400 rdinit=/check copland_kvm=1' \
    -nic none -display none -serial stdio -monitor none >"$log" 2>&1
grep 'G4-USER-PASS' "$log"
