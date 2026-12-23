# Sourced in a subshell by build.sh, with the ncurses build folder as the
# current directory. Builds OpenSSL 3.5 and Mutt 2.2 (docs/mail.md).
# Mutt reads and sends mail through IMAPS/POP3/SMTP, so it is built with
# OpenSSL: Mutt supports only OpenSSL and GnuTLS, not Mbed TLS.
set -euo pipefail
nc=$PWD/nc
test -f "$nc/lib/libncurses.a"
dir=$(dirname "${BASH_SOURCE[0]}")
key=$(cat "${BASH_SOURCE[0]}" "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" "$nc/lib/libncurses.a" | sha256sum | cut -c1-16)
ossl_key=$(cat "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" | sha256sum | cut -c1-16)
ssl="$WORK/apps/openssl-$ossl_key"
if [ ! -f "$ssl/done" ]; then
    rm -rf "$ssl" "$ssl.src"
    mkdir "$ssl.src"
    (cd "$ssl.src"
    get https://github.com/openssl/openssl/releases/download/openssl-3.5.10/openssl-3.5.10.tar.gz 809c73022dfbda5dc7c6c6908cb838d59cbbace61c02f4e6b5cbf0b3c456ca03
    cd openssl-3.5.10
     CROSS_COMPILE= CC="$CC" AR=m68k-linux-gnu-ar RANLIB=m68k-linux-gnu-ranlib ./Configure linux-generic32 \
        --prefix="$ssl" --libdir=lib no-shared no-tests no-apps no-docs no-asm no-threads no-dso no-engine \
        no-comp no-ct no-dtls no-ocsp no-srp no-cms no-ts no-legacy no-quic no-sctp no-ssl-trace \
        no-weak-ssl-ciphers no-autoload-config no-idea no-seed no-bf no-cast no-rc2 no-rc4 no-rc5 no-md2 \
        no-md4 no-mdc2 no-rmd160 no-whirlpool no-sm2 no-sm3 no-sm4 no-aria no-camellia no-gost \
        no-secure-memory no-argon2 no-scrypt no-siphash no-blake2 no-ssl3 no-tls1 no-tls1_1 no-nextprotoneg no-http \
        "$CFLAGS"
     make -sj"$jobs" build_libs
     make -s install_dev
    touch "$ssl/done")
fi
# Mutt's own SMTP client authenticates only through a SASL library.
# GNU SASL (LGPL 2.1 or later) with the plain mechanisms, no GSS/Kerberos.
sasl="$WORK/apps/gsasl-$ossl_key"
if [ ! -f "$sasl/done" ]; then
    rm -rf "$sasl" "$sasl.src"
    mkdir "$sasl.src"
    (cd "$sasl.src"
    get https://ftp.gnu.org/gnu/gsasl/gsasl-2.2.5.tar.gz df945124890583b92d7d3b9703f2cfa9a7ee6c48118352a4009b5165f6216dbe
    cd gsasl-2.2.5
    ./configure -q --host=m68k-linux-gnu --prefix="$sasl" --disable-shared --enable-static --disable-nls \
        --disable-obsolete --disable-gssapi --disable-kerberos_v5 --disable-gs2 --disable-scram-sha1 \
        --disable-scram-sha256 --disable-openid20 --disable-saml20 --disable-securid --disable-ntlm \
        --disable-digest-md5 --disable-anonymous --without-stringprep --without-libgcrypt --disable-gcc-warnings \
        --without-libintl-prefix --disable-doc --disable-rpath
    make -sj"$jobs" -C lib
    make -s -C lib install
    touch "$sasl/done")
fi
base="$WORK/apps/mutt-$key"
if [ ! -f "$base/done" ]; then
    rm -rf "$base"
    mkdir "$base"
    cd "$base"
    # ftp.mutt.org serves plain HTTP only; the digest is of the release
    # tarball whose detached signature verifies against Kevin McCarthy's
    # release key 8975A9B33AA37910385C5308ADEF768480316BDA.
    get http://ftp.mutt.org/pub/mutt/mutt-2.2.16.tar.gz 1d3109a743ad8b25eef97109b2bdb465db7837d0a8d211cd388be1b6faac3f32
    (cd mutt-2.2.16
     export CPPFLAGS="-I$nc/include -I$nc/include/ncurses -idirafter /usr/m68k-linux-gnu/include"
     export LDFLAGS="$LDFLAGS -L$nc/lib"
     export mutt_cv_bcopy=no
     ./configure -q --host=m68k-linux-gnu --disable-dependency-tracking --disable-nls --disable-doc \
        --disable-gpgme --disable-pgp --disable-smime --disable-hcache --disable-flock --enable-fcntl \
        --enable-imap --enable-pop --enable-smtp --with-ssl="$ssl" --with-curses="$nc" \
        --without-gss --with-gsasl="$sasl" --without-idn --without-idn2 --without-gnutls \
        --with-mailpath=/var/mail --with-docdir=/usr/share/doc/mutt \
        --sysconfdir=/etc --prefix=/usr
     make -s keymap_defs.h version.h reldate.h
     make -sj"$jobs" CFLAGS="$CFLAGS -w" LIBS="-lssl -lcrypto")
    ls -l mutt-2.2.16/mutt
    m68k-linux-gnu-strip -o "$base/mutt" mutt-2.2.16/mutt
    file mutt | grep 'statically linked'
    touch "$base/done"
fi
cd "$base"
# In the app catalog, not the boot image: 2.7 MiB, like Git.
install -m755 mutt "$repo/mutt"
(cd "$repo" && sha256sum mutt) >> "$ROOT/etc/copland-apps.sha256"
install -Dm644 "$dir/Muttrc" "$ROOT/etc/Muttrc"
install -Dm644 mutt-2.2.16/GPL "$dest/share/doc/mutt/GPL"
install -Dm644 mutt-2.2.16/COPYRIGHT "$dest/share/doc/mutt/COPYRIGHT"
install -Dm644 "$ssl/LICENSE.txt" "$dest/share/doc/openssl/LICENSE.txt" 2>/dev/null ||
    install -Dm644 "$ssl.src/openssl-3.5.10/LICENSE.txt" "$dest/share/doc/openssl/LICENSE.txt"
install -Dm644 "$sasl.src/gsasl-2.2.5/COPYING.LESSER" "$dest/share/doc/gsasl/COPYING.LESSER"
