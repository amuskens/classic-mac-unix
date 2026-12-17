#!/bin/bash
# Alternate fast (kernel personality) and slow (nomacpers) TrapLoad runs so
# that both see similar host load; print the mbload lines of each.
#   [ICOUNT=8] tools/trapload/series.sh N OUTPREFIX
set -uo pipefail
cd "$(dirname "$0")/../.."
N=${1:-3}; P=${2:-out/series}
for i in $(seq "$N"); do
    for mode in fast slow; do
        extra=; [ $mode = slow ] && extra=nomacpers
        tools/trapload/run.sh "$P-$mode-$i" $extra > "$P-$mode-$i.txt" 2>&1
        echo "== $mode $i (host load $(sysctl -n vm.loadavg 2>/dev/null || cat /proc/loadavg))"
        grep "^mbload\|kernel personality (\|traps total" "$P-$mode-$i.txt" | tail -6
    done
done
