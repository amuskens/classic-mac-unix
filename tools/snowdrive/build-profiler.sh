#!/bin/bash
# Build snowdrive WITH the PC-sampling profiler (`profile start/stop`).
#
# The profiler's hook has to run inside snow_core's instruction loop, so it
# is a patch to the core (patches/snow_core-profiler.patch, against Snow
# v1.5.0 - the release Cargo.toml pins). This fetches that release into a
# build directory, applies the patch, and builds this crate against it with
# the `profiler` feature, by overriding the git dependency on the command
# line - Cargo.toml and Cargo.lock are not touched, and a plain
# `cargo build --release` still builds the ordinary snowdrive.
#
# Every patch in patches/ is applied, so this build also carries
# patches/snow_nat-no-dropped-bytes.patch: Snow v1.5.0's NAT read up to
# 64KB from the host socket and handed it to smoltcp's send buffer, which
# took only what fit and DROPPED the rest - any reply bigger than the
# buffer to a slow-acknowledging guest lost bytes mid-stream and the Mac
# waited forever (a 150KB cloud open stalled at "Fetching document... 42%"
# every time, 2026-10-27). A plain `cargo build` of this crate uses
# unpatched v1.5.0 and still has that bug.
#
# usage: emulation/snowdrive/build-profiler.sh [BUILD-DIR]
#   BUILD-DIR (default: emulation/snowdrive/target/profiler) gets the patched
#   Snow checkout, a copy of this crate and its target dir. The binary is
#   BUILD-DIR/target/release/snowdrive.
#   SNOW_SRC=/path/to/snow (a clean v1.5.0 checkout) skips the clone.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
out=${1:-$here/target/profiler}
mkdir -p "$out"
out=$(cd "$out" && pwd)
export PATH=/opt/homebrew/opt/rustup/bin:$PATH

if [ ! -d "$out/snow/core" ]; then
    if [ -n "${SNOW_SRC:-}" ]; then
        cp -R "$SNOW_SRC" "$out/snow"
        rm -rf "$out/snow/target"
    else
        git clone --depth 1 --branch v1.5.0 https://github.com/twvd/snow "$out/snow"
    fi
    for p in "$here"/patches/*.patch; do (cd "$out/snow" && patch -p1 < "$p"); done
fi

# A copy of the crate, so Cargo's lock update for the overridden source
# stays out of the checkout.
mkdir -p "$out/snowdrive"
cp "$here/Cargo.toml" "$here/Cargo.lock" "$here/rust-toolchain.toml" "$out/snowdrive/"
rm -rf "$out/snowdrive/src"
cp -R "$here/src" "$out/snowdrive/src"
cd "$out/snowdrive"
cargo build --release --features profiler --target-dir "$out/target" \
    --config "patch.'https://github.com/twvd/snow'.snow_core.path='$out/snow/core'"
echo "built $out/target/release/snowdrive"
