#!/bin/bash
# Host test of rootfs/etc/init.d/S06bootlog under BusyBox (alpine): the
# boot line in /var/log/boots.log (docs/cards-runbook.md, "boots.log"),
# with a stand-in uname whose version has a double space ("Dec  3", as
# the kernel's build date has for days below 10), and the trim to 40
# lines once the log is longer than 60.
#   tools/overnight/test-s06bootlog.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/etc/init.d/S06bootlog:/S06:ro" alpine sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
mkdir -p /fake /var/log /etc/copland
cat > /fake/uname <<'U'
#!/bin/sh
r="6.18.68"; v="#p254ac6c5 Tue Dec  3 01:47:00 UTC 2026"
case "$*" in "-r") echo "$r";; "-v") echo "$v";; "-r -v") echo "$r $v";; *) exit 1;; esac
U
cat > /fake/dmesg <<'U'
#!/bin/sh
echo "[    0.000000] Linux version 6.18.68"
U
chmod 755 /fake/uname /fake/dmesg
export PATH=/fake:$PATH
echo "abc1234 20261230T0900Z k1 i2" > /etc/copland/build
bt=$(sed -n 's/^btime //p' /proc/stat)
when=$(date -u -d "@$bt" '+%Y-%m-%d %H:%M:%S')
want="boot     $when UTC  abc1234 20261230T0900Z k1 i2 kernel=6.18.68_#p254ac6c5_Tue_Dec__3_01:47:00_UTC_2026"
sh /S06
check "the boot line, the version's spaces each as _" '[ "$(cat /var/log/boots.log)" = "$want" ]'
check "dmesg.boot written" 'grep -q "Linux version" /var/log/dmesg.boot'
sh /S06
check "the previous boot's dmesg kept as dmesg.boot.0" '[ -s /var/log/dmesg.boot.0 ]'
check "60 lines or fewer: kept" '[ "$(wc -l < /var/log/boots.log)" = 2 ]'
: > /var/log/boots.log
i=0; while [ $i -lt 60 ]; do echo "old $i" >> /var/log/boots.log; i=$((i + 1)); done
sh /S06
check "61 lines: cut to the last 40" '[ "$(wc -l < /var/log/boots.log)" = 40 ] && [ "$(tail -1 /var/log/boots.log)" = "$want" ] && [ "$(head -1 /var/log/boots.log)" = "old 21" ]'
rm /etc/copland/build; : > /var/log/boots.log; sh /S06
check "no build file: an empty build field" '[ "$(cat /var/log/boots.log)" = "boot     $when UTC   kernel=6.18.68_#p254ac6c5_Tue_Dec__3_01:47:00_UTC_2026" ]'
echo "failures: $fails"
exit $fails
SH
