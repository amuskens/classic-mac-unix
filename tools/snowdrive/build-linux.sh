#!/bin/bash
# Build the snowdrive that apple-linux uses: snowdrive against Snow v1.5.0
# with this project's core patches applied:
#
#   patches/snow_core-scsi-msgout.patch  NCR5380 target: MESSAGE OUT phase after
#       a selection with ATN. Linux's NCR5380 driver always selects with ATN
#       and sends IDENTIFY; stock Snow went straight to COMMAND, so Linux's
#       SCSI scan failed every target silently and found no disks.
#       Also: IDENTIFY's LUN is honoured, and INQUIRY to LUN != 0 answers
#       "no device" (else every disk showed up 7 times, once per LUN).
#   patches/snow_core-pmmu-linux.patch  68030 PMMU: (1) PTEST reports WP/M in
#       the PSR for PTESTR too - Linux's 030 bus-error handler PTESTRs a write
#       fault and, without W, looped on "unexpected bus error (0x101,0x3)" at
#       the first copy-on-write in /init; (2) PFLUSH clears only the ATC
#       entries filled since the last flush instead of memset'ing the whole
#       2^20-entry table (Linux flushes on every fault and context switch).
#   patches/snow_nat-no-dropped-bytes.patch  (from retro-writer) NAT fix.
#   patches/snow_core-scc-rx-ip.patch  SCC RR3 shows "Rx pending" only while
#       a character waits. Snow latched it from the first received byte on,
#       so every TX interrupt made Linux read an empty receiver: a NUL (or
#       worse) into the tty for each one, which garbled serial input.
#   patches/snow_core-adb-mouse-button2.patch  ADB mouse register 0 bit 7
#       (second button, inverted) reads 1 as on a real mouse. Snow left it
#       0, which Linux's adbhid reports as BTN_MIDDLE held down: the
#       desktop then ignored every left click in --se30-live sessions.
#   patches/snow_core-adb-transceiver.patch  The Mac II ADB transceiver
#       (SE/30, II family) as the real one behaves: it autopolls the last
#       Talk R0 device by itself and interrupts the host only when a device
#       has data or asserts SRQ. Snow clocked a byte into the VIA shift
#       register every 3 ms in shift-in mode, about 300 ADB interrupts a
#       second at idle. SNOW_ADB_MODEL=legacy at run time restores that
#       (docs/snow-bench.md).
#
# PROFILER=1 adds patches/snow_core-profiler.patch,
# patches/snow_core-profiler_linux.patch and patches/snow_core-pc-count.patch
# and builds with the `profiler` feature: `profile start/stop` with the
# Linux fields (raw PC, ISP, CRP, task), `count start/stop` (exact counts
# of arrivals at kernel addresses, keyed by register, task or argument),
# `stats PATH` (exceptions by vector, CRP loads, PFLUSHes) and
# `serial a|b TEXT` (guest serial input at an emulated time). The bench
# (tools/speed/snow-bench.py) needs it; default BUILD-DIR target/profiler-linux.
#
# Without PROFILER=1 the profiler patch is left out. Like build-profiler.sh, this copies the
# Snow source into BUILD-DIR, patches it and overrides the git dependency on
# the cargo command line; Cargo.toml/Cargo.lock are untouched.
#
# usage: tools/snowdrive/build-linux.sh [BUILD-DIR]   (default target/linux)
#   SNOW_SRC (default ~/repo/toolchain/snow-src/snow, a clean v1.5.0
#   checkout: read only, copied) - or unset it and it is cloned from GitHub.
# Binary: BUILD-DIR/target/release/snowdrive (run-snow.py prefers it).
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
PROFILER=${PROFILER:-0}
if [ "$PROFILER" = 1 ]; then out=${1:-$here/target/profiler-linux}; else out=${1:-$here/target/linux}; fi
mkdir -p "$out"
out=$(cd "$out" && pwd)
export PATH=/opt/homebrew/opt/rustup/bin:$PATH
SNOW_SRC=${SNOW_SRC-$HOME/repo/toolchain/snow-src/snow}

if [ ! -d "$out/snow/core" ]; then
    if [ -n "$SNOW_SRC" ]; then
        mkdir -p "$out/snow"
        (cd "$SNOW_SRC" && tar cf - --exclude ./target --exclude ./.git .) | (cd "$out/snow" && tar xf -)
    else
        git clone --depth 1 --branch v1.5.0 https://github.com/twvd/snow "$out/snow"
    fi
    for p in "$here"/patches/snow_core-scsi-msgout.patch "$here"/patches/snow_core-pmmu-linux.patch \
             "$here"/patches/snow_nat-no-dropped-bytes.patch; do
        (cd "$out/snow" && patch -p1 < "$p")
    done
fi

# Upgrade cached builds as well as new copies.
if ! grep -q 'Preserve ADB button edges' "$out/snow/core/src/mac/adb/mouse.rs"; then
    (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-adb-clicks.patch")
fi
if ! grep -q 'Second button (inverted)' "$out/snow/core/src/mac/adb/mouse.rs"; then
    (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-adb-mouse-button2.patch")
fi
if ! grep -q 'snow_core-scc-rx-ip' "$out/snow/core/src/mac/scc.rs"; then
    (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-scc-rx-ip.patch")
fi
if ! grep -q 'BFEXTU must not read beyond' "$out/snow/core/src/cpu_m68k/cpu.rs"; then
    (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-bfextu.patch")
fi
if ! grep -q 'snow_core-adb-transceiver' "$out/snow/core/src/mac/via.rs"; then
    (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-adb-transceiver.patch")
fi
features=()
if [ "$PROFILER" = 1 ]; then
    if ! grep -q 'pub mod profile;' "$out/snow/core/src/emulator/mod.rs"; then
        (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-profiler.patch")
    fi
    if ! grep -q 'snow-bench' "$out/snow/core/src/emulator/mod.rs"; then
        (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-profiler_linux.patch")
    fi
    if [ ! -f "$out/snow/core/src/emulator/pccount.rs" ]; then
        (cd "$out/snow" && patch -p1 < "$here/patches/snow_core-pc-count.patch")
    fi
    features=(--features profiler)
fi
mkdir -p "$out/snowdrive"
cp "$here/Cargo.toml" "$here/Cargo.lock" "$here/rust-toolchain.toml" "$out/snowdrive/"
rm -rf "$out/snowdrive/src"
cp -R "$here/src" "$out/snowdrive/src"
cd "$out/snowdrive"
cargo build --release --offline ${features[@]+"${features[@]}"} --target-dir "$out/target" \
    --config "patch.'https://github.com/twvd/snow'.snow_core.path='$out/snow/core'"
echo "built $out/target/release/snowdrive"
