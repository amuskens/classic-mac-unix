#!/bin/sh
# Fuzz the snapshot parser on the host under ASan + UBSan.
#   tools/snapshot/fuzz/run.sh SNAPSHOT [iterations] [seed]
# SNAPSHOT: a real snapshot, e.g. OUT/finder.msnap from tools/snapshot/snaptest.py,
# or a synthetic one with ExtFS items and an open fork: synth.py OUT.msnap
set -e
here=$(cd "$(dirname "$0")" && pwd)
src=$here/../../../macbox/basilisk
out=${TMPDIR:-/tmp}/snapfuzz
${CXX:-c++} -std=c++17 -O1 -g -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -Wall -Wextra -I"$src" "$here/snapfuzz.cpp" "$src/snapshot_format.cpp" -o "$out"
exec "$out" "$@"
