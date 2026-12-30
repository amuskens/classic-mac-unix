#!/bin/bash
# Host test of rootfs/etc/init.d/S07swap under BusyBox (alpine): making,
# going on with a part-written file, a file from the image, reuse, sizes,
# files that must not be used, no-swap, the background writer and its stop
# in /etc/init.d/shutdown. mkswap and swapon are stand-ins (a container
# cannot swapon); the real ones run in tools/appmacs/swap-file-test.py.
#   tools/overnight/test-s07swap.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i --tmpfs /var/lib/copland:size=120m --tmpfs /small:size=40m \
    -v "$PWD/rootfs/etc/init.d/S07swap:/S07:ro" \
    -v "$PWD/rootfs/etc/init.d/shutdown:/shutdown:ro" alpine sh -s <<'SH'
set -u
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
f=/var/lib/copland/swapfile
mkdir -p /stub /run/copland /etc/copland
# mkswap writes the signature at the end of the first 4 KB page; swapon
# wants it, and logs each file it put on
cat > /stub/mkswap <<'EOF'
#!/bin/sh
printf SWAPSPACE2 | dd of="$1" bs=1 seek=4086 conv=notrunc 2>/dev/null
echo "$1" >> /tmp/mkswap.log
EOF
cat > /stub/swapon <<'EOF'
#!/bin/sh
[ "$(dd if="$1" bs=1 skip=4086 count=10 2>/dev/null)" = SWAPSPACE2 ] || exit 1
echo "$1" >> /tmp/swapon.log
EOF
printf '#!/bin/sh\nexit 0\n' > /stub/swapoff
chmod 755 /stub/*
export PATH=/stub:$PATH
env16() { echo COPLAND_SWAP_MB=${1:-16} > /run/copland/macbox.env; }
reset() { rm -f $f $f.new /tmp/*.log /tmp/out /etc/copland/*; env16; }
run() { sh /S07 > /tmp/out 2>&1; cat /tmp/out | sed 's/^/    /'; }
size() { stat -c %s "$1" 2>/dev/null; }
byte() { dd if="$1" bs=1 skip="$2" count=1 2>/dev/null | od -An -tx1 | tr -d ' '; }
ff() { tr '\000' '\377' < /dev/zero | head -c "$2" > "$1"; }

echo "== 1. first boot: no file"
reset; run
check "made in the foreground" 'grep -q "16 MB ($f, made)" /tmp/out'
check "the file is 16 MB, 0600, root's" '[ "$(stat -c %s:%a:%u $f)" = 16777216:600:0 ]'
check "no swapfile.new left" '[ ! -e $f.new ]'
check "swapon ran once" '[ "$(cat /tmp/swapon.log)" = "$f" ]'
ino=$(stat -c %i $f)

echo "== 2. next boot: the finished file is reused"
rm -f /tmp/*.log; run
check "swap on without making it again" 'grep -q "swap: 16 MB ($f)" /tmp/out && [ ! -e /tmp/mkswap.log ]'
check "same file" '[ "$(stat -c %i $f)" = "$ino" ]'
: > $f.new; run
check "a stale swapfile.new beside a good file is removed" '[ ! -e $f.new ]'
chmod 0644 $f; rm -f /tmp/*.log; run
check "a finished file of another mode: 0600 again, swap on" '[ "$(stat -c %a $f)" = 600 ] && [ "$(cat /tmp/swapon.log)" = "$f" ]'
check "same file after the mode fix" '[ "$(stat -c %i $f)" = "$ino" ]'

echo "== 3. a boot stopped after 5.5 MB and 1000 bytes"
reset; ff $f.new 5768168; run
check "says it goes on at 5 MB" 'grep -q "going on with the swap file at 5 of 16 MB" /tmp/out'
check "made" 'grep -q "made)" /tmp/out && [ "$(size $f)" = 16777216 ]'
check "the first 5 MB were kept (not rewritten)" '[ "$(byte $f 5242879)" = ff ] && [ "$(byte $f 1048576)" = ff ]'
check "the last whole 64 KB block kept, the part one written again" '[ "$(byte $f 5767167)" = ff ] && [ "$(byte $f 5767168)" = 00 ] && [ "$(byte $f 5768000)" = 00 ]'
check "the rest is zeros" '[ "$(byte $f 16777215)" = 00 ]'

echo "== 4. a file written with the image (make-hda.sh SWAP_MB=16)"
reset; ff $f.new 16777216; chmod 0644 $f.new; run
check "made without dd: its blocks are the image's" 'grep -q "made)" /tmp/out && [ "$(byte $f 8388608)" = ff ] && [ "$(byte $f 16777215)" = ff ]'
check "mode 0600" '[ "$(stat -c %a $f)" = 600 ]'
check "no progress message" '! grep -q "going on" /tmp/out'

echo "== 5. a full-size swapfile.new with holes (power cut)"
reset; truncate -s 16777216 $f.new; run
check "not used: removed" 'grep -q "did not go on" /tmp/out && [ ! -e $f ] && [ ! -e $f.new ] && [ ! -e /tmp/mkswap.log ]'
run
check "the next boot makes it again" 'grep -q "made)" /tmp/out && [ "$(size $f)" = 16777216 ]'

echo "== 6. swapfile.new is a link"
reset; echo keep > /tmp/target; ln -s /tmp/target $f.new; run
check "the link is removed, its target untouched" '[ "$(cat /tmp/target)" = keep ] && [ ! -L $f.new ] && [ "$(size $f)" = 16777216 ]'
reset; echo keep > /tmp/target; ln -s /tmp/target $f; run
check "a link as the swap file: removed, target untouched" '[ "$(cat /tmp/target)" = keep ] && [ ! -L $f ] && [ "$(size $f)" = 16777216 ]'

echo "== 7. swapfile.new not root's"
reset; ff $f.new 8388608; chown 501 $f.new; run
check "written again from zero" '! grep -q "going on" /tmp/out && [ "$(byte $f 1048576)" = 00 ] && [ "$(stat -c %u $f)" = 0 ]'

echo "== 8. swapfile.new larger than wanted"
reset; ff $f.new 20971520; run
check "cut to 16 MB and made" 'grep -q "made)" /tmp/out && [ "$(size $f)" = 16777216 ]'

echo "== 9. swap-mb 8 with a finished 16 MB file"
reset; run; echo 8 > /etc/copland/swap-mb; rm -f /tmp/*.log; run
check "the file becomes 8 MB, from the old one's blocks" 'grep -q "8 MB ($f, made)" /tmp/out && [ "$(size $f)" = 8388608 ] && [ ! -e $f.new ]'
rm -f /etc/copland/swap-mb; run
check "back to 16: grown from 8 MB" 'grep -q "going on with the swap file at 8 of 16 MB" /tmp/out && [ "$(size $f)" = 16777216 ]'

echo "== 10. no-swap"
reset; ff $f.new 4194304; run; touch /etc/copland/no-swap; run
check "both files removed" 'grep -q "swap file removed" /tmp/out && [ ! -e $f ] && [ ! -e $f.new ]'
reset; ff $f.new 4194304; touch /etc/copland/no-swap; run
check "a part file is removed too" '[ ! -e $f.new ]'
reset; env16 0; ff $f.new 4194304; run
check "tier without swap (COPLAND_SWAP_MB=0): removed" '[ ! -e $f.new ]'

echo "== 11. the background writer (no time in the foreground)"
reset; COPLAND_SWAP_FG=0 sh /S07 > /tmp/out 2>&1; sed 's/^/    /' /tmp/out
check "1 MB in the foreground, the rest in the background" 'grep -q "1 of 16 MB written, the rest in the background" /tmp/out'
i=0; while [ -s /run/copland/swap.pid ] && [ $i -lt 100 ]; do usleep 100000; i=$((i + 1)); done
check "the background writer made it and removed its pid file" '[ "$(size $f)" = 16777216 ] && [ ! -e $f.new ] && [ "$(cat /tmp/swapon.log)" = "$f" ] && [ ! -e /run/copland/swap.pid ]'

echo "== 12. shutdown while the background writer runs"
reset; ff $f.new 3145728
# a slow dd, so that shutdown finds it running: a process named dd
# (bash's exec -a; BusyBox would run its dd applet) that waits first
apk add -q --no-cache bash > /dev/null 2>&1 || echo "    (no bash: no process named dd, this case fails)"
mkdir -p /slow
cat > /slow/dd <<'EOF'
#!/bin/bash
case " $* " in *" count=16 "*) exec /bin/busybox dd "$@";; esac
exec -a dd bash -c 'sleep 30; exec /bin/busybox dd "$@"' dd "$@"
EOF
chmod 755 /slow/dd
PATH=/slow:$PATH COPLAND_SWAP_FG=0 sh /S07 > /tmp/out 2>&1; sed 's/^/    /' /tmp/out
w=$(cat /run/copland/swap.pid)
# (only the writer's part of the shutdown script)
sed -n '/^w=$(cat \/run\/copland\/swap.pid/,/^}/p' /shutdown > /tmp/stop
check "the shutdown script has the stop" 'grep -q "pkill -TERM -x -P" /tmp/stop'
sleep 1; sh /tmp/stop
check "writer stopped" '[ ! -d /proc/$w ]'
sleep 1
check "the part file stays, not mkswapped, no swap file" '[ -e $f.new ] && [ ! -e $f ] && [ ! -e /tmp/mkswap.log ]'
run
check "the next boot goes on with it" 'grep -q "going on with the swap file at" /tmp/out && [ "$(size $f)" = 16777216 ] && [ "$(byte $f 1048576)" = ff ]'

echo "== 13. not enough room on the root"
rm -f /tmp/*.log
# (S07swap's paths are fixed: run a copy that writes to /small)
sed 's|/var/lib/copland|/small|g' /S07 > /tmp/S07small
rm -f /small/*; ff /small/swapfile.new 2097152; sh /tmp/S07small > /tmp/out 2>&1; sed 's/^/    /' /tmp/out
check "says why, keeps the part file" 'grep -q "swap: none (" /tmp/out && [ "$(size /small/swapfile.new)" = 2097152 ]'

echo "fails: $fails"
[ "$fails" = 0 ]
SH
