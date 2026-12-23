# Sourced in a subshell by build.sh, after git.sh. The network helper of
# Expedition, the desktop's web browser (docs/expedition.md), links the
# libcurl, Mbed TLS and zlib that git.sh built for Git's HTTPS transport.
set -euo pipefail
dir=$(dirname "${BASH_SOURCE[0]}")
# The same key as in git.sh: that build's folder.
key=$(cat "$dir/git.sh" "$CC" "$WORK/musl-1.2.5-m68k/lib/libc.a" | sha256sum | cut -c1-16)
base="$WORK/apps/git-$key"
test -f "$base/done"
cd "$base"
# With the desktop's confinement code (docs/expedition.md, "Confinement"):
# the helper shuts itself in before it reaches the network.
desk="$dir/../../desktop/src"
"$CC" $CFLAGS -Wall -I"$base/curl-8.23.0/include" -I"$desk" -o expedition-fetch.debug "$dir/../expedition/fetch.c" \
    "$desk/confine.c" $LDFLAGS \
    "$base/curl-8.23.0/lib/.libs/libcurl.a" -L"$base/tls/lib" -lmbedtls -lmbedx509 -lmbedcrypto -lz
file expedition-fetch.debug | grep 'statically linked'
m68k-linux-gnu-strip -o expedition-fetch expedition-fetch.debug
# In the boot image, not the app catalog: the browser is part of the desktop.
install -Dm755 expedition-fetch "$dest/libexec/expedition-fetch"
