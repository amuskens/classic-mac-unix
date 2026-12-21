#!/bin/bash
# Runs inside the build container (scripts/build-in-container.sh), after
# tools/accounts/build.sh has built the m68k musl sysroot. Builds macpapd
# (docs/appletalk.md) into $OUT/rootfs-extra/usr/sbin: a static musl binary,
# no third-party sources (netatalk was not used; see the docs for why).
set -euo pipefail
: "${WORK:?}" "${OUT:?}" "${SRC:?}"
MCC=$WORK/musl-1.2.5-m68k/bin/musl-gcc
[ -x "$MCC" ] || { echo "appletalk: no musl sysroot at $MCC (tools/accounts/build.sh makes it)" >&2; exit 1; }
export REALGCC=m68k-linux-gnu-gcc
cpu=-m68030
[ "${M68K_PROFILE:-portable}" = quadra ] && cpu=-m68040
mkdir -p "$OUT/rootfs-extra/usr/sbin"
make -s -C "$SRC/appletalk" CC="$MCC" CPUFLAGS="$cpu" OUT="$OUT/rootfs-extra/usr/sbin"
m68k-linux-gnu-strip "$OUT/rootfs-extra/usr/sbin/macpapd"
# The host tests run here too (the container's native gcc)
make -s -C "$SRC/appletalk" OBJ="$WORK" HOSTCC=gcc test
