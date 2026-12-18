# Sourced in a subshell by build.sh. The build host supplies CPython 3.13
# for cross-freezing and compiling portable standard library bytecode.
set -euo pipefail
version=3.13.18
here=$(dirname "${BASH_SOURCE[0]}")
/usr/bin/python3 -c 'import sys; assert sys.version_info[:2] == (3, 13)'
cache=$(cat "$here/python.sh" "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" | sha256sum | cut -c1-16)
dir="$WORK/apps/python-$cache"
if [ ! -f "$dir/done" ]; then
    rm -rf "$dir"
    mkdir "$dir"
    cd "$dir"
    get "https://www.python.org/ftp/python/$version/Python-$version.tar.xz" abb0102e6d4ae027509bcb82327d9dd85515b44a3ba8ad538cfc5e9847029f68
    cd "Python-$version"
    get https://zlib.net/zlib-1.4.tar.gz 02dd159783677a749c04adbdd02b55b8a2bcc7e054f51b76b549199a916ad584
    export CFLAGS="$CFLAGS -fno-strict-aliasing" PKG_CONFIG=false
    export AR=m68k-linux-gnu-ar RANLIB=m68k-linux-gnu-ranlib READELF=m68k-linux-gnu-readelf
    export ac_cv_file__dev_ptmx=yes ac_cv_file__dev_ptc=no ac_cv_buggy_getaddrinfo=no
    # The musl wrapper otherwise reports GCC's glibc multiarch directory.
    export MUSL_CC=$CC CC=$PWD/cc-musl
    cat > cc-musl <<'WRAPPER'
#!/bin/sh
if [ "$1" = --print-multiarch ]; then echo m68k-linux-musl; exit; fi
exec "$MUSL_CC" "$@"
WRAPPER
    chmod +x cc-musl
    export SOURCE_DATE_EPOCH=1792886400
    ./configure -q --host=m68k-linux-musl --build="$(./config.guess)" \
        --with-build-python=/usr/bin/python3 --without-ensurepip --disable-test-modules \
        --without-static-libpython --without-pymalloc --prefix=/usr --disable-shared \
        --without-doc-strings --without-c-locale-coercion
    (cd zlib-1.4 && ./configure --static && make -sj"$jobs" libz.a)

    # All extensions are built in. The appended ZIP replaces the usual
    # /usr/lib/python313.zip, even if the user moves the executable.
    sed -i "s/^prefix = config.get('prefix')$/& or PREFIX/;s/^exec_prefix = config.get('exec_prefix')$/& or EXEC_PREFIX/;s|^        pythonpath.append(joinpath(prefix, ZIP_LANDMARK))|        pythonpath.append('/proc/self/exe')|" Modules/getpath.py
    # The basic prompt works without the curses-based enhanced REPL.
    sed -i 's/^    if (isatty(fileno(stdin))$/    if (0  \/\* Copland uses the basic REPL on its small PTY. *\//' Modules/main.c
    {
        echo '*static*'
        grep -E '^(array|_asyncio|_bisect|_contextvars|_csv|_heapq|_json|_opcode|_pickle|_queue|_random|_struct|math|cmath|_statistics|_datetime|binascii|_sha2|_sha1|_md5|_sha3|_blake2|fcntl|grp|mmap|_posixsubprocess|resource|select|_socket|syslog|termios) ' Modules/Setup.stdlib
        echo 'zlib zlibmodule.c -Izlib-1.4 zlib-1.4/libz.a'
    } > Modules/Setup.local
    make -sj"$jobs" python
    file python | grep 'statically linked'
    touch "$dir/done"
fi
cd "$dir/Python-$version"
m68k-linux-gnu-strip -o python3 python
/usr/bin/python3 "$here/python-zip.py"
install -m755 python3 "$repo/python3"
