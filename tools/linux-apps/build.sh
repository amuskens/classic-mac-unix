#!/bin/bash
# Called after tools/accounts has bootstrapped the m68k musl compiler.
set -euo pipefail
export REALGCC=m68k-linux-gnu-gcc CC="$WORK/musl-1.2.5-m68k/bin/musl-gcc"
export CFLAGS="-Os -m68030 -static -ffunction-sections -fdata-sections" LDFLAGS="-static -Wl,--gc-sections"
jobs=${JOBS:-4}
dest=$ROOT/usr
repo=$OUT/apps
mkdir -p "$dest/bin" "$repo" "$WORK/apps"
cd "$WORK/apps"
get() {
    local f=$WORK/dl/${1##*/}
    if [ ! -f "$f" ]; then
        curl -fsSL --retry 3 "$1" -o "$f.part"
        echo "$2  $f.part" | sha256sum -c --quiet
        mv "$f.part" "$f"
    fi
    echo "$2  $f" | sha256sum -c --quiet
    tar xf "$f"
}
# Invalidate the cached build when flags, inputs or compiler change.
key=$(cat "$0" "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" | sha256sum | cut -c1-16)
if [ ! -f "$key/done" ]; then
    rm -rf "$key"
    mkdir "$key"
    cd "$key"
    get https://invisible-mirror.net/archives/ncurses/ncurses-6.5.tar.gz 136d91bc269a9a5785e5f9e980bc76ab57428f604ce3e5a5a90cebc767971cc6
    get https://www.nano-editor.org/dist/v8/nano-8.7.tar.xz afd287aa672c48b8e1a93fdb6c6588453d527510d966822b687f2835f0d986e9
    get https://deb.debian.org/debian/pool/main/t/tree/tree_2.2.1.orig.tar.gz 68ac45dc78c0c311ada06200ffc3c285e74223ba208061f8d15ffac25e44b2ec
    get https://www.lua.org/ftp/lua-5.4.8.tar.gz 4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae
    nc=$PWD/nc
    (cd ncurses-6.5
     ./configure -q --host=m68k-linux-gnu --with-build-cc=gcc --prefix="$nc" \
        --without-shared --without-debug --without-ada --without-manpages --without-tests \
        --without-progs --without-cxx --without-cxx-binding --disable-widec --without-termlib \
        --with-default-terminfo-dir=/usr/share/terminfo --with-terminfo-dirs=/usr/share/terminfo
     make -sj"$jobs" libs
     make -s install.libs)
    (cd nano-8.7
     export CPPFLAGS="-I$nc/include -I$nc/include/ncurses -idirafter /usr/m68k-linux-gnu/include"
     export LDFLAGS="$LDFLAGS -L$nc/lib"
     ./configure -q --host=m68k-linux-gnu --enable-tiny --disable-utf8 --disable-nls --disable-dependency-tracking
     make -sj"$jobs")
    make -sC tree-2.2.1 -j"$jobs"
    make -sC lua-5.4.8/src -j"$jobs" CC="$CC" CFLAGS="$CFLAGS -DLUA_USE_POSIX" LDFLAGS="$LDFLAGS" lua
    for bin in nano-8.7/src/nano tree-2.2.1/tree lua-5.4.8/src/lua; do
        m68k-linux-gnu-strip -o "${bin##*/}" "$bin"
        file "${bin##*/}" | grep 'statically linked'
    done
    touch done
else
    cd "$key"
fi
install -m755 nano tree "$dest/bin/"
for term in x/xterm-color x/xterm v/vt100 l/linux; do
    install -Dm644 "/usr/share/terminfo/$term" "$dest/share/terminfo/$term"
done
install -m755 lua "$repo/lua"
(cd "$repo" && sha256sum lua) > "$ROOT/etc/copland-apps.sha256"
install -Dm644 lua-5.4.8/doc/readme.html "$dest/share/doc/lua/readme.html"
install -Dm644 nano-8.7/COPYING "$dest/share/doc/nano/COPYING"
install -Dm644 ncurses-6.5/COPYING "$dest/share/doc/ncurses/COPYING"
install -Dm644 tree-2.2.1/LICENSE "$dest/share/doc/tree/LICENSE"

# Keep the interpreter on the repository host. Only its digest ships on disk.
( source "$(dirname "$0")/python.sh" )
(cd "$repo" && sha256sum python3) >> "$ROOT/etc/copland-apps.sha256"
( source "$(dirname "$0")/git.sh" )
( source "$(dirname "$0")/expedition.sh" )
( source "$(dirname "$0")/mutt.sh" )
