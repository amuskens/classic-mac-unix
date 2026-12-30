#!/bin/bash
# Host test of rootfs/usr/bin/copland-report under BusyBox (alpine) with
# made-up /proc, /sys, /etc, /var and kernel logs: an IIci with built-in
# video that lost bank A, an SE/30 whose command line Penguin emptied and
# whose saved boot log had wrapped, and tools/cards/mock-root.py's Quadra
# for the card section. The Mac boot volume copy needs a real HFS volume and
# is checked in QEMU instead (tools/cards/report-qemu.py).
#   tools/cards/test-report.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
q=$(mktemp -d "${TMPDIR:-/tmp}/report-test.XXXXXX")
trap 'rm -rf "$q"' EXIT
python3 tools/cards/mock-root.py "$q/q610" --q610
docker run --rm -i -v "$PWD/rootfs/usr/bin:/bin2:ro" -v "$q/q610:/t/q610" -v "$PWD/out:/out" alpine sh -s <<'SH'
set -u
export PATH=/bin2:$PATH
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
has() { grep -qF -- "$2" "$1"; }

# --- IIci, built-in RBV video, 20 MB with bank A lost
d=/t/ci; mkdir -p $d/proc $d/etc/copland $d/var/log $d/sys/class/graphics/fb0 \
    $d/sys/class/scsi_host/host0 $d/sys/bus/scsi/devices/0:0:0:0/block/sda $d/home/mac $d/proc/bus/input
printf 'CPU:\t\t68030\nMMU:\t\t68030\nFPU:\t\t68882\nModel:\t\tApple Macintosh IIci\nSystem Memory:\t16384K\n' > $d/proc/hardware
printf 'CPU:\t\t68030\nMMU:\t\t68030\nFPU:\t\t68882\nClocking:\t24.9MHz\n' > $d/proc/cpuinfo
printf 'MemTotal:       12600 kB\nMemFree:        3000 kB\nMemAvailable:   5000 kB\nSlab:           1900 kB\n' > $d/proc/meminfo
printf 'cpu  1 2 3 4\nbtime 1798104605\n' > $d/proc/stat
echo "root=/dev/sda5 ro rootwait init=/init console=tty0 desktop nubus.populate_procfs=1 cardreport" > $d/proc/cmdline
echo "root=/dev/sda5 ro rootwait init=/init console=tty0 desktop" > $d/etc/boot-cmdline
echo "abc1234 20261224T0900Z k1 i2" > $d/etc/copland/build
echo card=b > $d/etc/copland/card
echo "Linux version 6.18.68 (test)" > $d/proc/version
echo "Mac RBV" > $d/sys/class/graphics/fb0/name
echo 8 > $d/sys/class/graphics/fb0/bits_per_pixel
echo 640,480 > $d/sys/class/graphics/fb0/virtual_size
echo 640 > $d/sys/class/graphics/fb0/stride
echo mac_scsi > $d/sys/class/scsi_host/host0/proc_name
echo 0 > $d/sys/bus/scsi/devices/0:0:0:0/type
echo BlueSCSI > $d/sys/bus/scsi/devices/0:0:0:0/vendor
echo HD00 > $d/sys/bus/scsi/devices/0:0:0:0/model
printf 'I: Bus=0017\nN: Name="ADB keyboard"\nP: Phys=adb2:2.c2/input\n' > $d/proc/bus/input/devices
echo "mac:x:501:20:Mac:/home/mac:/bin/sh" > $d/etc/passwd
echo mac > $d/etc/autologin
chown 501:20 $d/home/mac
# Secrets the report must never carry: password hashes, Wi-Fi profiles and
# their log, ssh keys, the user's files, the environment
echo 'mac:$5$SECRETSHADOW:20000:0:99999:7:::' > $d/etc/shadow; chmod 600 $d/etc/shadow
mkdir -p $d/etc/bluescsi-wifi $d/home/mac/.ssh $d/home/mac/Documents
echo 'ssid=Home psk=SECRETPSK' > $d/etc/bluescsi-wifi/Home
echo 'joined Home with SECRETPSK' > $d/var/log/bluescsi-wifi.log
echo SECRETKEY > $d/home/mac/.ssh/id_ed25519
echo SECRETDOC > $d/home/mac/Documents/letter
export SECRET_TOKEN=SECRETENV
# copland-report as root writes the user's copy through su: the user must exist
echo 'mac:x:501:20:Mac:/home/mac:/bin/sh' >> /etc/passwd
printf 'boot     2026-12-23 20:00:00 UTC\nshutdown 2026-12-23 21:00:00 UTC\nboot     2026-12-24 09:30:05 UTC  abc1234 kernel=6.18.68_#Q7e56c2ab_Tue_Dec_29_19:51:00_UTC_2026\n' > $d/var/log/boots.log
printf '3.10 rcS start\n5.20 S04macrom start\n5.90 S04macrom done 0\n' > $d/var/log/rcS.log.0
printf '3.20 rcS start\n5.30 S04macrom start\n6.00 S04macrom done 0\n7.00 S15bluescsi start\n' > $d/var/log/rcS.log
cat > $d/var/log/dmesg.boot <<'EOF'
[    0.000000] Linux version 6.18.68 (test)
[    0.000000] Ignoring memory chunk at 0x0:0x400000 before the first chunk
[    0.000000] Fix your bootloader or use a memfile to make use of this area!
[    0.000000]   node   0: [mem 0x0000000004000000-0x0000000004ffffff]
[    0.000000] Detected Macintosh model: 11
[    0.000000]  Penguin bootinfo data:
[    0.000000]  Video: addr 0xfbb08000 row 0x280 depth 8 dimensions 640 x 480
[    0.000000]  Boottime: 0xe7529698 GMTBias: 0xffffb9b0
[    0.000000]  Machine ID: 11 CPUid: 0x1 memory size: 0x14
[    0.000000] Memory: 12020K/16384K available (2500K kernel code)
[    0.500000] macfb: framebuffer at 0xfbb08000, mapped to 0x(ptrval), size 300k
[    0.500000] macfb: mode is 640x480x8, linelength=640
[    0.510000] fb0: Mac RBV frame buffer device
[    0.600000] adb: Mac II ADB Driver v1.0 for Unified ADB
[    0.900000] scsi host0: Macintosh NCR5380 SCSI, irq 19, can_queue 16, cmd_per_lun 2, sg_tablesize 1, this_id 7, flags { CMD_SIZE }
[    1.200000] sd 0:0:0:0: [sda] 1048576 512-byte logical blocks
EOF
echo "[  500.000000] later line" > $d/now.dmesg
cd /t
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/now.dmesg sh /bin2/copland-report -o /t/ci.txt
r=/t/ci.txt
check "model ID and name" 'has $r "Gestalt model ID 11: Macintosh IIci"'
check "kernel model line" 'has $r "Model:		Apple Macintosh IIci"'
check "cpuinfo" 'has $r "Clocking:	24.9MHz"'
check "Penguin RAM" 'has $r "Mac OS reported (Penguin): 20 MB"'
check "lost RAM warning" 'has $r "WARNING: 4096 KB of the Mac'"'"'s RAM is not used by Linux."'
check "ignored chunk line" 'has $r "Ignoring memory chunk at 0x0:0x400000"'
check "memory node line" 'has $r "node   0: [mem 0x0000000004000000-0x0000000004ffffff]"'
check "MemAvailable" 'has $r "MemAvailable:   5000 kB"'
check "macfb mode" 'has $r "macfb: mode is 640x480x8, linelength=640"'
check "palette writer present" 'has $r "Linux can set the colours"'
check "fb0 summary" 'has $r "fb0: Mac RBV 640x480x8, line length 640"'
check "ADB backend" 'has $r "Backend: via-macii" && has $r "Mac II ADB Driver"'
check "ADB input" 'has $r "input: \"ADB keyboard\""'
check "SCSI host" 'has $r "host0: mac_scsi"'
check "SCSI device" 'has $r "0:0:0:0: type 0 BlueSCSI HD00"'
check "expected line" 'has $r "    root=/dev/sda5 ro rootwait init=/init console=tty0 desktop"'
check "running line" 'has $r "desktop nubus.populate_procfs=1 cardreport"'
check "nothing appended" 'has $r "Penguin passed the running line"'
check "build ID" 'has $r "Build:  abc1234 20261224T0900Z"'
check "card" 'has $r "Card:   b"'
check "Mac clock decoded" 'has $r "Mac clock at Penguin: 2026-12-24 09:30:00"'
check "boot minus Mac clock" 'has $r "minus the Mac clock at Penguin: 5 s"'
check "GMT bias" 'has $r "Mac time zone (GMT bias): -18000 s east of GMT (-5 h)"'
check "boots log" 'has $r "shutdown 2026-12-23 21:00:00 UTC"'
check "boots log kernel field" 'has $r "kernel=6.18.68_#Q7e56c2ab_"'
check "boot steps, last boot" 'has $r "rcS.log.0:" && has $r "5.90 S04macrom done 0"'
check "boot steps, this boot" 'has $r "7.00 S15bluescsi start"'
check "boot log not wrapped" '! has $r "had already wrapped"'
check "boot log included" 'has $r "Fix your bootloader"'
check "current log included" 'has $r "later line"'
check "tester notes" 'has $r "Shut Down (Special menu > Shut Down)"'
check "no secrets in the report" '! grep -qE "SECRET(SHADOW|PSK|KEY|DOC|ENV)" $r'
cp $r /out/ci.txt 2>/dev/null

# Root, no -o: the copy goes into the autologin user's ~/Mac, owned by them;
# a link left there is replaced, never followed
mkdir -m 0700 $d/home/mac/Mac && chown 501:20 $d/home/mac/Mac
echo keep > /t/victim; ln -s /t/victim $d/home/mac/Mac/copland-report.txt
touch /t/mark; sleep 1
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/now.dmesg sh /bin2/copland-report > /t/ci.out 2>&1
f=$d/home/mac/Mac/copland-report.txt
check "copy in ~/Mac" '[ -f $f ] && [ ! -L $f ] && has $f "Gestalt model ID 11"'
check "copy owned by the user" '[ "$(stat -c %u:%g:%a $f)" = 501:20:600 ]'
check "link not followed" '[ "$(cat /t/victim)" = keep ]'
check "says where it saved" 'has /t/ci.out "saved $f"'
check "nothing else written in the home" '[ "$(find $d/home/mac /t -newer /t/mark ! -type d | grep -v -e /t/ci.out | grep -v /Mac/copland-report.txt)" = "" ]'
check "no boot volume in a fake root" '! has /t/ci.out "boot volume"'
rm -f $f; rm -rf $d/home/mac/Mac; ln -s /t /home/linked 2>/dev/null
ln -s /t $d/home/mac/Mac
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/now.dmesg sh /bin2/copland-report > /t/ci2.out 2>&1
check "~/Mac as a link is refused" '[ ! -e /t/copland-report.txt ] && has /t/ci2.out "could not save"'

# --- SE/30: empty command line, Penguin built-in parameters, boot log wrapped,
# no palette, no boots.log, unknown model ID
d=/t/se; mkdir -p $d/proc $d/var/log
printf 'Model:\t\tApple Macintosh SE/30\nSystem Memory:\t8192K\n' > $d/proc/hardware
printf 'CPU:\t\t68030\n' > $d/proc/cpuinfo
: > $d/proc/cmdline
cat > $d/var/log/dmesg.boot <<'EOF'
[    0.400000] macfb: no palette (CLUT) driver for Generic NuBus video: at 1 bpp ...
[    0.400000] Built-in parameters used (no boot loader line): root=/dev/sda5
EOF
: > $d/now.dmesg
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/now.dmesg sh /bin2/copland-report -o - > /t/se.txt
r=/t/se.txt
check "empty line warning" 'has $r "WARNING: the command line is empty"'
check "built-in used" 'has $r "Penguin passed an empty line"'
check "wrapped note" 'has $r "the 16 KB log had already wrapped"'
check "model ID missing" 'has $r "Gestalt model ID: not in the kernel log"'
check "no palette" 'has $r "Palette: none."'
check "no fb" 'has $r "No frame buffer"'
check "no boots log" 'has $r "(no record yet)"'
check "no boot steps" '! has $r "rcS.log.0:"'
check "no Penguin clock" 'has $r "Penguin passed no Mac clock reading"'
check "not a disk boot" 'has $r "(none: not a disk boot)"'
check "no ADB backend" 'has $r "Backend: none found"'
check "no memory lines" 'has $r "  (none found)"'
check "no ADB lines" 'has $r "(no ADB lines in the kernel log)"'
check "no build ID" 'has $r "(no build ID: not a card image)"'

# Built-in parameters appended to Penguin's line
echo "root=/dev/sda5 desktop mac_ram=16M" > $d/proc/cmdline
printf '[    0.000000] Built-in parameters appended: mac_ram=16M\n[    0.000000]  Boottime: 0x0 GMTBias: 0x0\n' > $d/var/log/dmesg.boot
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/now.dmesg sh /bin2/copland-report -o /t/se2.txt
check "appended part" 'has /t/se2.txt "Built into the kernel and appended: mac_ram=16M"'
check "Penguin part" 'has /t/se2.txt "So Penguin passed: root=/dev/sda5 desktop"'
check "a 0 Mac clock is no reading" 'has /t/se2.txt "Penguin passed no Mac clock reading" && ! has /t/se2.txt "1904-01-01"'

# --- Quadra with a card in slot E (mock-root.py): nubus-report runs on the fake root
d=/t/q610; mkdir -p $d/var/log; cp $d/dmesg $d/var/log/dmesg.boot
COPLAND_REPORT_ROOT=$d COPLAND_REPORT_DMESG=$d/dmesg sh /bin2/copland-report -o /t/q.txt
check "card section" 'has /t/q.txt "Test Generic 8-bit Card"'
check "Quadra no palette" 'has /t/q.txt "Palette: none."'

# Options
sh /bin2/copland-report --bogus > /dev/null 2>&1; check "unknown option exits 2" '[ $? = 2 ]'
check "help" 'sh /bin2/copland-report --help | grep -q "Copies:"'
[ $fails = 0 ] && echo "all passed" || { echo "$fails failed"; exit 1; }
SH
