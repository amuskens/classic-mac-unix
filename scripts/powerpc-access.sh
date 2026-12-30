#!/bin/bash
# Sourced only for private test media. The client private key stays on the host.
mkdir -p "$ROOT/usr/sbin" "$ROOT/etc/remote"
if [ ! -x /work/dropbear-ppc ]; then
(
cd /work
v=dropbear-2026.95
mkdir -p dl
test -f dl/$v.tar.bz2 || curl -fL --retry 3 https://matt.ucc.asn.au/dropbear/releases/$v.tar.bz2 -o dl/$v.tar.bz2.part
test -f dl/$v.tar.bz2 || mv dl/$v.tar.bz2.part dl/$v.tar.bz2
echo "931b8ed5e8f5493951af656bf0e52164e7cc49a073f8942fabb580472680ad36  dl/$v.tar.bz2" | sha256sum -c
tar xf dl/$v.tar.bz2
cd "$v"
cat >localoptions.h <<END
#define DROPBEAR_SVR_PASSWORD_AUTH 0
#define DROPBEAR_SVR_AGENTFWD 0
#define DROPBEAR_SVR_REMOTETCPFWD 0
#define DROPBEAR_SVR_REMOTESTREAMFWD 0
#define DROPBEAR_SVR_LOCALTCPFWD 0
#define DROPBEAR_SVR_LOCALSTREAMFWD 1
END
CFLAGS="-mcpu=powerpc -Os" ./configure -q --host=powerpc-linux-gnu --disable-zlib --disable-syslog --disable-lastlog --disable-wtmp --disable-utmp --disable-wtmpx --disable-utmpx
rm -f dropbearmulti
make -s -j4 LDFLAGS="-static -no-pie" PROGRAMS="dropbear dropbearkey" MULTI=1 STATIC=1
powerpc-linux-gnu-strip -o /work/dropbear-ppc dropbearmulti
)
fi
install -m755 /work/dropbear-ppc "$ROOT/usr/sbin/dropbear"
ln -sf dropbear "$ROOT/usr/sbin/dropbearkey"
install -m755 "$SRC/rootfs/usr/sbin/desk-ssh" "$ROOT/usr/sbin/"
install -m644 /access/id.pub "$ROOT/etc/remote/authorized_keys"
echo "quadra-remote:x:781:mac" >> "$ROOT/etc/group"
echo 1 > "$ROOT/etc/remote/mode"

# musl supplies crypt() for the desktop lock screen.
if [ ! -x /work/musl/bin/musl-gcc ]; then
(
    cd /work
    # The release tarball and the git snapshot are the same tree, each
    # pinned (tools/accounts/build.sh); the snapshot URL answers 401 now.
    fetch https://musl.libc.org/releases/musl-1.2.5.tar.gz dl/musl-1.2.5.tar.gz ||
        fetch https://git.musl-libc.org/cgit/musl/snapshot/musl-1.2.5.tar.gz dl/musl-1.2.5.tar.gz
    { echo "a9a118bbe84d8764da0ea0d28b3ab3fae8477fc7e4085d90102b8596fc7c75e4  dl/musl-1.2.5.tar.gz" | sha256sum -c ||
      echo "83ff394502d1c334b040ea9bc66ec48bba453585e25b05f4bde3741d8245d883  dl/musl-1.2.5.tar.gz" | sha256sum -c; }
    tar xf dl/musl-1.2.5.tar.gz
    cd musl-1.2.5
    ./configure --target=powerpc-linux-gnu CC=powerpc-linux-gnu-gcc CFLAGS="-Os -mlong-double-64" --prefix=/work/musl --disable-shared
    make -s -j"$JOBS"
    make -s install
)
fi
REALGCC=powerpc-linux-gnu-gcc /work/musl/bin/musl-gcc -mlong-double-64 -static -Os -s -o "$ROOT/usr/bin/desk-auth" "$SRC/tools/accounts/desk-auth.c"
install -m600 /access/shadow "$ROOT/etc/shadow"
install -m755 "$SRC/rootfs/etc/udhcpc.script" "$ROOT/etc/udhcpc.script"
install -m755 "$SRC/rootfs/usr/bin/deskstat" "$ROOT/usr/bin/"
install -m755 "$SRC/platform/powerpc/g4-info" "$SRC/platform/powerpc/pci-report" "$ROOT/usr/bin/"
sed -i 's|::askfirst:/bin/sh|::askfirst:/bin/login|' "$ROOT/etc/inittab"
if [ -d /access/apps ]; then
    mkdir -p "$ROOT/home/mac/Classic Apps"
    cp -R /access/apps/. "$ROOT/home/mac/Classic Apps/"
    chown -R 501:20 "$ROOT/home/mac/Classic Apps"
fi
