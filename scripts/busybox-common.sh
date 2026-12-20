# Sourced by the Linux build scripts after they set ARCH, CROSS_COMPILE,
# SRC, WORK, BUSYBOX_VERSION, JOBS and fetch(). Leaves ROOT ready for overlays.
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
