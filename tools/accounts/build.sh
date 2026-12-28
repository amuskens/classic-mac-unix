#!/bin/bash
# Runs inside the build container (scripts/build-in-container.sh). Builds the
# two set-user-ID programs of the account model (docs/accounts.md) into
# $OUT/rootfs-extra/usr/bin:
#   doas    OpenDoas 6.8.2 (shadow passwords, no PAM, no timestamps)
#   passwd  front end that runs BusyBox's passwd applet set-user-ID
# and lowmap, a test: can this user map page 0? (only root may)
# Both are static musl binaries: glibc's static getpwnam/getspnam need NSS
# modules loaded at run time (and glibc no longer has crypt), musl reads
# /etc/passwd, /etc/group and /etc/shadow itself and has crypt() built in.
# Also much smaller (doas ~100 KB, passwd ~17 KB; a static glibc program is ~500 KB).
set -euo pipefail
: "${WORK:?}" "${OUT:?}" "${SRC:?}"
JOBS=${JOBS:-4}
MUSL_VERSION=1.2.5
DOAS_VERSION=6.8.2
# musl.libc.org does not answer from every network; the git snapshot is the
# same tree. Pinned hashes: these become set-user-ID root programs.
MUSL_URL=https://git.musl-libc.org/cgit/musl/snapshot/musl-$MUSL_VERSION.tar.gz
MUSL_SHA256=83ff394502d1c334b040ea9bc66ec48bba453585e25b05f4bde3741d8245d883
DOAS_URL=https://github.com/Duncaen/OpenDoas/releases/download/v$DOAS_VERSION/opendoas-$DOAS_VERSION.tar.xz
DOAS_SHA256=4e98828056d6266bd8f2c93e6ecf12a63a71dbfd70a5ea99ccd4ab6d0745adf0

get() { # url file sha256
    local f=$WORK/dl/$2
    [ -f "$f" ] || curl -fL --retry 3 -o "$f.part" "$1" && { [ -f "$f" ] || mv "$f.part" "$f"; }
    echo "$3  $f" | sha256sum -c --quiet - || { echo "accounts: bad checksum: $f" >&2; rm -f "$f"; exit 1; }
}
mkdir -p "$WORK/dl"

# ------------------------------------------------------------------ musl
MUSL=$WORK/musl-$MUSL_VERSION-m68k      # installed sysroot (cached)
if [ ! -x "$MUSL/bin/musl-gcc" ]; then
    get "$MUSL_URL" "musl-$MUSL_VERSION.tar.gz" "$MUSL_SHA256"
    rm -rf "$WORK/musl-$MUSL_VERSION"
    tar -C "$WORK" -xf "$WORK/dl/musl-$MUSL_VERSION.tar.gz"
    cd "$WORK/musl-$MUSL_VERSION"
    ./configure --target=m68k-linux-gnu CC=m68k-linux-gnu-gcc CFLAGS="-Os -m68030" \
        --prefix="$MUSL" --disable-shared >/dev/null
    # (musl's own warnings: log only)
    make -s -j"$JOBS" > "$WORK/musl-build.log" 2>&1 || { tail -40 "$WORK/musl-build.log"; exit 1; }
    make -s install >/dev/null
fi
MCC="$MUSL/bin/musl-gcc"
export REALGCC=m68k-linux-gnu-gcc
CFL="-Os -m68030 -static -Wall"

mkdir -p "$OUT/rootfs-extra/usr/bin"

# Only the desktop server checks passwords. No setuid bit.
"$MCC" $CFL -o "$OUT/rootfs-extra/usr/bin/desk-auth" "$SRC/tools/accounts/desk-auth.c"
m68k-linux-gnu-strip "$OUT/rootfs-extra/usr/bin/desk-auth"

# ---------------------------------------------------------------- passwd
"$MCC" $CFL -o "$OUT/rootfs-extra/usr/bin/passwd" "$SRC/tools/accounts/passwd-suid.c"
m68k-linux-gnu-strip "$OUT/rootfs-extra/usr/bin/passwd"

# ---------------------------------------------------------------- lowmap
# test: can this user map page 0? (only root may)
"$MCC" $CFL -o "$OUT/rootfs-extra/usr/bin/lowmap" "$SRC/tools/accounts/lowmap.c"
m68k-linux-gnu-strip "$OUT/rootfs-extra/usr/bin/lowmap"

# ------------------------------------------------------------------ doas
D=$WORK/opendoas-$DOAS_VERSION
want=$(cat "$SRC"/tools/accounts/opendoas-*.patch | sha256sum | cut -c1-16)
if [ "$(cat "$D/.patched" 2>/dev/null)" != "$want" ]; then
    get "$DOAS_URL" "opendoas-$DOAS_VERSION.tar.xz" "$DOAS_SHA256"
    rm -rf "$D"
    tar -C "$WORK" -xf "$WORK/dl/opendoas-$DOAS_VERSION.tar.xz"
    for p in "$SRC"/tools/accounts/opendoas-*.patch; do patch -d "$D" -p1 -s < "$p"; done
    echo "$want" > "$D/.patched"
fi
cd "$D"
if [ ! -f config.mk ]; then
    CC="$MCC" CFLAGS="-Os -m68030" ./configure --without-pam --with-shadow --enable-static \
        --prefix=/usr --sysconfdir=/etc > configure.log 2>&1 || { cat configure.log; exit 1; }
fi
make -s CC="$MCC" -j"$JOBS" doas
cp doas "$OUT/rootfs-extra/usr/bin/doas"
m68k-linux-gnu-strip "$OUT/rootfs-extra/usr/bin/doas"
ls -l "$OUT/rootfs-extra/usr/bin/doas" "$OUT/rootfs-extra/usr/bin/passwd"
