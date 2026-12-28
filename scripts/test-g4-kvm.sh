#!/bin/bash
# Smoke-test the private RAM image with no host disks or network.
# test-g4-kvm.sh [ARCHIVE [KERNEL [OLD-KERNEL]]]: OLD-KERNEL, one without the
# KVM PR magic page, gets a second boot that checks QEMU refuses the page.
set -euo pipefail
umask 077
cd /src/out/powerpc-lab/experimental
work=$(mktemp -d)
archive=${1:-live}
kernel=${2:-vmlinux}
old=${3:-}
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
    export MAGIC_FW=/kvm-magic-fw.elf MAGIC_FW_LOW=/kvm-magic-fw-low.elf
    if ! test -x ppc; then
        echo "G4-MAGIC-SKIP: no /opt/classic/ppc"
    elif grep -qw magic_old /proc/cmdline; then
        /kvm-magic-test old && echo G4-MAGIC-PASS
    else
        /kvm-magic-test && echo G4-MAGIC-PASS
    fi
'
poweroff -f
EOF
chmod 755 "$work/check"
install -m 755 /src/platform/powerpc/classic/kvm-magic-test "$work/"
install -m 644 kvm-magic-fw.elf kvm-magic-fw-low.elf "$work/"
cat "$archive.gz" >"$work/check.gz"
(cd "$work"; printf '%s\n' check kvm-magic-test kvm-magic-fw.elf kvm-magic-fw-low.elf |
    cpio --quiet -o -H newc | gzip -1) \
    >>"$work/check.gz"
# boot KERNEL LOG [APPEND]. The magic page test adds about 2 minutes nested.
boot() {
    timeout -k 5 900 /work/build-arm/qemu-system-ppc -L ../classic \
        -M mac99,via=pmu -cpu G4 -m 768 -kernel "$1" -initrd "$work/check.gz" \
        -append "console=ttyS0,38400 rdinit=/check copland_kvm=1 ${3:-}" \
        -nic none -display none -serial stdio -monitor none >"$2" 2>&1
    grep 'G4-USER-PASS' "$2"
    grep -E 'G4-MAGIC-(PASS|SKIP)' "$2"
}
boot "$kernel" "user-$archive-$kernel.log"
if [ -n "$old" ]; then boot "$old" "user-$archive-$old-old.log" magic_old; fi
