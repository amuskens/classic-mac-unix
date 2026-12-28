#!/bin/bash
set -euo pipefail
export ARCH=powerpc CROSS_COMPILE=powerpc-linux-gnu-
KERNEL_VERSION=${KERNEL_VERSION:-6.18.68}
BUSYBOX_VERSION=${BUSYBOX_VERSION:-1.38.0}
JOBS=${JOBS:-$(nproc)}
SRC=/src
WORK=/work
OUT=/src/out/powerpc
if [ -d /access ]; then OUT=/src/out/powerpc-lab; fi
mkdir -p "$OUT" "$WORK/dl"
fetch() {
    if [ ! -s "$2" ]; then
        curl -fL --retry 3 "$1" -o "$2.part"
        mv "$2.part" "$2"
    fi
}
KDIR=$WORK/linux-$KERNEL_VERSION
if [ "${SKIP_KERNEL:-0}" != 1 ]; then
    if [ ! -d "$KDIR" ]; then
        fetch "https://cdn.kernel.org/pub/linux/kernel/v${KERNEL_VERSION%%.*}.x/linux-$KERNEL_VERSION.tar.xz" "$WORK/dl/linux-$KERNEL_VERSION.tar.xz"
        tar -C "$WORK" -xf "$WORK/dl/linux-$KERNEL_VERSION.tar.xz"
    fi
    cd "$KDIR"
    make -s allnoconfig KCONFIG_ALLCONFIG="$SRC/config/powerpc.fragment"
    sh "$SRC/scripts/check-kernel-config.sh" "$SRC/config/powerpc.fragment" .config
    make -s -j"$JOBS" vmlinux
    cp .config "$OUT/kernel.config"
    powerpc-linux-gnu-strip -o "$OUT/vmlinux" vmlinux
fi
# --------------------------------------------------------------- busybox
source "$SRC/scripts/busybox-common.sh"
make -C "$SRC/desktop" -j"$JOBS" DESK_CROSS="$CROSS_COMPILE" CPUFLAGS=-mcpu=powerpc \
    OBJ="$WORK/desktop" OUT="$ROOT/usr/bin"
"${CROSS_COMPILE}gcc" -O2 -Wall -mcpu=powerpc -static -s -o "$ROOT/usr/bin/fw-probe" \
    "$SRC/platform/powerpc/firewire/fw-probe.c"
mkdir -p "$ROOT"/{dev,proc,sys,tmp,run,root,mnt,var/log,etc/desk,usr/share/desktop}
chmod 1777 "$ROOT/tmp"
cp "$SRC"/rootfs/etc/{group,passwd,os-release} "$ROOT/etc/"
cp -a "$SRC/rootfs/home" "$ROOT/"
chown -R 501:20 "$ROOT/home/mac"
cp -R "$SRC/rootfs/usr/share/desk" "$ROOT/usr/share/"
cp "$SRC"/desktop/blue-ridge-*.idx "$ROOT/usr/share/desktop/"
install -m 755 "$SRC/platform/powerpc/init" "$ROOT/init"
cp "$SRC/platform/powerpc/inittab" "$ROOT/etc/"
echo deskfinder > "$ROOT/etc/desk/session"
if [ -d /access ]; then source "$SRC/scripts/powerpc-access.sh"; fi
cd "$ROOT"
find . -print0 | cpio --null -o -H newc | gzip -6 > "$OUT/initramfs.cpio.gz"
file "$ROOT/bin/busybox" "$ROOT/usr/bin/desk" "$OUT/vmlinux"
