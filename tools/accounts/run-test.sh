#!/bin/bash
# End-to-end test of the account model in QEMU (docs/accounts.md).
#   tools/accounts/run-test.sh [OUTDIR]        default out/accounts-run
# Boots out/vmlinux + out/initramfs.cpio.gz with a COPY of the Mac disk that
# has NetTest (tools/nettest) and UnixTest (tools/accounts/unixtest) in
# Startup Items ("Acct UnixTest": it sorts first and quits; NetTest waits
# for a click). On the serial console, logged in automatically as mac, it
# checks: mmap_min_addr and page 0 (lowmap), device and file modes, doas
# before and after "passwd", a second user (mkuser), the login prompt with
# autologin off (root refused, mac with its new password), then waits for
# the Mac: macbox's credentials, the Unix volume in both directions, and
# NetTest's report through slirp. Results: OUTDIR/serial.log, screenshots.
# Extra QEMU options: QEMU_TEST_ARGS (e.g. "--icount 8").
set -euo pipefail
cd "$(dirname "$0")/../.."
OUT=${1:-out/accounts-run}
PW=Secret-pw1
tools/nettest/build.sh >/dev/null
tools/accounts/unixtest/build.sh >/dev/null
tools/nettest/make-disk.sh 'hdel ":Shutdown Check"' \
    'hcopy -m out/accounts/UnixTest.bin ":System Folder:Startup Items:Acct UnixTest"' >/dev/null
# (setsid: the listeners survive the serial login session ending)
L1='setsid sh -c "(echo \"hello Mac, this is Linux $(uname -r)\"; sleep 30) | nc -l -p 7777 > /tmp/tcp7777.txt 2>&1" &'
L2='setsid sh -c "sleep 1200 | nc -l -p 7778 > /tmp/tcp7778.txt 2>&1" &'
L3='setsid sh -c "(dd if=/dev/zero bs=1024 count=300 2>/dev/null; sleep 60) | nc -l -p 7779 > /dev/null 2>&1" &'
L4='setsid sh -c "sleep 1200 | nc -l -p 7780 > /tmp/tcp7780.bin 2>/dev/null" &'
WAIT='for i in $(seq 135); do [ -e /home/mac/Mac/from-mac.txt ] && grep -q "report to Linux" /tmp/tcp7778.txt 2>/dev/null && break; sleep 4; done; sleep 10'
SHOW='echo ==report; id; P=$(macbox-pid); echo "macbox pid $P"; grep -E "^(Uid|Gid|Groups|CapInh|CapPrm|CapEff|CapBnd|CapAmb|NoNewPrivs)" /proc/$P/status; for t in /proc/$P/task/*; do echo "  task ${t##*/}: $(grep -E "^(Uid|Gid|CapEff|NoNewPrivs)" $t/status | tr "\n\t" "  ")"; done; ps -o pid,user,group,args | grep -v grep | grep -E "macbox|login|getty|-sh"; ls -lna /home/mac /home/mac/Mac /var/lib/macbox/main/mac; echo ==from-mac.txt; cat /home/mac/Mac/from-mac.txt; echo ==7778; cat /tmp/tcp7778.txt; echo ==7777; cat /tmp/tcp7777.txt; echo "==7780 bytes received: $(wc -c < /tmp/tcp7780.bin)"; echo ==macbox.log; grep -v "^  [ad][0-7] \|^   [0-9a-f]" /var/log/macbox.log | head -80; cat /proc/sys/vm/mmap_min_addr; lowmap; echo "==e""nd"'
python3 scripts/qemu-test.py --ram 128 --disk out/net/sys-net.dsk --append "macbox" \
    --out "$OUT" --timeout 400 ${QEMU_TEST_ARGS:-} \
    -c 'id; cat /proc/sys/vm/mmap_min_addr; lowmap; echo "lowmap exit $?"' \
    -c 'ls -ln /dev/fb0 /dev/sda /dev/tty1 /dev/console /dev/input; echo "== world-writable in /dev:"; find /dev -perm -0002 ! -type l | xargs ls -lnd' \
    -c 'ls -lnd /home/mac /root /etc/shadow /etc/doas.conf /etc/passwd /usr/bin/doas /usr/bin/passwd /bin/busybox' \
    -c 'echo "hello from Linux, written by $(id -un)" > /home/mac/Mac/from-linux.txt; ls -lna /home/mac' \
    -c "$L1" -c "$L2" -c "$L3" -c "$L4" \
    -c 'doas id; echo "doas exit $?"' \
    -c 'doas /usr/sbin/macbox-start; echo "macbox-start from the serial console: exit $?"' \
    -c 'su -c id root; echo "su exit $?"' \
    -c 'time cryptpw -m sha256 test-password abcdefgh' \
    --at "5:passwd" --at "12:$PW" --at "19:$PW" \
    --at "26:doas id" --at "33:wrong-password" \
    --at "42:doas id" --at "49:$PW" \
    --at '56:doas grep -E "^(root|mac|bob):" /etc/shadow' --at "63:$PW" \
    --at '70:doas mkuser bob "Bob Test"' --at "77:$PW" \
    --at '84:ls -lna /home /home/bob; grep -E "bob|admin|staff" /etc/passwd /etc/group' \
    --at '91:doas sh -c "cp /etc/autologin /tmp/autologin.saved; : > /etc/autologin"' --at "98:$PW" \
    --at "105:exit" \
    --at "115:root" --at "122:$PW" \
    --at "135:mac" --at "142:$PW" \
    --at '150:id; doas sh -c "cp /tmp/autologin.saved /etc/autologin"' --at "157:$PW" \
    --at "165:$WAIT; $SHOW" \
    --shots 200,320 --wait-for "==end" >/dev/null 2>&1 || true
tr -d '\r' < "$OUT/serial.log" > "$OUT/session.txt"
echo "serial console: $OUT/session.txt; screenshots: $OUT/shot-200s.png $OUT/shot-320s.png $OUT/screen.png"
