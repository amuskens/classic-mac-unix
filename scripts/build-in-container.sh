#!/bin/bash
# Runs inside the docker image (see scripts/build.sh). Builds:
#   out/vmlinux             - m68k Mac kernel (030 + 040)
#   out/initramfs.cpio.gz   - BusyBox userland + rootfs/ overlay
set -euo pipefail

KERNEL_VERSION=${KERNEL_VERSION:-6.18.68}
BUSYBOX_VERSION=${BUSYBOX_VERSION:-1.38.0}
JOBS=${JOBS:-$(nproc)}

SRC=/src            # this repo (read-only mount)
WORK=/work          # persistent build cache volume
OUT=$SRC/out
mkdir -p "$WORK/dl" "$OUT"

fetch() { # url dest
    [ -f "$2" ] || curl -fL --retry 3 -o "$2.part" "$1" && { [ -f "$2" ] || mv "$2.part" "$2"; }
}

# ---------------------------------------------------------------- kernel
KDIR=$WORK/linux-$KERNEL_VERSION
if [ ! -d "$KDIR" ] && [ "${SKIP_KERNEL:-0}" != 1 ]; then
    fetch "https://cdn.kernel.org/pub/linux/kernel/v${KERNEL_VERSION%%.*}.x/linux-$KERNEL_VERSION.tar.xz" \
          "$WORK/dl/linux-$KERNEL_VERSION.tar.xz"
    tar -C "$WORK" -xf "$WORK/dl/linux-$KERNEL_VERSION.tar.xz"
fi
if [ "${SKIP_KERNEL:-0}" != 1 ]; then
    cd "$KDIR"
    make -s allnoconfig KCONFIG_ALLCONFIG="$SRC/config/kernel.fragment"
    # Report fragment options that did not stick (renamed/unavailable symbols).
    grep -E '^CONFIG_[A-Z0-9_]+=' "$SRC/config/kernel.fragment" | while IFS= read -r line; do
        sym=${line%%=*}; val=${line#*=}
        if [ "$val" = n ]; then
            grep -q "^$sym=" .config && echo "kconfig: $sym wanted n, got $(grep "^$sym=" .config)"
        else
            grep -qx "$line" .config || echo "kconfig: $line did not stick ($(grep "^$sym=" .config || echo unset))"
        fi
    done || true
    make -j"$JOBS" vmlinux
    cp vmlinux "$OUT/vmlinux"
    m68k-linux-gnu-strip -o "$OUT/vmlinux.stripped" vmlinux
    gzip -9c "$OUT/vmlinux.stripped" > "$OUT/vmlinux.gz"
    cp .config "$OUT/kernel.config"
fi

# --------------------------------------------------------------- busybox
BDIR=$WORK/busybox-$BUSYBOX_VERSION
if [ ! -d "$BDIR" ]; then
    fetch "https://busybox.net/downloads/busybox-$BUSYBOX_VERSION.tar.bz2" \
          "$WORK/dl/busybox-$BUSYBOX_VERSION.tar.bz2"
    tar -C "$WORK" -xf "$WORK/dl/busybox-$BUSYBOX_VERSION.tar.bz2"
fi
cd "$BDIR"
if [ ! -f .config ] || [ "$SRC/config/busybox.fragment" -nt .config ]; then
    make -s defconfig
    while IFS= read -r line; do
        case "$line" in ''|'#'*) continue;; esac
        sym=${line%%=*}
        sed -i "/^$sym=/d; /^# $sym is not set/d" .config
        if [ "${line#*=}" = n ]; then echo "# $sym is not set" >> .config; else echo "$line" >> .config; fi
    done < "$SRC/config/busybox.fragment"
    # (yes gets SIGPIPE when oldconfig exits; don't let pipefail kill us)
    set +o pipefail; yes '' | make -s oldconfig >/dev/null; set -o pipefail
    grep -q '^CONFIG_STATIC=y' .config || { echo "busybox: config failed" >&2; exit 1; }
fi
make -j"$JOBS" -s
ROOT=$WORK/rootfs
rm -rf "$ROOT"
make -s CONFIG_PREFIX="$ROOT" install >/dev/null

# ---------------------------------------------------------------- macbox
# Native m68k Linux programs from macbox/. -m68030 keeps them SE/30-safe.
mkdir -p "$OUT/rootfs-extra/usr/bin"
for c in "$SRC"/macbox/*.c; do
    [ -e "$c" ] || continue
    # macbox.c is the from-scratch design skeleton; /usr/bin/macbox is the
    # Basilisk-based build below.
    [ "$(basename "$c")" = macbox.c ] && continue
    m68k-linux-gnu-gcc -m68030 -Os -static -Wall -fno-delete-null-pointer-checks -Wno-array-bounds -o "$OUT/rootfs-extra/usr/bin/$(basename "$c" .c)" "$c"
done

# macbox (Basilisk II core, native 68k): built in the volume, binary into rootfs
if [ "${SKIP_MACBOX:-0}" != 1 ]; then
    make -C "$SRC/macbox/basilisk" OBJ="$WORK/macbox-obj" OUT="$OUT/rootfs-extra/usr/bin" -j"$JOBS"
fi
# User accounts: doas and passwd, static musl, set-user-ID (docs/accounts.md)
WORK=$WORK OUT=$OUT SRC=$SRC JOBS=$JOBS bash "$SRC/tools/accounts/build.sh"
# Mac ROM (not in git): images/quadra.rom -> /etc/macbox/ROM
if [ -f "$SRC/images/quadra.rom" ]; then
    mkdir -p "$OUT/rootfs-extra/etc/macbox"
    cp "$SRC/images/quadra.rom" "$OUT/rootfs-extra/etc/macbox/ROM"
fi

# --------------------------------------------------------------- rootfs
mkdir -p "$ROOT"/{dev,proc,sys,tmp,run,root,mnt,var/log,etc}
rsync -a "$SRC/rootfs/" "$ROOT/"
# Optional extra binaries (e.g. macbox) built for m68k
if [ -d "$OUT/rootfs-extra" ]; then rsync -a "$OUT/rootfs-extra/" "$ROOT/"; fi
# Owners and modes: root, except home folders; doas and passwd set-user-ID
sh "$SRC/tools/accounts/rootfs-perms.sh" "$ROOT"
cd "$ROOT"
find . -print0 | cpio --null -o -H newc 2>/dev/null | gzip -9 > "$OUT/initramfs.cpio.gz"

ls -l "$OUT"
