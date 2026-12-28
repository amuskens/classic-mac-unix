#!/bin/bash
# Host test of macrom-import, S04macrom and the desktop's ROM note
# (docs/universal-image.md, "Beta images without a ROM").
#   macbox/romimport/test.sh
# Needs docker with the apple-linux-build image and the build volume's
# hfsutils source (after one scripts/build.sh), and hfsutils on the host
# (hformat, hcopy, hmkdir: Homebrew "hfsutils"). Uses made-up ROMs with
# valid checksums only; no Apple ROM is read. Work files: out/romimport-test.
set -euo pipefail
cd "$(dirname "$0")/../.."
VOL=${BUILD_VOLUME:-apple-linux-work}
t=$PWD/out/romimport-test
rm -rf "$t" && mkdir -p "$t/in" "$t/bin"
hh=$t/hfshome && mkdir -p "$hh"
H() { HOME=$hh "$@"; }

python3 - "$t/in" <<'PY'
import os, random, struct, sys
d = sys.argv[1]
def rom(size, first, version):
    """A made-up ROM: zeros, the version word at 8, and filler words so
    that the 16-bit words after the first long add up to it."""
    b = bytearray(size)
    struct.pack_into(">I", b, 0, first)
    struct.pack_into(">H", b, 8, version)
    need = (first - version) & 0xffffffff
    off = 16
    while need:
        w = min(need, 0xffff)
        struct.pack_into(">H", b, off, w)
        need -= w
        off += 2
    return bytes(b)
roms = {
    "a": rom(1 << 20, 0xF1ACAD13, 0x067C),   # class A
    "b": rom(1 << 20, 0x420DBFF3, 0x067C),   # class B
    "c": rom(1 << 19, 0x368CADFE, 0x067C),   # class C, 512 KB
    "d": rom(1 << 18, 0x97221136, 0x0178),   # class D (Mac II family)
    "se": rom(1 << 18, 0xB2E362A8, 0x0276),  # SE: not 32-bit clean
}
for k, v in roms.items():
    open(os.path.join(d, "rom-" + k), "wb").write(v)
bad = bytearray(roms["a"]); bad[0x40000] ^= 1
open(os.path.join(d, "rom-damaged"), "wb").write(bad)
open(os.path.join(d, "rom-short"), "wb").write(roms["a"][:900000])
open(os.path.join(d, "rom-big"), "wb").write(roms["a"] + roms["a"])
random.seed(68030)
open(os.path.join(d, "garbage.hfs"), "wb").write(bytes(random.getrandbits(8) for _ in range(1 << 20)))
PY

mkvol() { # image path-in-volume file [folder]
    dd if=/dev/zero of="$1" bs=1048576 count=3 2>/dev/null
    H hformat -l MacOS "$1" >/dev/null
    H hmount "$1" >/dev/null
    [ -z "${4:-}" ] || H hmkdir ":$4"
    [ -z "$3" ] || H hcopy -r "$3" "$2"
    H humount >/dev/null
}
mkvol "$t/in/vol-a.hfs" ":Mac ROM" "$t/in/rom-a"
mkvol "$t/in/vol-c.hfs" ":Copland:Mac ROM" "$t/in/rom-c" Copland
mkvol "$t/in/vol-d.hfs" ":Desktop Folder:Mac ROM" "$t/in/rom-d" "Desktop Folder"
mkvol "$t/in/vol-damaged.hfs" ":Mac ROM" "$t/in/rom-damaged"
mkvol "$t/in/vol-big.hfs" ":Mac ROM" "$t/in/rom-big"
mkvol "$t/in/vol-none.hfs" "" ""
mkvol "$t/in/vol-dir.hfs" "" "" "Mac ROM"
# Damaged volumes: the class A volume with bytes of its catalog, extents
# and master directory block overwritten. None may install anything but
# the intact ROM, and the import must come back each time.
python3 - "$t/in" <<'PY'
import os, random, sys
d = sys.argv[1]
src = open(os.path.join(d, "vol-a.hfs"), "rb").read()
random.seed(40)
for i in range(40):
    b = bytearray(src)
    # MDB (1024..1535), then the first 64 KB where hformat puts the trees
    for _ in range(random.choice((1, 4, 32, 256))):
        off = random.choice((random.randrange(1024, 1536), random.randrange(1536, 65536)))
        b[off] = random.getrandbits(8)
    open(os.path.join(d, "fuzz-%02d.hfs" % i), "wb").write(b)
PY

# Build natively (the program and the libhfs it uses are portable C), and
# check the program's own warnings separately from libhfs's.
docker run --rm -v "$PWD":/src:ro -v "$VOL":/work:ro -v "$t":/t apple-linux-build bash -ec '
  lib=/work/hfsutils-3.2.6
  [ -d $lib/libhfs ] || { echo "run scripts/build.sh once: no hfsutils in the build volume" >&2; exit 1; }
  gcc -fsyntax-only -Wall -Wextra -I$lib/libhfs /src/macbox/romimport/macrom-import.c
  bash /src/macbox/romimport/build.sh $lib /t/bin/macrom-import gcc
  printf "#include <stdio.h>\n#include \"rom_note.h\"\nint main(int c, char **v) { (void)c; puts(rom_note_text(v[1])); return 0; }\n" > /tmp/n.c
  gcc -Wall -Wextra -static -I/src/desktop/src -o /t/bin/rom-note /tmp/n.c'

docker run --rm -i -v "$PWD/rootfs/etc/init.d/S04macrom:/S04:ro" -v "$t":/t alpine sh -s <<'SH'
set -u
# Owners on the host's bind mount are not real (Docker Desktop shows the
# host user for every file): roots and homes live in the container.
mkdir -p /w
fails=0
check() { if eval "$2"; then echo "PASS: $1"; else echo "FAIL: $1"; fails=$((fails + 1)); fi; }
M=/t/bin/macrom-import
I=/t/in
# check
for k in a b c; do
    $M check $I/rom-$k > /t/out.txt; rc=$?
    check "check class $k usable" '[ $rc = 0 ] && grep -q "class $(echo $k | tr abc ABC)" /t/out.txt'
done
$M check $I/rom-d > /t/out.txt; rc=$?
check "check class D refused" '[ $rc = 2 ] && grep -q "II, IIx, IIcx or SE/30" /t/out.txt && grep -q "work without it" /t/out.txt'
$M check $I/rom-se > /t/out.txt; rc=$?
check "check SE ROM refused" '[ $rc = 2 ] && grep -q "not a 32-bit-clean ROM" /t/out.txt'
for k in damaged short big; do
    $M check $I/rom-$k > /t/out.txt; rc=$?
    check "check $k is not a ROM" '[ $rc = 2 ] && grep -q "not a complete copy" /t/out.txt'
done

# hfs
fresh() { rm -rf /w/r; mkdir -p /w/r/etc/macbox /w/r/run/copland; }
st() { sed -n "s/^$1=//p" /w/r/run/copland/rom; }
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-a.hfs > /t/out.txt; rc=$?
check "hfs class A installed" '[ $rc = 0 ] && cmp -s /w/r/etc/macbox/ROM $I/rom-a && [ "$(st state)" = installed ] && [ "$(st class)" = A ]'
check "installed root 0444, one link" '[ "$(stat -c %u:%g:%a:%h /w/r/etc/macbox/ROM)" = 0:0:444:1 ] && [ ! -e /w/r/etc/macbox/ROM.new ]'
check "source named" 'grep -q "\"Mac ROM\" on the Mac startup volume" /t/out.txt'
$M --dest /w/r/etc/macbox/ROM hfs $I/vol-c.hfs > /t/out.txt; rc=$?
check "an installed ROM is kept" '[ $rc = 4 ] && cmp -s /w/r/etc/macbox/ROM $I/rom-a'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-c.hfs > /t/out.txt; rc=$?
check "hfs Copland folder, class C" '[ $rc = 0 ] && cmp -s /w/r/etc/macbox/ROM $I/rom-c && [ "$(st class)" = C ] && grep -q "may not start" /t/out.txt'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-d.hfs > /t/out.txt; rc=$?
check "hfs desktop folder, class D refused" '[ $rc = 2 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = unusable ]'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-damaged.hfs > /t/out.txt; rc=$?
check "hfs damaged ROM refused" '[ $rc = 2 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = damaged ]'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-big.hfs > /t/out.txt; rc=$?
check "hfs 2 MB file refused" '[ $rc = 2 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ "$(st size)" = 1048577 ]'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/vol-none.hfs > /t/out.txt; rc=$?
check "hfs nothing there" '[ $rc = 1 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ ! -e /w/r/run/copland/rom ]'
fresh; $M --dest /w/r/etc/macbox/ROM hfs $I/vol-dir.hfs > /t/out.txt; rc=$?
check "hfs a folder named Mac ROM is ignored" '[ $rc = 1 ] && [ ! -e /w/r/etc/macbox/ROM ]'
fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $I/garbage.hfs > /t/out.txt 2>&1; rc=$?
check "hfs random bytes: error, nothing installed" '[ $rc = 3 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = error ]'
ok=1 n0=0 n1=0 n2=0 n3=0
for f in $I/fuzz-*.hfs; do
    fresh; $M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom hfs $f > /t/out.txt 2>&1; rc=$?
    case $rc in 0) n0=$((n0+1)); cmp -s /w/r/etc/macbox/ROM $I/rom-a || ok=0;; 1) n1=$((n1+1));; 2) n2=$((n2+1));; 3) n3=$((n3+1));; *) ok=0;; esac
    [ $rc = 0 ] || [ ! -e /w/r/etc/macbox/ROM ] || ok=0
done
echo "fuzz: $n0 installed the intact ROM, $n1 found nothing, $n2 refused, $n3 unreadable"
check "40 damaged volumes: only the intact ROM is ever installed" '[ $ok = 1 ]'
# The volume reader runs as nobody
fresh
cp $I/vol-a.hfs /w/root-only.hfs && chmod 0600 /w/root-only.hfs
$M --dest /w/r/etc/macbox/ROM hfs /w/root-only.hfs > /t/out.txt 2>&1; rc=$?
check "root opens the volume for the unprivileged reader" '[ $rc = 0 ]'

# home
mkhome() { rm -rf /w/home; mkdir -p /w/home/mac/Mac; chown -R 501:20 /w/home/mac; chmod 0700 /w/home/mac /w/home/mac/Mac; }
fresh; mkhome; cp $I/rom-b "/w/home/mac/Mac/Mac ROM"; chown 501:20 "/w/home/mac/Mac/Mac ROM"; chmod 0600 "/w/home/mac/Mac/Mac ROM"
$M --dest /w/r/etc/macbox/ROM --status /w/r/run/copland/rom home 501 20 /w/home/mac > /t/out.txt; rc=$?
check "home class B, read as the user" '[ $rc = 0 ] && cmp -s /w/r/etc/macbox/ROM $I/rom-b && [ "$(st class)" = B ]'
fresh; mkhome; cp $I/rom-a /w/secret; chmod 0600 /w/secret; ln -s /w/secret "/w/home/mac/Mac/Mac ROM"
$M --dest /w/r/etc/macbox/ROM home 501 20 /w/home/mac > /t/out.txt 2>&1; rc=$?
check "home symbolic link refused" '[ $rc = 3 ] && [ ! -e /w/r/etc/macbox/ROM ]'
fresh; mkhome; rmdir /w/home/mac/Mac; mkdir /w/elsewhere; cp $I/rom-a "/w/elsewhere/Mac ROM"; ln -s /w/elsewhere /w/home/mac/Mac
$M --dest /w/r/etc/macbox/ROM home 501 20 /w/home/mac > /t/out.txt 2>&1; rc=$?
check "home linked Mac folder refused" '[ $rc = 3 ] && [ ! -e /w/r/etc/macbox/ROM ]'
fresh; mkhome; cp $I/rom-a "/w/home/mac/Mac/Mac ROM"; chmod 0644 "/w/home/mac/Mac/Mac ROM"
$M --dest /w/r/etc/macbox/ROM home 501 20 /w/home/mac > /t/out.txt 2>&1; rc=$?
check "home file of another owner refused" '[ $rc = 3 ] && [ ! -e /w/r/etc/macbox/ROM ]'
fresh; mkhome; cp $I/rom-a /w/r/rootonly; chmod 0600 /w/r/rootonly; ln /w/r/rootonly "/w/home/mac/Mac/Mac ROM"
$M --dest /w/r/etc/macbox/ROM home 501 20 /w/home/mac > /t/out.txt 2>&1; rc=$?
check "home: root's file is out of the user's reach" '[ $rc = 3 ] && [ ! -e /w/r/etc/macbox/ROM ]'
$M --dest /w/r/etc/macbox/ROM home 0 0 /w/home/mac > /dev/null 2>&1; rc=$?
check "home as root refused" '[ $rc = 3 ]'

# S04macrom, the whole first boot
mkroot() { # bootvol-image
    rm -rf /w/r /w/home; mkdir -p /w/r/etc/macbox /w/r/run/copland /w/r/dev /w/r/home/mac/Mac
    printf 'root:x:0:0::/root:/bin/sh\nmac:x:501:20:Mac User:/home/mac:/bin/sh\n' > /w/r/etc/passwd
    printf 'root:x:0:\nstaff:x:20:\nadmin:x:80:mac\n' > /w/r/etc/group
    echo mac > /w/r/etc/autologin
    chown -R 501:20 /w/r/home/mac
    if [ -n "$1" ]; then cp "$1" /w/r/dev/sda3; echo /dev/sda3 > /w/r/etc/macbox/bootvol; fi
}
s04() { COPLAND_TEST_ROOT=/w/r MACROM_IMPORT=$M sh /S04 > /t/s04.txt 2>&1; }
mkroot $I/vol-a.hfs; s04
check "S04: ROM from the startup volume" 'cmp -s /w/r/etc/macbox/ROM $I/rom-a && [ "$(st state)" = installed ] && grep -q "  Mac ROM: installed" /t/s04.txt'
s04
check "S04: nothing to do the next time" '[ ! -s /t/s04.txt ] && cmp -s /w/r/etc/macbox/ROM $I/rom-a'
mkroot $I/vol-none.hfs; cp $I/rom-c "/w/r/home/mac/Mac/Mac ROM"; chown 501:20 "/w/r/home/mac/Mac/Mac ROM"; s04
check "S04: ROM from ~/Mac of the admin" 'cmp -s /w/r/etc/macbox/ROM $I/rom-c'
mkroot $I/vol-none.hfs; cp $I/rom-c "/w/r/home/mac/Mac/Mac ROM"; chown 501:20 "/w/r/home/mac/Mac/Mac ROM"
printf 'root:x:0:\nstaff:x:20:\nadmin:x:80:\n' > /w/r/etc/group; s04
check "S04: not from ~/Mac of a standard user" '[ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = absent ]'
mkroot $I/vol-d.hfs; cp $I/rom-a "/w/r/home/mac/Mac/Mac ROM"; chown 501:20 "/w/r/home/mac/Mac/Mac ROM"; s04
check "S04: class D on the volume, class A in ~/Mac" 'cmp -s /w/r/etc/macbox/ROM $I/rom-a'
mkroot $I/vol-d.hfs; s04
check "S04: class D alone gives the desktop only" '[ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = unusable ] && grep -q "work without it" /t/s04.txt && ! grep -q "none found" /t/s04.txt'
mkroot ""; s04
check "S04: no volume, no file: absent and how to get one" '[ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = absent ] && grep -q "Save ROM" /t/s04.txt'
mkroot $I/vol-a.hfs; : > /w/r/run/cmdline-untrusted; s04
check "S04: untrusted command line: not looked for" '[ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = untrusted ]'
mkroot $I/garbage.hfs; s04; rc=$?
check "S04: unreadable volume: the boot goes on" '[ $rc = 0 ] && [ ! -e /w/r/etc/macbox/ROM ] && [ "$(st state)" = error ]'

# the desktop's note
N=/t/bin/rom-note
check "note: absent" '$N "state=absent" | grep -q "Save ROM"'
check "note: no status" '$N "" | grep -q "Save ROM"'
check "note: unusable" '$N "state=unusable
class=D" | grep -q "IIcx or SE/30"'
check "note: damaged" '$N "state=damaged" | grep -q "not a complete copy"'
check "note: untrusted" '$N "state=untrusted" | grep -q "boot-cmdline accept"'
check "note: error" '$N "state=error" | grep -q "could not read"'
echo "$fails failure(s)"
[ $fails = 0 ]
SH
