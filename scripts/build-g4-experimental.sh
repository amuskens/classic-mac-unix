#!/bin/bash
# Run in the existing private g4-qbuild container, with /src and /work mounted.
set -euo pipefail
export ARCH=powerpc CROSS_COMPILE=powerpc-linux-gnu-
lab=/src/out/powerpc-lab
out=$lab/experimental
mkdir -p "$out" /work/build-g4
cd /work/build-g4
export PKG_CONFIG=pkg-config
test -e /work/sys/lib || ln -s usr/lib /work/sys/lib
export PKG_CONFIG_LIBDIR=/work/sys/usr/lib/powerpc-linux-gnu/pkgconfig:/work/sys/usr/share/pkgconfig PKG_CONFIG_SYSROOT_DIR=/work/sys
/work/qemu-7.2.20/configure \
    --cross-prefix=powerpc-linux-gnu- \
    --cpu=ppc \
    '--extra-cflags=--sysroot=/work/sys -I/work/sys/usr/include -I/work/sys/usr/include/powerpc-linux-gnu -O3 -mcpu=7450' \
    '--extra-ldflags=-L/work/sys/usr/lib/powerpc-linux-gnu -Wl,-rpath-link,/work/sys/usr/lib/powerpc-linux-gnu' \
    --target-list=ppc-softmmu \
    --disable-docs \
    --disable-werror \
    --disable-debug-info \
    --disable-tools \
    --disable-user \
    --disable-guest-agent \
    --disable-modules \
    --without-default-features \
    --enable-fdt=system \
    --enable-vnc \
    --enable-tcg \
    --enable-kvm \
    --disable-slirp \
    --disable-pie
ninja -j"${JOBS:-6}" qemu-system-ppc
powerpc-linux-gnu-strip -o "$out/ppc" qemu-system-ppc
make -C /src/desktop -j"${JOBS:-6}" DESK_CROSS=powerpc-linux-gnu- CPUFLAGS=-mcpu=powerpc \
    OBJ=/work/desktop-g4 OUT=/work/g4test-bin
src=/src/platform/powerpc/classic
powerpc-linux-gnu-gcc -Wall -O3 -mcpu=7450 -static -s -I/src/desktop/src \
    "$src/viewer.c" /work/desktop-g4/{deskc,gfx,clip,vt}.o -o "$out/viewer"
install "$src/fast" "$src/classic" "$out/"
cd /work/linux-6.18.68
# Use a private config and restore the shared kernel configuration afterwards.
cp .config "$out/previous.config"
trap 'cp "$out/previous.config" .config' EXIT
cp "$lab/kernel.config" .config
scripts/config -e VIRTUALIZATION -e KVM_BOOK3S_32 -e KEXEC
make -s olddefconfig
grep -qx CONFIG_KVM_BOOK3S_32=y .config
make -s -j"${JOBS:-6}" vmlinux
cp .config "$out/kernel.config"
powerpc-linux-gnu-strip -o "$out/vmlinux" vmlinux
cd "$out"
mkdir -p probe/dev
powerpc-linux-gnu-gcc -Wall -O2 -static -s /src/platform/powerpc/classic/kvm-smoke.c -o probe/init
printf '%s\n' 'dir /dev 755 0 0' 'nod /dev/console 600 0 0 c 5 1' \
    "file /init $out/probe/init 755 0 0" >probe.list
/work/linux-6.18.68/usr/gen_init_cpio probe.list | gzip -1 >probe.gz
timeout 60 /work/build-arm/qemu-system-ppc -L "$lab/classic" \
    -M mac99,via=pmu -cpu G4 -m 256 -kernel vmlinux -initrd probe.gz \
    -append console=ttyS0,38400 -nic none -display none -serial stdio -monitor none \
    >probe.log 2>&1
grep 'KVM PASS' probe.log
