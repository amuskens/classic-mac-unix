#!/bin/bash
# Host test of rootfs/etc/init.d/S05machine under BusyBox (alpine) with
# made-up /proc and /sys for each target Mac (docs/universal-image.md).
#   tools/overnight/test-s05.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/etc/init.d/S05machine:/S05:ro" \
    -v "$PWD/rootfs/usr/sbin/copland-overnight:/overnight:ro" alpine sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
mk() { # dir model cpu fpu memMB bpp size fbname card (memMB is MemTotal, less 900 KB)
    d=$1; rm -rf "$d"; mkdir -p "$d/proc" "$d/sys/class/graphics/fb0" "$d/etc/copland" "$d/etc/bluescsi-wifi" "$d/var/log" "$d/run"
    printf 'Model:\t\tApple Macintosh %s\nSystem Memory:\t%dK\n' "$2" $(($5 * 1024)) > "$d/proc/hardware"
    printf 'CPU:\t\t%s\nMMU:\t\t%s\nFPU:\t\t%s\nClocking:\t25.0MHz\n' "$3" "$3" "$4" > "$d/proc/cpuinfo"
    printf 'MemTotal:       %d kB\nMemFree:        1000 kB\n' $(($5 * 1024 - 900)) > "$d/proc/meminfo"
    echo "root=PARTLABEL=Copland-0123456789abcdef rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 desktop" > "$d/proc/cmdline"
    echo "$7" | tr x , > "$d/sys/class/graphics/fb0/virtual_size"
    echo "$6" > "$d/sys/class/graphics/fb0/bits_per_pixel"
    echo "$8" > "$d/sys/class/graphics/fb0/name"
    echo "card=$9" > "$d/etc/copland/card"
    echo secret > "$d/etc/bluescsi-wifi/0-0-4-0"
    echo old > "$d/var/log/old.log"
}
v() { awk -F= -v k="$2" '$1 == k { print $2; exit }' "$1"; }

mk /t/q "Quadra 610" 68040 68040 68 8 640x480 DAFB a
COPLAND_TEST_ROOT=/t/q sh /S05 > /t/q.out 2>&1
check "q610 class" '[ "$(v /t/q/run/copland/machine CLASS)" = q610 ]'
check "q610 cpu 040" '[ "$(v /t/q/run/copland/machine CPU)" = 040 ]'
check "q610 no RAM caps" '[ -z "$(v /t/q/run/copland/macbox.env COPLAND_CONSOLE_RAM)" ] && [ -z "$(v /t/q/run/copland/macbox.env COPLAND_APP_RAM_MAX)" ]'
check "q610 idle prepare allowed" '[ "$(v /t/q/run/copland/macbox.env COPLAND_IDLE_PREPARE)" = 1 ]'
check "q610 no grey override" '[ ! -s /t/q/run/copland/desk.env ]'
check "q610 several Macs at once" '[ -z "$(v /t/q/run/copland/macbox.env COPLAND_MACS_MAX)" ]'
check "q610 hostname" '[ "$(cat /t/q/etc/hostname)" = q610-a ]'
check "first boot clears Wi-Fi profiles" '[ ! -e /t/q/etc/bluescsi-wifi/0-0-4-0 ]'
check "first boot clears logs" '[ ! -e /t/q/var/log/old.log ]'
check "provisioned marker" '[ -s /t/q/var/lib/copland/provisioned ]'
check "machine.txt on disk" 'grep -q "^CLASS=q610" /t/q/var/lib/copland/machine.txt'
check "provisioned marker is complete" 'grep -q "^card=a class=q610" /t/q/var/lib/copland/provisioned && [ ! -e /t/q/var/lib/copland/provisioned.new ]'
# The card moves to a IIcx: the name S05 chose follows the Mac
cp /t/q/proc/hardware /t/q/hw.q; sed -i 's/Quadra 610/IIcx/' /t/q/proc/hardware
COPLAND_TEST_ROOT=/t/q sh /S05 > /dev/null 2>&1
check "moved card: automatic hostname follows the Mac" '[ "$(cat /t/q/etc/hostname)" = iicx-a ]'
check "moved card: not provisioned again" '[ "$(grep -c "first boot" /t/q/var/lib/copland/s05.log)" = 1 ]'
cp /t/q/hw.q /t/q/proc/hardware
echo again > /t/q/var/log/new.log; echo mine > /t/q/etc/hostname
COPLAND_TEST_ROOT=/t/q sh /S05 > /dev/null 2>&1
check "second boot keeps logs" '[ -e /t/q/var/log/new.log ]'
check "second boot keeps a chosen hostname" '[ "$(cat /t/q/etc/hostname)" = mine ]'

mk /t/c "Centris 610" 68040 68040 20 8 640x480 DAFB b
COPLAND_TEST_ROOT=/t/c sh /S05 > /dev/null 2>&1
check "Centris 610 ROM counts as q610" '[ "$(v /t/c/run/copland/machine CLASS)" = q610 ]'
check "20 MB: console Mac 4 MB, app Macs 2 MB" '[ "$(v /t/c/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 4 ] && [ "$(v /t/c/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ]'

mk /t/i "IIcx" 68030 68882 32 8 640x480 "Toby" c
COPLAND_TEST_ROOT=/t/i sh /S05 > /dev/null 2>&1
check "iicx class, 030, FPU" '[ "$(v /t/i/run/copland/machine CLASS)" = iicx ] && [ "$(v /t/i/run/copland/machine CPU)" = 030 ] && [ "$(v /t/i/run/copland/machine FPU)" = yes ]'
check "32 MB: console 6 MB, app Macs uncapped" '[ "$(v /t/i/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 6 ] && [ -z "$(v /t/i/run/copland/macbox.env COPLAND_APP_RAM_MAX)" ]'

mk /t/d "PowerBook Duo 230" 68030 none 24 4 640x400 "GSC" d
touch /t/d/etc/copland/keep-wifi
COPLAND_TEST_ROOT=/t/d sh /S05 > /dev/null 2>&1
check "duo class, no FPU" '[ "$(v /t/d/run/copland/machine CLASS)" = duo230 ] && [ "$(v /t/d/run/copland/machine FPU)" = no ]'
check "duo 16 greys" 'grep -qx DESK_GRAYSCALE=1 /t/d/run/copland/desk.env'
check "duo hostname" '[ "$(cat /t/d/etc/hostname)" = duo230-d ]'
check "keep-wifi keeps profiles" '[ -e /t/d/etc/bluescsi-wifi/0-0-4-0 ]'

mk /t/s "PowerBook Duo 230" 68030 none 8 1 640x400 "GSC" e
COPLAND_TEST_ROOT=/t/s sh /S05 > /dev/null 2>&1
check "8 MB: no console Mac" '[ "$(v /t/s/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 0 ]'
check "1-bit Duo: no grey override" '! grep -q DESK_GRAYSCALE /t/s/run/copland/desk.env'

# The owner's Macs (2026-12-21): a 12 MB Duo 230 has about 8 MB of
# MemTotal, a 20 MB IIcx about 16 MB (3.5 to 4 MB go to the kernel)
mk /t/d12 "PowerBook Duo 230" 68030 none 9 4 640x400 "GSC" h
COPLAND_TEST_ROOT=/t/d12 sh /S05 > /dev/null 2>&1
check "12 MB Duo: no console Mac, 2 MB app Macs, one at a time" '[ "$(v /t/d12/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 0 ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_MACS_MAX)" = 1 ]'
check "12 MB Duo: no Finder indexer" 'grep -qx DESK_NO_INDEX=1 /t/d12/run/copland/desk.env'
check "12 MB Duo: no print service or AppleTalk printers" '[ "$(v /t/d12/run/copland/macbox.env COPLAND_MAC_SERVICES)" = 0 ]'
check "12 MB Duo: 16 greys on the GSC panel" 'grep -qx DESK_GRAYSCALE=1 /t/d12/run/copland/desk.env'
check "12 MB Duo: screen recorded" '[ "$(v /t/d12/run/copland/machine FB)" = 640x400 ] && [ "$(v /t/d12/run/copland/machine FB_BPP)" = 4 ] && [ "$(v /t/d12/run/copland/machine FB_NAME)" = GSC ]'
mk /t/dk "PowerBook Duo 230" 68030 none 9 8 640x480 "Generic NuBus" k
COPLAND_TEST_ROOT=/t/dk sh /S05 > /dev/null 2>&1
check "Duo on a MiniDock monitor: no grey override" '! grep -q DESK_GRAYSCALE /t/dk/run/copland/desk.env'
mk /t/dg "PowerBook Duo 230" 68030 none 9 8 640x480 "GSC" l
COPLAND_TEST_ROOT=/t/dg sh /S05 > /dev/null 2>&1
check "Duo, MiniDock monitor that macfb calls GSC: no grey override" '! grep -q DESK_GRAYSCALE /t/dg/run/copland/desk.env'
mk /t/i20 "IIcx" 68030 68882 17 16 640x480 "Generic NuBus" m
COPLAND_TEST_ROOT=/t/i20 sh /S05 > /dev/null 2>&1
check "20 MB IIcx: console Mac 4 MB, app Macs 2 MB, one at a time" '[ "$(v /t/i20/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 4 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_MACS_MAX)" = 1 ]'
check "20 MB IIcx: Finder indexer kept" '! grep -q DESK_NO_INDEX /t/i20/run/copland/desk.env'
check "20 MB IIcx: print services kept" '[ "$(v /t/i20/run/copland/macbox.env COPLAND_MAC_SERVICES)" = 1 ]'
check "20 MB IIcx: Thousands on the TrueColor 24 recorded" '[ "$(v /t/i20/run/copland/machine FB_BPP)" = 16 ] && [ "$(v /t/i20/run/copland/machine FB_NAME)" = Generic_NuBus ]'
mk /t/i32 "IIcx" 68030 68882 17 32 640x480 "Generic NuBus" n
COPLAND_TEST_ROOT=/t/i32 sh /S05 > /dev/null 2>&1
check "20 MB IIcx: Millions recorded" '[ "$(v /t/i32/run/copland/machine FB_BPP)" = 32 ] && [ "$(v /t/i32/run/copland/machine FB)" = 640x480 ]'

# copland-overnight's FPU gate, on its own (machine() as the harness has it)
gate() { # FPU fpu_less_apps macbox-file
    printf 'FPU=%s\n' "$1" > /t/machine
    sed -n '/^fpu_ok=1 fpu_why=/,/^fi$/p' /overnight | sed 's#/usr/bin/macbox#'"$3"'#' > /t/gate.sh
    ( machine() { awk -F= -v k="$1" '$1 == k { print $2; exit }' /t/machine; }
      fpu_less_apps=$2; . /t/gate.sh; [ -n "$fpu_ok" ] )
}
echo "plain macbox" > /t/mb-old; echo "x MACBOX_FPU y" > /t/mb-new
check "gate: FPU present runs Macs" 'gate yes auto /t/mb-old'
check "gate: no FPU, old MacBox: no Macs" '! gate no auto /t/mb-old'
check "gate: no FPU, MacBox with MACBOX_FPU: Macs" 'gate no auto /t/mb-new'
check "gate: no FPU, fpu_less_apps=yes: Macs" 'gate no yes /t/mb-old'
check "gate: no FPU, fpu_less_apps=no: no Macs" '! gate no no /t/mb-new'
check "gate: the harness has the gate" 'grep -q "^fpu_ok=1 fpu_why=" /overnight'

mk /t/o "Quadra 800" 68040 68040 128 8 800x600 "DAFB" f
echo "root=x copland.noprovision" > /t/o/proc/cmdline
COPLAND_TEST_ROOT=/t/o sh /S05 > /dev/null 2>&1
check "QEMU q800 is class other" '[ "$(v /t/o/run/copland/machine CLASS)" = other ]'
check "noprovision: no hostname, no marker" '[ ! -e /t/o/etc/hostname ] && [ ! -e /t/o/var/lib/copland/provisioned ]'
check "noprovision: Wi-Fi profiles kept" '[ -e /t/o/etc/bluescsi-wifi/0-0-4-0 ]'

mk /t/r "IIcx" 68030 68882 20 8 640x480 "Toby" g
chmod 0555 /t/r/var/lib 2>/dev/null; mkdir -p /t/r/var/lib; chmod 0555 /t/r/var/lib
check "never fails the boot" 'COPLAND_TEST_ROOT=/t/r sh /S05 > /dev/null 2>&1'
echo "failures: $fails"
exit $fails
SH
