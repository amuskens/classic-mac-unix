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
# Apply patches/kernel/*.patch idempotently. $KDIR/.apple-linux-patches/ keeps
# the set that is applied (copies + hash). When the set changes, the old one
# is reverse-applied (keeping the objects of untouched files), then the new
# one applied; if that fails, the tree is extracted afresh.
# KERNEL_EXTRA=<dir in this repo>: also apply <dir>/*.patch and <dir>/fragment
# and write out/vmlinux-test only (test-only kernels, e.g.
# tools/nubus-testcard/kernel); the next normal build reverts them.
KPATCHES=("$SRC"/patches/kernel/*.patch)
[ -n "${KERNEL_EXTRA:-}" ] && KPATCHES+=("$SRC/$KERNEL_EXTRA"/*.patch)
kernel_patches() {
    local st=$KDIR/.apple-linux-patches want p
    want=$(cat "${KPATCHES[@]}" 2>/dev/null | sha256sum | cut -c1-16)
    [ "$(cat "$st/hash" 2>/dev/null)" = "$want" ] && return 0
    if [ -d "$st" ]; then
        for p in $(ls -r "$st"/*.patch 2>/dev/null); do
            patch -d "$KDIR" -p1 -R -s -f --dry-run < "$p" >/dev/null || return 1
            patch -d "$KDIR" -p1 -R -s -f --no-backup-if-mismatch < "$p" || return 1
            echo "kernel: reverted $(basename "$p")"
        done
    fi
    rm -rf "$st"; mkdir -p "$st"
    for p in "${KPATCHES[@]}"; do
        [ -e "$p" ] || continue
        patch -d "$KDIR" -p1 -N -s -f --dry-run < "$p" >/dev/null || return 1
        patch -d "$KDIR" -p1 -N -s -f --no-backup-if-mismatch < "$p" || return 1
        cp "$p" "$st/"
        echo "kernel: applied $(basename "$p")"
    done
    echo "$want" > "$st/hash"
}
if [ "${SKIP_KERNEL:-0}" != 1 ]; then
    if ! kernel_patches; then
        echo "kernel: patch set does not apply to $KDIR; extracting a fresh tree"
        rm -rf "$KDIR"
        tar -C "$WORK" -xf "$WORK/dl/linux-$KERNEL_VERSION.tar.xz"
        kernel_patches || { echo "kernel: patches/kernel/*.patch do not apply" >&2; exit 1; }
    fi
    cd "$KDIR"
    KFRAG=$SRC/config/kernel.fragment
    if [ -n "${KERNEL_EXTRA:-}" ] && [ -f "$SRC/$KERNEL_EXTRA/fragment" ]; then
        KFRAG=$WORK/kernel.fragment.test
        cat "$SRC/config/kernel.fragment" "$SRC/$KERNEL_EXTRA/fragment" > "$KFRAG"
    fi
    make -s allnoconfig KCONFIG_ALLCONFIG="$KFRAG"
    # Report fragment options that did not stick (renamed/unavailable symbols).
    grep -E '^CONFIG_[A-Z0-9_]+=' "$KFRAG" | while IFS= read -r line; do
        sym=${line%%=*}; val=${line#*=}
        if [ "$val" = n ]; then
            grep -q "^$sym=" .config && echo "kconfig: $sym wanted n, got $(grep "^$sym=" .config)"
        else
            grep -qx "$line" .config || echo "kconfig: $line did not stick ($(grep "^$sym=" .config || echo unset))"
        fi
    done || true
    make -j"$JOBS" vmlinux
    if [ -n "${KERNEL_EXTRA:-}" ]; then
        cp vmlinux "$OUT/vmlinux-test"
        echo "kernel: test kernel (KERNEL_EXTRA=$KERNEL_EXTRA) in out/vmlinux-test"
        exit 0
    fi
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
# native desktop (docs/desktop.md): one static binary, clients as symlinks
make -C "$SRC/desktop" OBJ="$WORK/desk-obj" OUT="$OUT/rootfs-extra/usr/bin" -j"$JOBS"
# Mac ROM (not in git): images/quadra.rom -> /etc/macbox/ROM
if [ -f "$SRC/images/quadra.rom" ]; then
    mkdir -p "$OUT/rootfs-extra/etc/macbox"
    # A root-owned, read-only ROM lets each Mac map the same pages and
    # keep its patched bytes private.
    install -m 0444 "$SRC/images/quadra.rom" "$OUT/rootfs-extra/etc/macbox/ROM"
fi

# --------------------------------------------------------------- e2fsck
# Static m68k e2fsck for the ext2 root on disk (scripts/make-hda.sh puts it
# into the disk's root filesystem; /init runs "e2fsck -p" before mounting /
# read-write). Not in the initramfs: it would only cost RAM there.
E2FS_VERSION=${E2FS_VERSION:-1.47.2}
E2FS_SHA256=08242e64ca0e8194d9c1caad49762b19209a06318199b63ce74ae4ef2d74e63c
EDIR=$WORK/e2fsprogs-$E2FS_VERSION
if [ "${SKIP_E2FSCK:-0}" != 1 ] && [ ! -x "$WORK/e2fsck.static" ]; then
    fetch "https://mirrors.edge.kernel.org/pub/linux/kernel/people/tytso/e2fsprogs/v$E2FS_VERSION/e2fsprogs-$E2FS_VERSION.tar.xz" \
          "$WORK/dl/e2fsprogs-$E2FS_VERSION.tar.xz"
    if [ "$E2FS_VERSION" = 1.47.2 ]; then
        echo "$E2FS_SHA256  $WORK/dl/e2fsprogs-$E2FS_VERSION.tar.xz" | sha256sum -c --quiet
    fi
    rm -rf "$EDIR" && tar -C "$WORK" -xf "$WORK/dl/e2fsprogs-$E2FS_VERSION.tar.xz"
    (cd "$EDIR" && CFLAGS="-m68030 -Os" ./configure -q --host=m68k-linux-gnu --disable-nls \
        --disable-fuse2fs --disable-uuidd --disable-fsck --disable-defrag --disable-imager \
        --disable-resizer --disable-debugfs --disable-e2initrd-helper --disable-tdb \
        --disable-elf-shlibs --without-libarchive --without-udev-rules-dir \
        --without-crond-dir --without-systemd-unit-dir >/dev/null &&
     make -s -j"$JOBS" libs >/dev/null && make -s -C e2fsck e2fsck.static >/dev/null)
    m68k-linux-gnu-strip -o "$WORK/e2fsck.static" "$EDIR/e2fsck/e2fsck.static"
fi
if [ -x "$WORK/e2fsck.static" ]; then
    mkdir -p "$OUT/e2fsck" && cp "$WORK/e2fsck.static" "$OUT/e2fsck/e2fsck"
fi

# --------------------------------------------------------------- rootfs
mkdir -p "$ROOT"/{dev,proc,sys,tmp,run,root,mnt,var/log,etc}
rsync -a "$SRC/rootfs/" "$ROOT/"
if [ "${LINUX_APPS:-1}" = 1 ]; then
    WORK=$WORK OUT=$OUT ROOT=$ROOT JOBS=$JOBS bash "$SRC/tools/linux-apps/build.sh"
fi
# Optional extra binaries (e.g. macbox) built for m68k
if [ -d "$OUT/rootfs-extra" ]; then rsync -a "$OUT/rootfs-extra/" "$ROOT/"; fi
# Optional, locally generated System 7 control bitmaps. Keep these out
# of the binary and the source tree, just like the user-supplied ROM.
if [ -f "$SRC/images/quadra.rom" ] && [ -f "$OUT/rom-check/widgets.bin" ]; then
    install -D -m 644 "$OUT/rom-check/widgets.bin" "$ROOT/usr/share/desktop/widgets.bin"
fi
# Owners and modes: root, except home folders; doas and passwd set-user-ID
sh "$SRC/tools/accounts/rootfs-perms.sh" "$ROOT"
cd "$ROOT"
find . -print0 | cpio --null -o -H newc 2>/dev/null | gzip -9 > "$OUT/initramfs.cpio.gz"

ls -l "$OUT"
