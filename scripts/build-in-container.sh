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
profile=${M68K_PROFILE:-portable}
obj_suffix=
native_flags=(-m68030 -Os)
speed_flags=()
case "$profile" in
    portable) ;;
    quadra)
        # Keep the 040-only binaries out of the IIcx / SE/30 image. Kbuild
        # tracks changes to .config, our two userspace Makefiles do not.
        OUT=$OUT/quadra-speed
        obj_suffix=-quadra
        native_flags=(-m68040 -O2)
        speed_flags=(CPUFLAGS=-m68040 OPT=-O3)
        ;;
    *) echo "M68K_PROFILE must be portable or quadra" >&2; exit 2 ;;
esac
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
    if [ "$profile" = quadra ]; then
        # With only M68040 configured, arch/m68k selects -m68040 and
        # compiles out 030 MMU paths. Keep LC040 software FP support.
        # The tick stays at the fragment's 60 Hz, as on the portable
        # kernel (docs/quadra-speed.md, "A 60 Hz tick on the Quadra");
        # M68K_HZ=100 gives the 100 Hz kernel of up to December 2026.
        sed -e 's/^CONFIG_M68030=y$/CONFIG_M68030=n/' \
            -e 's/^CONFIG_CC_OPTIMIZE_FOR_SIZE=y$/CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE=y/' \
            -e '/^CONFIG_CC_OPTIMIZE_SCHED_TIME_FOR_PERFORMANCE=/d' \
            -e 's/^CONFIG_CGROUP_BASE_CPUTIME_DEFAULT_ON=n$/CONFIG_CGROUP_BASE_CPUTIME_DEFAULT_ON=y/' \
            "$KFRAG" > "$WORK/kernel.fragment.quadra"
        KFRAG=$WORK/kernel.fragment.quadra
    fi
    # M68K_HZ=N: the kernel's tick rate instead of the profile's (60 on
    # both; docs/performance-030.md "A 60 Hz kernel tick").
    if [ -n "${M68K_HZ:-}" ]; then
        case "$M68K_HZ" in *[!0-9]*) echo "M68K_HZ must be a number" >&2; exit 2 ;; esac
        sed -e '/^CONFIG_HZ=/d' "$KFRAG" > "$WORK/kernel.fragment.hz"
        echo "CONFIG_HZ=$M68K_HZ" >> "$WORK/kernel.fragment.hz"
        KFRAG=$WORK/kernel.fragment.hz
    fi
    if [ -n "${KERNEL_EXTRA:-}" ] && [ -f "$SRC/$KERNEL_EXTRA/fragment" ]; then
        cat "$KFRAG" "$SRC/$KERNEL_EXTRA/fragment" > "$WORK/kernel.fragment.test"
        KFRAG=$WORK/kernel.fragment.test
    fi
    make -s allnoconfig KCONFIG_ALLCONFIG="$KFRAG"
    if [ "$profile" = quadra ]; then
        grep -qx CONFIG_CC_OPTIMIZE_FOR_PERFORMANCE=y .config
        grep -qx CONFIG_M68040=y .config
        if grep -qx CONFIG_M68030=y .config; then echo "Unexpected 030 kernel" >&2; exit 1; fi
    fi
    # Report fragment options that did not stick (renamed/unavailable symbols).
    grep -E '^CONFIG_[A-Z0-9_]+=' "$KFRAG" | while IFS= read -r line; do
        sym=${line%%=*}; val=${line#*=}
        if [ "$val" = n ]; then
            grep -q "^$sym=" .config && echo "kconfig: $sym wanted n, got $(grep "^$sym=" .config)"
        else
            grep -qx "$line" .config || echo "kconfig: $line did not stick ($(grep "^$sym=" .config || echo unset))"
        fi
    done || true
    # Build ID: "#ID" in uname -v, /proc/version, the rcS banner and the
    # "Kernel 6.18.68 #ID" line of every oops and panic (patch 0201), so a
    # tester's photo of a crash names the vmlinux that decodes it
    # (out/kernels/ID/). Taken from what goes into the kernel, so an
    # unchanged kernel keeps its ID and is not relinked.
    kbuild_id=${profile:0:1}$( { cat "${KPATCHES[@]}" "$KFRAG"; echo "$KERNEL_VERSION $profile ${M68K_HZ:-}"; } 2>/dev/null | sha256sum | cut -c1-8)
    make -j"$JOBS" KBUILD_BUILD_VERSION="$kbuild_id" vmlinux
    # the ID the vmlinux carries (the one above unless make had nothing to do)
    kbuild_id=$(sed -n 's/^#define UTS_VERSION "#\([^ "]*\).*/\1/p' include/generated/utsversion.h)
    if [ -n "${KERNEL_EXTRA:-}" ]; then
        cp vmlinux "$OUT/vmlinux-test"
        echo "kernel: test kernel (KERNEL_EXTRA=$KERNEL_EXTRA) in out/vmlinux-test"
        exit 0
    fi
    cp vmlinux "$OUT/vmlinux"
    m68k-linux-gnu-strip -o "$OUT/vmlinux.stripped" vmlinux
    gzip -9c "$OUT/vmlinux.stripped" > "$OUT/vmlinux.gz"
    cp .config "$OUT/kernel.config"
    # Keep every kernel's symbols: out/kernels/ID/ (about 2.5 MB each).
    if [ -n "$kbuild_id" ]; then
        mkdir -p "$OUT/kernels/$kbuild_id"
        gzip -9c vmlinux > "$OUT/kernels/$kbuild_id/vmlinux.gz"
        gzip -9c System.map > "$OUT/kernels/$kbuild_id/System.map.gz"
        cp .config "$OUT/kernels/$kbuild_id/kernel.config"
        echo "$kbuild_id" > "$OUT/kernel.id"
        echo "kernel: build ID $kbuild_id (out/kernels/$kbuild_id)"
    else
        echo "kernel: no build ID in include/generated/utsversion.h" >&2
    fi
fi

# --------------------------------------------------------------- busybox
source "$SRC/scripts/busybox-common.sh"

# ---------------------------------------------------------------- macbox
# Native m68k Linux programs from macbox/. The default stays SE/30-safe.
mkdir -p "$OUT/rootfs-extra/usr/bin"
for c in "$SRC"/macbox/*.c; do
    [ -e "$c" ] || continue
    # macbox.c is the from-scratch design skeleton; /usr/bin/macbox is the
    # Basilisk-based build below.
    [ "$(basename "$c")" = macbox.c ] && continue
    # -s: the initramfs is held in RAM, so symbols would cost about
    # 60 KB of every one of these static programs on each RAM-disk boot.
    m68k-linux-gnu-gcc "${native_flags[@]}" -static -s -Wall -fno-delete-null-pointer-checks -Wno-array-bounds -o "$OUT/rootfs-extra/usr/bin/$(basename "$c" .c)" "$c"
done

# Build a fresh classic HFS image for loose System Folders. libhfs only
# runs in the unprivileged helper, never in the desktop server or MacBox.
hfs_tar=$WORK/dl/hfsutils_3.2.6.orig.tar.gz
fetch "https://deb.debian.org/debian/pool/main/h/hfsutils/hfsutils_3.2.6.orig.tar.gz" "$hfs_tar"
echo "bc9d22d6d252b920ec9cdf18e00b7655a6189b3f34f42e58d5bb152957289840  $hfs_tar" | sha256sum -c -
tar -C "$WORK" -xzf "$hfs_tar" hfsutils-3.2.6/libhfs
bash "$SRC/macbox/folder/build.sh" "$WORK/hfsutils-3.2.6" "$OUT/rootfs-extra/usr/bin/macbox-folder"

# macbox (Basilisk II core, native 68k): built in the volume, binary into rootfs
if [ "${SKIP_MACBOX:-0}" != 1 ]; then
    make -C "$SRC/macbox/basilisk" OBJ="$WORK/macbox-obj$obj_suffix" "${speed_flags[@]}" OUT="$OUT/rootfs-extra/usr/bin" -j"$JOBS"
fi
# User accounts: doas and passwd, static musl, set-user-ID (docs/accounts.md)
WORK=$WORK OUT=$OUT SRC=$SRC JOBS=$JOBS bash "$SRC/tools/accounts/build.sh"
# The first-boot import of the user's own Mac ROM (rootfs/etc/init.d/S04macrom),
# static musl from the accounts build, with libhfs
mkdir -p "$OUT/rootfs-extra/usr/sbin"
bash "$SRC/macbox/romimport/build.sh" "$WORK/hfsutils-3.2.6" "$OUT/rootfs-extra/usr/sbin/macrom-import" \
    "$WORK/musl-1.2.5-m68k/bin/musl-gcc"
# The startup extensions of private MacBoxes (docs/control-panels.md):
# libhfs again, static musl, run by the desktop as the session's user
bash "$SRC/macbox/extensions/build.sh" "$WORK/hfsutils-3.2.6" "$OUT/rootfs-extra/usr/bin/macbox-extensions" \
    "$WORK/musl-1.2.5-m68k/bin/musl-gcc"
# copland-update's signature checker and slot tool (docs/update-client.md):
# static musl, so after accounts (about 150 KB together)
sh "$SRC/tools/update/build.sh" --mac "$OUT/rootfs-extra/usr/sbin" "$WORK/musl-1.2.5-m68k/bin/musl-gcc"
# AppleTalk printers for the Macs (docs/appletalk.md): static musl, so after accounts
WORK=$WORK OUT=$OUT SRC=$SRC M68K_PROFILE=$profile bash "$SRC/appletalk/build.sh"
# native desktop (docs/desktop.md): one static binary, clients as symlinks
make -C "$SRC/desktop" OBJ="$WORK/desk-obj$obj_suffix" "${speed_flags[@]}" OUT="$OUT/rootfs-extra/usr/bin" -j"$JOBS"
# print service (docs/printing.md): macprintd, and macprint as a link to it
make -C "$SRC/print" OBJ="$WORK/print-obj$obj_suffix" "${speed_flags[@]}" OUT="$OUT/rootfs-extra/usr/bin" -j"$JOBS"
# Mac ROM (not in git): images/quadra.rom -> /etc/macbox/ROM
# NO_ROM=1 (an image that may leave the owner's hands, docs/universal-image.md
# "Beta images without a ROM"): no ROM and nothing made from one. The user's
# own ROM is installed at first boot (S04macrom). rootfs-extra outlives a
# build, so a ROM from an earlier one is removed first.
rm -f "$OUT/rootfs-extra/etc/macbox/ROM"
if [ "${NO_ROM:-0}" != 1 ] && [ -f "$SRC/images/quadra.rom" ]; then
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
if [ "${NO_ROM:-0}" != 1 ] && [ -f "$SRC/images/quadra.rom" ] && [ -f "$SRC/out/rom-check/widgets.bin" ]; then
    install -D -m 644 "$SRC/out/rom-check/widgets.bin" "$ROOT/usr/share/desktop/widgets.bin"
fi
if [ "${NO_ROM:-0}" = 1 ]; then
    for f in etc/macbox/ROM usr/share/desktop/widgets.bin; do
        [ ! -e "$ROOT/$f" ] || { echo "NO_ROM=1, but the root has /$f" >&2; exit 1; }
    done
    echo "NO_ROM=1: the initramfs has no Mac ROM and no widgets.bin"
fi
# Owners and modes: root, except home folders; doas and passwd set-user-ID
sh "$SRC/tools/accounts/rootfs-perms.sh" "$ROOT"
cd "$ROOT"
# One gzip member per ~512 KB of the archive (scripts/initramfs-pack.py):
# with kernel patch 0175 the kernel frees each member's pages once it is
# unpacked, so a 32 MB machine need not hold the whole compressed copy
# and the unpacked files at once. gzip -dc still gives one cpio archive.
find . -print0 | cpio --null -o -H newc 2>/dev/null > "$WORK/initramfs.cpio"
python3 "$SRC/scripts/initramfs-pack.py" "$WORK/initramfs.cpio" "$OUT/initramfs.cpio.gz"
rm -f "$WORK/initramfs.cpio"
# Without root= the rootfs is tmpfs: every file takes whole 4 KB pages
# (short symlinks live in the inode). Kernel patch 0216 caps it at the RAM
# managed when it is mounted, before the initrd is freed: on a 32 MB QEMU
# q800 32768K less the compressed initrd less about 4765K for the kernel
# and its tables (measured in December 2026). Warn when the files leave
# less than 1 MB of that for what the boot writes to /.
init_kb=$(( $(stat -c %s "$OUT/initramfs.cpio.gz") / 1024 ))
tmpfs_kb=$(find . -type f -printf '%s\n' |
    awk '{ p += int(($1 + 4095) / 4096) } END { print p * 4 }')
cap_kb=$(( 32768 - 4765 - init_kb ))
echo "initramfs: $init_kb KB compressed, $tmpfs_kb KB of file pages unpacked, rootfs cap at 32 MB about $cap_kb KB"
if [ $(( tmpfs_kb + 1024 )) -gt "$cap_kb" ]; then
    echo "WARNING: the initramfs unpacks to $tmpfs_kb KB of files, within 1 MB of the $cap_kb KB rootfs cap of a 32 MB QEMU q800: it may not boot there" >&2
fi

ls -l "$OUT"
