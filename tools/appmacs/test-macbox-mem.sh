#!/bin/bash
# Host test of rootfs/usr/share/copland/macbox-mem.sh under BusyBox
# (alpine): the admission rule of the low-RAM tiers (docs/low-ram.md) with
# made-up meminfo, tiers and running Macs.
#   tools/appmacs/test-macbox-mem.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/usr/share/copland/macbox-mem.sh:/mem.sh:ro" alpine sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
. /mem.sh
# The machine: TIER MAX RESERVE AVAIL SWAPFREE RUNNING
machine() { T=$1 MAX=$2 RES=$3 AV=$4 SW=$5 N=$6; }
mem_env() { case $1 in COPLAND_MACS_MAX) echo "$MAX";; COPLAND_MEM_RESERVE) echo "$RES";;
    COPLAND_MEM_TIER) echo "$T";; COPLAND_INDEX_PAUSE) echo 0;; esac; }
mem_info() { case $1 in MemAvailable) echo "$AV";; SwapFree) echo "$SW";; esac; }
macs_running() { echo "$N"; }

check "need: a 2 MB cold boot 3584 KB, a clone 2560 KB" '[ "$(mac_need_kb 2 cold)" = 3584 ] && [ "$(mac_need_kb 2 clone)" = 2560 ]'
# The IIcx at the idle desktop (out/iicx/2026-12-29): 5416 KB available
machine small 2 1024 5416 0 0
check "IIcx idle, no swap: the first 2 MB Mac (cold) fits" 'mac_admit 2 cold > /dev/null'
machine small 2 1024 3000 0 1
check "IIcx, one Mac, 3000 KB left, no swap: a second clone is refused" '! mac_admit 2 clone > /dev/null'
check "the refusal says why" '[ "$(mac_admit 2 clone)" = "memory: 3000 KB available, 2560 KB needed and 1024 KB kept for the desktop" ]'
machine small 2 1024 3000 16384 1
check "IIcx, one Mac, 3000 KB left, 16 MB swap free: a second clone fits" 'mac_admit 2 clone > /dev/null'
machine small 2 1024 9000 16384 2
check "IIcx, two Macs: a third is refused whatever the memory" '[ "$(mac_admit 2 clone)" = "too many" ]'
check "the limit in words" '[ "$(macs_max_words)" = "two Macs" ]'
machine tiny 1 768 2200 0 0
check "Duo idle (2.2 MB available), no swap: refused" '! mac_admit 2 cold > /dev/null'
machine tiny 1 768 2200 16384 0
check "Duo idle with 16 MB swap: still refused (swap counts for at most half of what is free)" '! mac_admit 2 cold > /dev/null'
machine tiny 1 768 5600 0 0
check "16 MB SE/30 (5.6 MB available): one 2 MB Mac" 'mac_admit 2 cold > /dev/null'
machine tiny 1 768 5600 0 1
check "16 MB SE/30, one Mac: no second" '! mac_admit 2 clone > /dev/null'
machine normal "" "" 40000 0 5
check "Quadra: no count limit, no reserve" 'mac_admit 8 cold > /dev/null'
machine normal "" "" "" 0 0
check "no MemAvailable (an old kernel): admitted" 'mac_admit 2 cold > /dev/null'
machine small 2 1024 4000 0 0
check "a large screen's extra KB counts" 'mac_admit 2 clone 400 > /dev/null && ! mac_admit 2 clone 500 > /dev/null'
[ "$fails" = 0 ] && echo "all passed" || { echo "failures: $fails"; exit 1; }
SH
