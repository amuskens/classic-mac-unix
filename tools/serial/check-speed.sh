#!/bin/bash
# Host test: the 68k serial console uses one speed, 38400 baud, everywhere.
# head.S prints its early letters at 38400 and pmac_zilog defaults to 38400
# for a bare console=ttyS0, so the getty on ttyS0 and every 68k command
# line that names a ttyS0 speed must say 38400 too (docs/cards-runbook.md,
# "Serial console").
#   tools/serial/check-speed.sh            # repository files only
#   KSRC=/path/to/linux tools/serial/check-speed.sh   # also the kernel tree
# SPDX-License-Identifier: GPL-2.0-or-later
set -u
cd "$(dirname "$0")/../.."
fails=0
pass() { echo "PASS: $1"; }
fail() { echo "FAIL: $1"; fails=$((fails + 1)); }

# 1. getty on ttyS0 in the root file system
line=$(grep -E '^ttyS0::' rootfs/etc/inittab)
speed=$(echo "$line" | awk '{ print $(NF - 1) }')
[ "$speed" = 38400 ] && pass "inittab ttyS0 getty at 38400" ||
    fail "inittab ttyS0 getty at '$speed': $line"

# 2. the inittab comment names channel A, the modem port
grep -q 'ttyS0 is SCC channel A, the modem' rootfs/etc/inittab &&
    pass "inittab comment: channel A, modem port" ||
    fail "inittab comment does not say ttyS0 is channel A, the modem port"

# 3. the default 68k command line names no other speed
cmd=$(grep -E '^ *cmdline="root=' scripts/make-hda.sh)
if echo "$cmd" | grep -q 'console=ttyS0\([ "]\|,38400\)'; then
    pass "make-hda default line: console=ttyS0 at 38400"
else
    fail "make-hda default line: $cmd"
fi

# 4. no 68k script, card, prefs file or doc asks for another ttyS0 speed.
#    platform/powerpc is another machine and is checked only for 38400 too.
#    test-boot-cmdline.sh names other speeds to check that they are refused.
bad=$(git grep -n -I -E 'console=ttyS[01],[0-9]+' -- rootfs scripts tools docs \
        platform config ':!tools/serial/check-speed.sh' \
        ':!tools/accounts/test-boot-cmdline.sh' |
      grep -v -E 'console=ttyS[01],38400([^0-9]|$)')
[ -z "$bad" ] && pass "every console=ttyS0,N says 38400" ||
    { fail "other console speeds:"; echo "$bad"; }
bad=$(git grep -n -I -E 'getty.* (1200|2400|4800|9600|19200|57600|115200) ttyS' -- rootfs scripts)
[ -z "$bad" ] && pass "no getty on ttyS at another speed" ||
    { fail "getty at another speed:"; echo "$bad"; }
bad=$(git grep -n -I -E '9600' -- docs/cards-runbook.md docs/duo-230.md docs/se30-boot.md)
[ -z "$bad" ] && pass "tester docs do not mention 9600" ||
    { fail "tester docs still say 9600:"; echo "$bad"; }

# 5. the kernel side, when a tree is given
if [ -n "${KSRC:-}" ]; then
    grep -q '\.byte	12,1,13,0	/\* 38400 baud \*/' "$KSRC/arch/m68k/kernel/head.S" &&
        pass "head.S SCC table at 38400" || fail "head.S SCC table is not 38400"
    grep -q 'int baud = 38400;' "$KSRC/drivers/tty/serial/pmac_zilog.c" &&
        pass "pmac_zilog console default 38400" || fail "pmac_zilog default is not 38400"
fi

echo "$fails failure(s)"
[ $fails = 0 ]
