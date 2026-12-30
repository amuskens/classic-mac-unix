#!/bin/bash
# Host test of rootfs/etc/init.d/S05machine under BusyBox (alpine) with
# made-up /proc and /sys for each target Mac (docs/universal-image.md).
#   tools/overnight/test-s05.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
# The S05machine from before it read /proc and /sys with the shell's own
# read (awk, sed, cat and tr), at a fixed commit, for the same-output
# checks at the end. A checkout without that commit skips them.
s05_before=8ea278a
old=$(mktemp "${TMPDIR:-/tmp}/s05-old.XXXXXX")
trap 'rm -f "$old"' EXIT
git show "$s05_before:rootfs/etc/init.d/S05machine" > "$old" 2>/dev/null || : > "$old"
docker run --rm -i -v "$PWD/rootfs/etc/init.d/S05machine:/S05:ro" -v "$old:/S05old:ro" \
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
    echo old > "$d/var/log/rcS.log.0"; echo now > "$d/var/log/rcS.log"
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
check "q610 tier normal, no swap file, indexer not paused" '[ "$(v /t/q/run/copland/macbox.env COPLAND_MEM_TIER)" = normal ] && [ "$(v /t/q/run/copland/macbox.env COPLAND_SWAP_MB)" = 0 ] && [ "$(v /t/q/run/copland/macbox.env COPLAND_INDEX_PAUSE)" = 0 ]'
check "q610 hostname" '[ "$(cat /t/q/etc/hostname)" = q610-a ]'
check "first boot clears Wi-Fi profiles" '[ ! -e /t/q/etc/bluescsi-wifi/0-0-4-0 ]'
check "first boot clears logs" '[ ! -e /t/q/var/log/old.log ] && [ ! -e /t/q/var/log/rcS.log.0 ]'
check "first boot keeps this boot's rcS.log" '[ -e /t/q/var/log/rcS.log ]'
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
check "20 MB: Bluebox 4 MB, app Macs 2 MB" '[ "$(v /t/c/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 4 ] && [ "$(v /t/c/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ]'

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
check "8 MB: no Bluebox" '[ "$(v /t/s/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 0 ]'
check "1-bit Duo: no grey override" '! grep -q DESK_GRAYSCALE /t/s/run/copland/desk.env'

# The owner's Macs (2026-12-21): a 12 MB Duo 230 has about 8 MB of
# MemTotal, a 20 MB IIcx about 16 MB (3.5 to 4 MB go to the kernel)
mk /t/d12 "PowerBook Duo 230" 68030 none 9 4 640x400 "GSC" h
COPLAND_TEST_ROOT=/t/d12 sh /S05 > /dev/null 2>&1
check "12 MB Duo: no Bluebox, 2 MB app Macs, one at a time" '[ "$(v /t/d12/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 0 ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_MACS_MAX)" = 1 ]'
check "12 MB Duo: no Finder indexer" 'grep -qx DESK_NO_INDEX=1 /t/d12/run/copland/desk.env'
check "12 MB Duo: no print service or AppleTalk printers" '[ "$(v /t/d12/run/copland/macbox.env COPLAND_MAC_SERVICES)" = 0 ]'
check "12 MB Duo: tier tiny, 16 MB of swap, 768 KB kept for the desktop" '[ "$(v /t/d12/run/copland/macbox.env COPLAND_MEM_TIER)" = tiny ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_SWAP_MB)" = 16 ] && [ "$(v /t/d12/run/copland/macbox.env COPLAND_MEM_RESERVE)" = 768 ]'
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
check "20 MB IIcx: Bluebox 4 MB, app Macs 2 MB, two at a time" '[ "$(v /t/i20/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 4 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_MACS_MAX)" = 2 ]'
check "20 MB IIcx: tier small, 16 MB of swap, indexer paused while a Mac starts" '[ "$(v /t/i20/run/copland/macbox.env COPLAND_MEM_TIER)" = small ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_SWAP_MB)" = 16 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_INDEX_PAUSE)" = 1 ] && [ "$(v /t/i20/run/copland/macbox.env COPLAND_MEM_RESERVE)" = 1024 ]'
check "20 MB IIcx: Finder indexer kept" '! grep -q DESK_NO_INDEX /t/i20/run/copland/desk.env'
check "20 MB IIcx: print services kept" '[ "$(v /t/i20/run/copland/macbox.env COPLAND_MAC_SERVICES)" = 1 ]'
check "20 MB IIcx: Thousands on the TrueColor 24 recorded" '[ "$(v /t/i20/run/copland/machine FB_BPP)" = 16 ] && [ "$(v /t/i20/run/copland/machine FB_NAME)" = Generic_NuBus ]'
# A 16 MB SE/30 has about 12 MB of MemTotal (Snow: 12392 KB): tier tiny
mk /t/se16 "SE/30" 68030 68882 13 1 512x342 "SE/30" o
COPLAND_TEST_ROOT=/t/se16 sh /S05 > /dev/null 2>&1
check "16 MB SE/30: tier tiny, one 2 MB app Mac, no Bluebox" '[ "$(v /t/se16/run/copland/macbox.env COPLAND_MEM_TIER)" = tiny ] && [ "$(v /t/se16/run/copland/macbox.env COPLAND_MACS_MAX)" = 1 ] && [ "$(v /t/se16/run/copland/macbox.env COPLAND_APP_RAM_MAX)" = 2 ] && [ "$(v /t/se16/run/copland/macbox.env COPLAND_CONSOLE_RAM)" = 0 ]'
mk /t/i32 "IIcx" 68030 68882 17 32 640x480 "Generic NuBus" n
COPLAND_TEST_ROOT=/t/i32 sh /S05 > /dev/null 2>&1
check "20 MB IIcx: Millions recorded" '[ "$(v /t/i32/run/copland/machine FB_BPP)" = 32 ] && [ "$(v /t/i32/run/copland/machine FB)" = 640x480 ]'

# Grey panels by frame buffer (macfb's names: GSC, CSC), and colour screens
grey() { # dir: did S05 ask for greys?
    grep -qx DESK_GRAYSCALE=1 "$1/run/copland/desk.env"
}
mk /t/p150 "PowerBook 150" 68030 none 36 4 640x480 "GSC" p
COPLAND_TEST_ROOT=/t/p150 sh /S05 > /dev/null 2>&1
check "PowerBook 150: 16 greys on its 640x480 GSC panel" 'grey /t/p150'
mk /t/p160 "PowerBook 160" 68030 none 12 4 640x400 "GSC" q
COPLAND_TEST_ROOT=/t/p160 sh /S05 > /dev/null 2>&1
check "PowerBook 160 (class other): greys on the 640x400 GSC panel" 'grey /t/p160 && [ "$(v /t/p160/run/copland/machine CLASS)" = other ]'
mk /t/d250 "PowerBook Duo 250" 68030 none 20 4 640x400 "CSC" r
COPLAND_TEST_ROOT=/t/d250 sh /S05 > /dev/null 2>&1
check "Duo 250: greys on its CSC panel" 'grey /t/d250 && [ "$(v /t/d250/run/copland/machine CLASS)" = duo ]'
mk /t/d250m "PowerBook Duo 250" 68030 none 20 8 640x480 "CSC" s
COPLAND_TEST_ROOT=/t/d250m sh /S05 > /dev/null 2>&1
check "Duo 250 on a dock monitor (640x480): no greys" '! grey /t/d250m'
mk /t/d270 "PowerBook Duo 270c" 68030 68882 20 8 640x400 "CSC" t
COPLAND_TEST_ROOT=/t/d270 sh /S05 > /dev/null 2>&1
check "Duo 270c (colour CSC): no greys" '! grey /t/d270'
mk /t/d280 "PowerBook Duo 280" 68040 68040 20 4 640x400 "CSC" 2
COPLAND_TEST_ROOT=/t/d280 sh /S05 > /dev/null 2>&1
check "Duo 280: greys on its CSC panel" 'grey /t/d280'
# (the same size and depth as the grey 280: only the model tells them apart)
mk /t/d280c "PowerBook Duo 280c" 68040 68040 20 4 640x400 "CSC" u
COPLAND_TEST_ROOT=/t/d280c sh /S05 > /dev/null 2>&1
check "Duo 280c (colour CSC): no greys" '! grey /t/d280c'
mk /t/vx "IIvx" 68030 68882 20 8 640x480 "Brazil" v
COPLAND_TEST_ROOT=/t/vx sh /S05 > /dev/null 2>&1
check "IIvx (Brazil, 256 colours): no greys" '! grey /t/vx'
mk /t/ci "IIci" 68030 68882 20 8 640x480 "RBV" w
COPLAND_TEST_ROOT=/t/ci sh /S05 > /dev/null 2>&1
check "IIci (RBV, 256 colours): no greys" '! grey /t/ci'
# The owner's own words: a grey monitor on a NuBus card, and a way out
mk /t/cim "IIci" 68030 68882 20 8 640x870 "Toby" x
echo "root=x desktop copland.grays" > /t/cim/proc/cmdline
COPLAND_TEST_ROOT=/t/cim sh /S05 > /dev/null 2>&1
check "IIci with copland.grays on a Toby card: greys" 'grey /t/cim'
mk /t/ci16 "IIci" 68030 68882 20 16 640x480 "Generic NuBus" y
echo "root=x desktop copland.grays" > /t/ci16/proc/cmdline
COPLAND_TEST_ROOT=/t/ci16 sh /S05 > /dev/null 2>&1
check "copland.grays at Thousands: no greys" '! grey /t/ci16'
mk /t/ciu "IIci" 68030 68882 20 8 640x480 "Toby" z
echo "root=x desktop copland.grays" > /t/ciu/proc/cmdline
mkdir -p /t/ciu/run && : > /t/ciu/run/cmdline-untrusted
COPLAND_TEST_ROOT=/t/ciu sh /S05 > /dev/null 2>&1
check "copland.grays on an untrusted command line: ignored" '! grey /t/ciu'
mk /t/dc "PowerBook Duo 230" 68030 none 9 4 640x400 "GSC" 0
echo "root=x desktop copland.colors" > /t/dc/proc/cmdline
COPLAND_TEST_ROOT=/t/dc sh /S05 > /dev/null 2>&1
check "Duo 230 with copland.colors: no greys" '! grey /t/dc && grep -qx DESK_NO_INDEX=1 /t/dc/run/copland/desk.env'
mk /t/dcu "PowerBook Duo 230" 68030 none 9 4 640x400 "GSC" 1
echo "root=x desktop copland.colors" > /t/dcu/proc/cmdline
mkdir -p /t/dcu/run && : > /t/dcu/run/cmdline-untrusted
COPLAND_TEST_ROOT=/t/dcu sh /S05 > /dev/null 2>&1
check "copland.colors on an untrusted command line: the panel keeps its greys" 'grey /t/dcu'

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
# The ROM's checksum: summed once, then taken from rom.cksum while the
# ROM's inode, size and times stay; a new ROM is summed again
mk /t/rom "IIcx" 68030 68882 17 8 640x480 "Toby" 3
mkdir -p /t/rom/etc/macbox; head -c 300000 /dev/urandom > /t/rom/etc/macbox/ROM
COPLAND_TEST_ROOT=/t/rom sh /S05 > /dev/null 2>&1
want=$(cksum < /t/rom/etc/macbox/ROM | awk '{print $1 "/" $2}')
check "ROM checksum as cksum prints it" '[ "$(v /t/rom/var/lib/copland/machine.txt ROM_CKSUM)" = "$want" ]'
check "ROM checksum kept with the ROM's identity" '[ "$(cut -d" " -f2 /t/rom/var/lib/copland/rom.cksum)" = "$want" ]'
sed -i 's# [^ ]*$# 1/2#' /t/rom/var/lib/copland/rom.cksum
COPLAND_TEST_ROOT=/t/rom sh /S05 > /dev/null 2>&1
check "unchanged ROM: the kept checksum, not summed again" '[ "$(v /t/rom/var/lib/copland/machine.txt ROM_CKSUM)" = 1/2 ]'
head -c 300001 /dev/urandom > /t/rom/etc/macbox/ROM.new && mv /t/rom/etc/macbox/ROM.new /t/rom/etc/macbox/ROM
want=$(cksum < /t/rom/etc/macbox/ROM | awk '{print $1 "/" $2}')
COPLAND_TEST_ROOT=/t/rom sh /S05 > /dev/null 2>&1
check "new ROM: summed again" '[ "$(v /t/rom/var/lib/copland/machine.txt ROM_CKSUM)" = "$want" ]'
rm /t/rom/etc/macbox/ROM
COPLAND_TEST_ROOT=/t/rom sh /S05 > /dev/null 2>&1
check "no ROM: empty checksum" 'grep -qx ROM_CKSUM= /t/rom/var/lib/copland/machine.txt'

# The same files as the S05machine of commit 8ea278a (awk, sed, cat and tr) wrote,
# for ordinary and odd /proc and /sys contents
same() { # name mk-args...: run both on copies of one made-up Mac
    n=$1; shift
    mk /t/new-$n "$@"; mk /t/old-$n "$@"
    [ -z "${same_hook:-}" ] || { eval "$same_hook /t/new-$n"; eval "$same_hook /t/old-$n"; }
    COPLAND_TEST_ROOT=/t/new-$n sh /S05 > /t/new-$n.out 2>&1
    COPLAND_TEST_ROOT=/t/old-$n sh /S05old > /t/old-$n.out 2>&1
    for f in run/copland/machine run/copland/macbox.env run/copland/desk.env var/lib/copland/machine.txt etc/hostname; do
        cmp -s /t/new-$n/$f /t/old-$n/$f || { echo "  $n: $f differs"; diff /t/old-$n/$f /t/new-$n/$f | head -5; return 1; }
    done
    cmp -s /t/new-$n.out /t/old-$n.out || { echo "  $n: console differs"; diff /t/old-$n.out /t/new-$n.out; return 1; }
}
if [ -s /S05old ]; then
    check "same as before: Quadra 610" 'same q 610 "Quadra 610" 68040 68040 68 8 640x480 DAFB a'
    check "same as before: IIcx 16 MB" 'same i "IIcx" 68030 68882 12 8 640x480 "Generic NuBus" b'
    check "same as before: Duo, no FPU" 'same d "PowerBook Duo 230" 68030 none 9 4 640x400 GSC c'
    check "same as before: odd names" 'same o "IIcx (MODE32) *? [x] ü" 68030 "68882	extra	tabs" 12 8 640x480 "Rops/2 x*" 9'
    same_hook='odd() { printf "Model:   \t Apple Macintosh Q\nModel:\tsecond\n" > $1/proc/hardware; printf "CPU:68030\nFPU:68882\nMMU:\n" > $1/proc/cpuinfo; : > $1/sys/class/graphics/fb0/virtual_size; }; odd'
    check "same as before: no tab after FPU:, two Model lines, empty screen size" 'same p "x" 68030 none 12 8 640x480 "x" e'
    same_hook='nofb() { rm -rf $1/sys/class/graphics/fb0 $1/etc/copland/card; }; nofb'
    check "same as before: no frame buffer, no card file" 'same n "IIcx" 68030 68882 12 8 640x480 "x" f'
    same_hook='rom() { mkdir -p $1/etc/macbox; printf "rom bytes" > $1/etc/macbox/ROM; }; rom'
    check "same as before: with a ROM" 'same r "IIcx" 68030 68882 12 8 640x480 "x" g'
    same_hook=
else
    echo "(no S05machine of commit 8ea278a: the same-output checks are skipped)"
fi
echo "failures: $fails"
exit $fails
SH
