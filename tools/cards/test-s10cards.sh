#!/bin/bash
# Host test of rootfs/etc/init.d/S10cards under BusyBox (alpine) on
# tools/cards/mock-root.py's IIcx: the card lines it prints are
# nubus-report --boot's, they are kept in /var/lib/copland/cards.boot,
# and nubus-report runs again only when the kernel, the cards, their
# drivers, the screen or the macfb/NuBus kernel lines change (not for
# new times on the kernel lines).
#   tools/cards/test-s10cards.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
q=$(mktemp -d "${TMPDIR:-/tmp}/s10-test.XXXXXX")
trap 'rm -rf "$q"' EXIT
python3 tools/cards/mock-root.py "$q/iicx"
python3 tools/cards/mock-root.py "$q/q610" --q610
docker run --rm -i -v "$PWD/rootfs:/rootfs:ro" -v "$q:/m:ro" alpine sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
mk() { # dir mock: a root with the mock's /proc and /sys and the shared script
    rm -rf "$1"; mkdir -p "$1/var/log" "$1/var/lib/copland" "$1/usr/share/copland" "$1/bin"
    cp -r "/m/$2/proc" "/m/$2/sys" "$1/"; cp "/m/$2/dmesg" "$1/dmesg"
    cp /rootfs/usr/share/copland/cmdline.sh "$1/usr/share/copland/"
    echo "Linux version 6.18.68 (b@h) (gcc 14) #p254ac6c5 Tue Dec 30 01:47:00 UTC 2026" > "$1/proc/version"
    # nubus-report on the fake root, counting its runs; dmesg from the file
    printf '#!/bin/sh\necho run >> %s/runs\nNUBUS_REPORT_ROOT=%s NUBUS_REPORT_DMESG=%s/dmesg exec sh /rootfs/usr/bin/nubus-report "$@"\n' "$1" "$1" "$1" > "$1/bin/report"
    printf '#!/bin/sh\ncat %s/dmesg\n' "$1" > "$1/bin/dmesg"
    chmod 755 "$1/bin/report" "$1/bin/dmesg"
}
s10() { # dir: run S10cards on it; its console lines in dir/out
    COPLAND_TEST_ROOT=$1 NUBUS_REPORT=$1/bin/report COPLAND_TEST_DMESG=$1/bin/dmesg \
        COPLAND_CMDLINE_FILE=$1/proc/cmdline sh /rootfs/etc/init.d/S10cards > "$1/out" 2>&1
}
runs() { [ -f "$1/runs" ] && wc -l < "$1/runs" | tr -d ' ' || echo 0; }

d=/t/i; mk $d iicx
NUBUS_REPORT_ROOT=$d NUBUS_REPORT_DMESG=$d/dmesg sh /rootfs/usr/bin/nubus-report --boot > $d/direct
s10 $d
check "first boot: nubus-report --boot's lines" 'cmp -s $d/out $d/direct && [ -s $d/out ]'
check "first boot: nubus-report ran once" '[ "$(runs $d)" = 1 ]'
check "kept in cards.boot" 'grep -qx "=== nubus-report --boot" $d/var/lib/copland/cards.boot && [ ! -e $d/var/lib/copland/cards.boot.new ]'
check "the NuBus kernel lines in nubus-boot.dmesg, as before" '[ "$(cat $d/var/log/nubus-boot.dmesg)" = "$(grep -E "macfb|nubus|NuBus|Slot [0-9A-F]" $d/dmesg)" ]'
s10 $d
check "next boot: the same lines" 'cmp -s $d/out $d/direct'
check "next boot: nubus-report did not run" '[ "$(runs $d)" = 1 ]'
sed -i 's/^\[    1.000000\]/[    7.250000]/' $d/dmesg; s10 $d
check "other times on the kernel lines: not run again" '[ "$(runs $d)" = 1 ] && cmp -s $d/out $d/direct'
sed -i 's/mapped to 0x1234,/mapped to 0x9aa76532,/' $d/dmesg; s10 $d
check "another hashed address in macfb's line: not run again" '[ "$(runs $d)" = 1 ] && cmp -s $d/out $d/direct'
sed -i 's/framebuffer at 0xf9000a00/framebuffer at 0xfa000a00/' $d/dmesg; s10 $d
check "another physical frame buffer address: run again" '[ "$(runs $d)" = 2 ]'
sed -i 's/framebuffer at 0xfa000a00/framebuffer at 0xf9000a00/' $d/dmesg; s10 $d
echo 16 > $d/sys/class/graphics/fb0/bits_per_pixel; s10 $d
check "another screen depth: run again" '[ "$(runs $d)" = 4 ]'
s10 $d
check "and kept: not run at the boot after" '[ "$(runs $d)" = 4 ]'
sed -i 's/#p254ac6c5/#p0000001/' $d/proc/version; s10 $d
check "another kernel: run again" '[ "$(runs $d)" = 5 ]'
printf 'Slot 9: Macintosh Display Card 8*24\n' > $d/proc/nubus; s10 $d
check "a card taken out (/proc/nubus): run again" '[ "$(runs $d)" = 6 ]'
mkdir -p $d/sys/bus/nubus/drivers/x; ln -s ../../drivers/x $d/sys/bus/nubus/devices/slot.B/driver; s10 $d
check "a driver bound to a slot: run again" '[ "$(runs $d)" = 7 ]'
echo DRIVER=x > $d/sys/bus/nubus/devices/slot.B/uevent; s10 $d
echo DRIVER=x-pt > $d/sys/bus/nubus/devices/slot.B/uevent; s10 $d
check "another driver bound to the same slot (uevent): run again" '[ "$(runs $d)" = 9 ]'
s10 $d
check "same driver: not run again" '[ "$(runs $d)" = 9 ]'
echo "console=ttyS0 nubus.populate_procfs=1 macfb.vidtest" > $d/proc/cmdline; s10 $d
check "another kernel command line: run again" '[ "$(runs $d)" = 10 ]'
echo "[    2.000000] macfb: no palette (CLUT) driver for x" >> $d/dmesg; s10 $d
check "a new macfb kernel line: run again" '[ "$(runs $d)" = 11 ]'
NUBUS_REPORT_ROOT=$d NUBUS_REPORT_DMESG=$d/dmesg sh /rootfs/usr/bin/nubus-report --boot > $d/direct
s10 $d
check "after all that: still nubus-report's lines, not run" '[ "$(runs $d)" = 11 ] && cmp -s $d/out $d/direct'
printf 'garbage\n' > $d/var/lib/copland/cards.boot; s10 $d
check "a damaged cards.boot: run again" '[ "$(runs $d)" = 12 ] && cmp -s $d/out $d/direct'

# The Quadra with a Generic NuBus card: the palette warning comes back from the file too
d=/t/q; mk $d q610
NUBUS_REPORT_ROOT=$d NUBUS_REPORT_DMESG=$d/dmesg sh /rootfs/usr/bin/nubus-report --boot > $d/direct
s10 $d; s10 $d
check "Quadra: the palette warning, from the kept lines" 'grep -q "WARNING: screen" $d/out && cmp -s $d/out $d/direct && [ "$(runs $d)" = 1 ]'

# No NuBus at all: nothing printed, and still kept
d=/t/n; mk $d iicx; rm -rf $d/proc/bus $d/proc/nubus $d/sys/bus; : > $d/dmesg
s10 $d; s10 $d
check "no NuBus: nothing printed, run once" '[ ! -s $d/out ] && [ "$(runs $d)" = 1 ]'

# cards.boot cannot be written (here: a folder in the way, since root
# writes through a read-only mode): the report every boot, never a failure
d=/t/r; mk $d iicx; mkdir $d/var/lib/copland/cards.boot.new
check "unwritable cards.boot: S10cards still succeeds" 's10 $d'
s10 $d
check "unwritable cards.boot: the lines and a run every boot" '[ -s $d/out ] && grep -q "cards: slot 9" $d/out && [ "$(runs $d)" = 2 ] && [ ! -e $d/var/lib/copland/cards.boot ]'
echo "failures: $fails"
exit $fails
SH
