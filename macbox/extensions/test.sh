#!/bin/bash
# Host test of macbox-extensions (docs/control-panels.md, "Startup
# extensions"): a made-up System disk, a MacBox delta over it in the
# m68k (big-endian) layout macbox writes, and the helper run as an
# ordinary user. Needs docker with the apple-linux-build image and the
# build volume's hfsutils source (after one scripts/build.sh). No Apple
# software is used. Work files: out/extensions-test.
#   macbox/extensions/test.sh
set -euo pipefail
cd "$(dirname "$0")/../.."
VOL=${BUILD_VOLUME:-apple-linux-work}
t=$PWD/out/extensions-test
rm -rf "$t" && mkdir -p "$t"
docker run --rm -i -v "$PWD":/src:ro -v "$VOL":/work:ro -v "$t":/t apple-linux-build bash -s <<'SH'
set -u
lib=/work/hfsutils-3.2.6/libhfs
[ -d $lib ] || { echo "run scripts/build.sh once: no hfsutils in the build volume" >&2; exit 1; }
gcc -fsyntax-only -Wall -Wextra -Werror -I$lib /src/macbox/extensions/macbox-extensions.c || exit 1
bash /src/macbox/extensions/build.sh /work/hfsutils-3.2.6 /usr/local/bin/macbox-extensions gcc 2>/dev/null || exit 1
(cd $lib && gcc -w -Os -fno-strict-aliasing -I. -DSTDC_HEADERS -DHAVE_MKTIME -DHAVE_UNISTD_H -DHAVE_FCNTL_H \
    os/unix.c data.c block.c low.c medium.c file.c btree.c node.c record.c volume.c hfs.c version.c \
    /src/macbox/extensions/test_disk.c -o /usr/local/bin/test_disk) || exit 1
useradd -u 501 -m -d /home/mac mac
useradd -u 502 -m -d /home/other other
KEY=0123456789abcdef
D=/var/lib/macbox/box501-$KEY/disk
mkdir -p $D && chown mac $D && chmod 700 $D
base=/t/base.dsk
test_disk make $base
chmod 444 $base
cat > /t/delta.py <<'PY'
import os, struct, sys, zlib
cmd, base, delta = sys.argv[1:4]
def geometry(nblocks):
    bl = (nblocks + 7) // 8
    return bl, 4096 + ((bl + 4095) & ~4095)
if cmd == "make":
    # MBXDELT1 v2, big-endian, 76 bytes: a snapshot stamp, a made-up base
    # identity; the first 40 blocks (the MDB, the trees) already copied up
    size = os.path.getsize(base)
    n = (size + 511) // 512
    bl, off = geometry(n)
    h = b"MBXDELT1" + struct.pack(">IIIIQQ", 2, 512, n, 4096, off, 0x1122334455667788)
    h += struct.pack(">QQIIII", size, 0, 1, 2, 3, 1) + b"\0" * 4
    h = h[:72] + struct.pack(">I", zlib.crc32(h))
    assert len(h) == 76
    bm = bytearray(bl)
    src = open(base, "rb").read()
    with open(delta, "wb") as f:
        f.write(h)
        f.truncate(off + n * 512)
        for b in range(40):
            bm[b >> 3] |= 0x80 >> (b & 7)
            f.seek(off + b * 512)
            f.write(src[b * 512:(b + 1) * 512])
        f.seek(4096)
        f.write(bm)
elif cmd == "flat":
    d = open(delta, "rb").read()
    n, = struct.unpack(">I", d[16:20])
    off, = struct.unpack(">Q", d[24:32])
    stamp, = struct.unpack(">Q", d[32:40])
    crc, = struct.unpack(">I", d[72:76])
    assert zlib.crc32(d[:72] + b"\0" * 4) == crc, "header CRC"
    bl, _ = geometry(n)
    bm = d[4096:4096 + bl]
    src = bytearray(open(base, "rb").read())
    used = 0
    for b in range(n):
        if bm[b >> 3] & (0x80 >> (b & 7)):
            used += 1
            src[b * 512:(b + 1) * 512] = d[off + b * 512:off + (b + 1) * 512]
    open(sys.argv[4], "wb").write(src)
    print("stamp=%x blocks=%d" % (stamp, used))
PY
python3 /t/delta.py make $base $D/system.delta
chown mac $D/system.delta && chmod 600 $D/system.delta
cp $D/system.delta /t/before.delta
# ~/Mac/Extensions as the shared folder stores it
X=/home/mac/Mac/Extensions
mkdir -p $X/.rsrc $X/.finf
printf 'new data' > "$X/New Ext"; printf 'new rsrc' > "$X/.rsrc/New Ext"
printf 'INITnewx\001\000' > "$X/.finf/New Ext"; head -c 22 /dev/zero >> "$X/.finf/New Ext"
printf 'app' > "$X/Some App"; printf 'r' > "$X/.rsrc/Some App"
printf 'APPLnewx' > "$X/.finf/Some App"; head -c 24 /dev/zero >> "$X/.finf/Some App"
printf 'g' > "$X/Gamma"; printf 'INITtest' > "$X/.finf/Gamma"; head -c 24 /dev/zero >> "$X/.finf/Gamma"
ln -s "/t/base.dsk" "$X/Linked"
chown -R mac /home/mac/Mac
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
MX() { setpriv --reuid=501 --regid=501 --clear-groups macbox-extensions "$@" < $base; }
hexof() { printf '%s' "$1" | od -An -tx1 | tr -d ' \n'; }
flat() { python3 /t/delta.py flat $base $D/system.delta /t/flat.dsk; }

MX list $KEY > /t/list; rc=$?
check "list runs" '[ $rc = 0 ]'
check "list: on Alpha" "grep -qx 'on $(hexof Alpha) $(hexof INIT) $(hexof test)' /t/list"
check "list: on Beta" "grep -qx 'on $(hexof Beta) $(hexof shlb) $(hexof test)' /t/list"
check "list: off Gamma" "grep -qx 'off $(hexof Gamma) $(hexof INIT) $(hexof test)' /t/list"
check "list: off Café (MacRoman)" "grep -q '^off 4361668e ' /t/list"
check "list: new New Ext" "grep -qx 'new $(hexof 'New Ext') $(hexof INIT) $(hexof newx) $(hexof 'New Ext')' /t/list"
check "list: no application, no link" "! grep -q '$(hexof 'Some App')\|$(hexof Linked)' /t/list"
check "list: not a name already on the disk" "! grep -q '^new $(hexof Gamma) ' /t/list"
check "list: five lines" '[ $(wc -l < /t/list) = 5 ]'
check "list writes nothing" 'cmp -s $D/system.delta /t/before.delta'
cmp -s $base /t/base.dsk; check "base untouched" '[ $? = 0 ]'

MX apply $KEY +$(hexof Beta) 2>/dev/null; rc=$?
check "a refusal leaves even the stamp" '[ $rc = 4 ] && cmp -s $D/system.delta /t/before.delta'
MX apply $KEY -$(hexof Alpha) +$(hexof Gamma) +4361668e "=$(hexof 'New Ext')"; rc=$?
check "apply runs" '[ $rc = 0 ]'
flat > /t/flat.txt
check "stamp cleared, CRC good" 'grep -q "^stamp=0 " /t/flat.txt'
test_disk ls /t/flat.dsk ":System Folder:Extensions" > /t/on
test_disk ls /t/flat.dsk ":System Folder:Extensions (Disabled)" > /t/off
check "Alpha disabled" 'grep -qx "INIT/test Alpha" /t/off && ! grep -q Alpha /t/on'
check "Gamma enabled" 'grep -qx "INIT/test Gamma" /t/on && ! grep -q Gamma /t/off'
check "Café enabled" "grep -q \"\$(printf 'Caf\\216')\" /t/on"
check "Beta stays" 'grep -qx "shlb/test Beta" /t/on'
check "New Ext added as INIT/newx" 'grep -qx "INIT/newx New Ext" /t/on'
check "New Ext forks" '[ "$(test_disk cat /t/flat.dsk ":System Folder:Extensions:New Ext" 0)" = "new data" ] &&
    [ "$(test_disk cat /t/flat.dsk ":System Folder:Extensions:New Ext" 1)" = "new rsrc" ]'
check "moved forks intact" '[ "$(test_disk cat /t/flat.dsk ":System Folder:Extensions (Disabled):Alpha" 1)" = "alpha rsrc" ]'
check "the Linux copy stays" '[ -f "$X/New Ext" ]'
cmp -s $base /t/base.dsk; check "base still untouched" '[ $? = 0 ]'

cp $D/system.delta /t/mid.delta
MX apply $KEY "=$(hexof 'New Ext')" 2>/t/err; rc=$?
check "adding it twice is refused" '[ $rc = 4 ] && grep -q "already" /t/err && cmp -s $D/system.delta /t/mid.delta'
MX apply $KEY +$(hexof Beta) 2>/t/err; rc=$?
check "enabling what is on is refused, nothing written" '[ $rc = 4 ] && cmp -s $D/system.delta /t/mid.delta'
MX apply $KEY -$(hexof Beta) +$(hexof Nope) 2>/t/err; rc=$?
check "one bad change writes none" '[ $rc = 4 ] && cmp -s $D/system.delta /t/mid.delta'
MX apply $KEY "=$(hexof 'Some App')" 2>/t/err; rc=$?
check "an application is refused" '[ $rc = 4 ] && grep -q "not an extension" /t/err'
MX apply $KEY "=$(hexof Linked)" 2>/t/err; rc=$?
check "a symbolic link is refused" '[ $rc = 4 ]'
MX apply $KEY "=$(hexof '../x')" 2>/t/err; rc=$?
check "a path is refused" '[ $rc = 4 ]'
MX apply $KEY -3a41 2>/t/err; rc=$?
check "a colon in a name is usage" '[ $rc = 64 ]'
MX apply $KEY -$(hexof Beta) -$(hexof 'New Ext'); rc=$?
check "disable two" '[ $rc = 0 ]'
flat >/dev/null
test_disk ls /t/flat.dsk ":System Folder:Extensions" > /t/on
check "only Gamma and Café on" '[ "$(wc -l < /t/on)" = 2 ] && grep -q Gamma /t/on'

# A running Mac holds the delta LOCK_EX
rm -f /t/locked
setpriv --reuid=501 --regid=501 --clear-groups flock -x $D/system.delta sh -c 'touch /t/locked; sleep 3' &
while [ ! -e /t/locked ]; do sleep 0.1; done
MX list $KEY >/dev/null 2>/t/err; rc=$?
check "list while running: 2" '[ $rc = 2 ] && grep -q running /t/err'
MX apply $KEY +$(hexof Beta) 2>/dev/null; rc=$?
check "apply while running: 2" '[ $rc = 2 ]'
wait
# Another user, root, a foreign base
rc=0; su other -s /bin/sh -c "macbox-extensions list $KEY" < $base >/dev/null 2>&1 || rc=$?
check "another user has no disk" '[ $rc = 3 ]'
rc=0; macbox-extensions list $KEY < $base >/dev/null 2>&1 || rc=$?
check "root is refused" '[ $rc = 64 ]'
head -c 2097152 /dev/zero > /t/other.dsk
rc=0; su mac -s /bin/sh -c "macbox-extensions list $KEY" < /t/other.dsk >/dev/null 2>&1 || rc=$?
check "a base of another size is refused" '[ $rc = 3 ]'
ln -sf /t/before.delta $D/link.delta
mv $D/system.delta $D/real.delta && ln -s real.delta $D/system.delta
rc=0; MX list $KEY >/dev/null 2>&1 || rc=$?
check "a linked delta is refused" '[ $rc = 3 ]'
echo "failures: $fails"
exit $fails
SH
