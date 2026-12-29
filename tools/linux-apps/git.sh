# Sourced in a subshell by build.sh. Native Git and its optional HTTPS
# transport are standalone executables for the per-user app catalog.
set -euo pipefail
export AR=m68k-linux-gnu-ar RANLIB=m68k-linux-gnu-ranlib
key=$(cat "${BASH_SOURCE[0]}" "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" | sha256sum | cut -c1-16)
base="$WORK/apps/git-$key"
if [ ! -f "$base/done" ]; then
    rm -rf "$base"
    mkdir "$base"
    cd "$base"
    get https://www.kernel.org/pub/software/scm/git/git-2.56.1.tar.xz f0b0bf89264b9bd2e1c640363e7529643989da76281600473c50745cd34a607f
    get https://zlib.net/zlib-1.4.tar.gz 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
    get https://curl.se/download/curl-8.23.0.tar.xz 8dadd7d2536a314f982ad05a651b713f426bf7d02cc2c76cffb9796f2218e6c5
    get https://github.com/Mbed-TLS/mbedtls/releases/download/mbedtls-3.6.8/mbedtls-3.6.8.tar.bz2 bc54b818e87f49c0b3281dd85d24adaede0e63b4e822e3fbd49c005a38b9595b
    (cd zlib-1.4 && ./configure --static && make -sj"$jobs" libz.a)
    (cd mbedtls-3.6.8 && make -sj"$jobs" CC="$CC" AR="$AR" CFLAGS="$CFLAGS" lib)
    mkdir -p tls/lib
    cp mbedtls-3.6.8/library/*.a tls/lib/
    cp -r mbedtls-3.6.8/include tls/
    cp zlib-1.4/{zlib.h,zconf.h} tls/include/
    cp zlib-1.4/libz.a tls/lib/
    # FTP stays in: Expedition's helper links this libcurl and browses
    # ftp:// addresses (docs/expedition.md). It costs Git nothing.
    (cd curl-8.23.0
      ./configure -q --host=m68k-linux-gnu --disable-shared --enable-static --disable-threaded-resolver \
        --with-mbedtls="$base/tls" --with-zlib="$base/tls" --without-libpsl --without-libidn2 \
        --without-brotli --without-zstd --without-libssh2 --without-nghttp2 --disable-ldap --disable-ldaps \
        --disable-file --disable-rtsp --disable-dict --disable-telnet --disable-tftp \
        --disable-pop3 --disable-imap --disable-smb --disable-smtp --disable-gopher --disable-mqtt \
        --with-ca-bundle=/etc/ssl/certs/ca-certificates.crt --without-ca-path
      make -sC lib -j"$jobs")
    cd git-2.56.1
    make -sj"$jobs" git git-remote-http CC="$CC" AR="$AR" prefix=/usr DEFAULT_PAGER=less DEFAULT_EDITOR=nano \
     CFLAGS="$CFLAGS -I$base/tls/include" LDFLAGS="$LDFLAGS -L$base/tls/lib" \
     CURL_CONFIG="$base/curl-8.23.0/curl-config" CURL_CFLAGS="-I$base/curl-8.23.0/include" \
     CURL_LDFLAGS="$base/curl-8.23.0/lib/.libs/libcurl.a -lmbedtls -lmbedx509 -lmbedcrypto -lz" \
     NO_OPENSSL=1 NO_GETTEXT=1 NO_EXPAT=1 NO_PERL=1 NO_PYTHON=1 NO_TCLTK=1 NO_REGEX=1 NO_PTHREADS=1 NO_RUST=1
    file git | grep 'statically linked'
    file git-remote-http | grep 'statically linked'
    m68k-linux-gnu-strip -o "$base/git" git
    m68k-linux-gnu-strip -o "$base/git-remote-https" git-remote-http
    touch "$base/done"
fi
cd "$base"
install -m755 git git-remote-https "$repo/"
(cd "$repo" && sha256sum git git-remote-https) >> "$ROOT/etc/copland-apps.sha256"

# Git invokes these built-ins by their dashed names for local transfers.
mkdir -p "$dest/libexec/git-core"
for cmd in upload-pack receive-pack upload-archive; do
    helper=$dest/libexec/git-core/git-$cmd
    printf '#!/bin/sh\nexec git %s "$@"\n' "$cmd" > "$helper"
    chmod 755 "$helper"
done
install -Dm644 git-2.56.1/templates/info/exclude "$dest/share/git-core/templates/info/exclude"
install -Dm644 /etc/ssl/certs/ca-certificates.crt "$ROOT/etc/ssl/certs/ca-certificates.crt"
install -Dm644 git-2.56.1/COPYING "$dest/share/doc/git/COPYING"
install -Dm644 curl-8.23.0/COPYING "$dest/share/doc/curl/COPYING"
install -Dm644 mbedtls-3.6.8/LICENSE "$dest/share/doc/mbedtls/LICENSE"
install -Dm644 zlib-1.4/LICENSE "$dest/share/doc/zlib/LICENSE"
