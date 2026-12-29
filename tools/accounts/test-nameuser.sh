#!/bin/sh
# Host test of rootfs/usr/sbin/nameuser on a copy of the shipped account
# files (docs/accounts.md, "First password, and doas"); no root, and no
# password is set. Run by "make -C desktop test".
# SPDX-License-Identifier: GPL-2.0-or-later
set -u
src=$(cd "$(dirname "$0")/../.." && pwd)/rootfs
t=$(mktemp -d "${TMPDIR:-/tmp}/nameuser.XXXXXX")
trap 'rm -rf "$t"' EXIT
n=0 bad=0
check() { n=$((n + 1)); eval "$2" || { echo "nameuser: FAILED: $1"; bad=$((bad + 1)); }; }
fresh() {
    rm -rf "$t/r"; mkdir -p "$t/r/etc" "$t/r/home/mac/Mac" "$t/r/usr/share/copland" "$t/r/var/lib/macbox/main/mac"
    for f in passwd shadow group autologin; do cp "$src/etc/$f" "$t/r/etc/"; done
    chmod 600 "$t/r/etc/shadow"
    echo 'quadra-remote:x:781:mac' >> "$t/r/etc/group"
    echo 'other:x:900:macx,mac,amac' >> "$t/r/etc/group"
    cp "$src/usr/share/copland/no-password.sh" "$t/r/usr/share/copland/"
    cp -R "$t/r" "$t/before.$$" 2>/dev/null; rm -rf "$t/same"; mv "$t/before.$$" "$t/same"
}
run() { COPLAND_ROOT="$t/r" sh "$src/usr/sbin/nameuser" "$@" 2>/dev/null; rc=$?; }
e=$t/r/etc
fresh; run mac clarus
check "status" '[ $rc = 0 ]'
check "passwd" 'grep -qx "clarus:x:501:20:clarus:/home/clarus:/bin/sh" $e/passwd && ! grep -q "^mac:" $e/passwd'
check "the other accounts" '[ "$(grep -v "^clarus:" $e/passwd)" = "$(grep -v "^mac:" $src/etc/passwd)" ]'
check "shadow, still without a password" 'grep -q "^clarus::20000:" $e/shadow && ! grep -q "^mac:" $e/shadow'
check "shadow mode" '[ "$(ls -l $e/shadow | cut -c1-10)" = "-rw-------" ]'
check "admin and other groups" 'grep -qx "admin:x:80:clarus" $e/group && grep -qx "quadra-remote:x:781:clarus" $e/group && grep -qx "other:x:900:macx,clarus,amac" $e/group && grep -qx "staff:x:20:" $e/group'
check "autologin" '[ "$(cat $e/autologin)" = clarus ]'
check "home and Mac state" '[ -d $t/r/home/clarus/Mac ] && [ ! -e $t/r/home/mac ] && [ -d $t/r/var/lib/macbox/main/clarus ]'
check "no files left over" '[ -z "$(ls -A $e | grep nameuser; ls -A $e | grep before)" ]'
refuse() { # WHAT STATUS ARGS...: refused, and nothing changed
    what=$1 want=$2; shift 2; run "$@"
    check "$what: status $rc, expected $want" '[ $rc = $want ]'
    check "$what: nothing changed" 'diff -r $t/same $t/r > /dev/null'
}
fresh; refuse "root" 3 mac root
refuse "a group's name" 3 mac staff
refuse "a bad name" 1 mac 'a:b'
refuse "a path" 1 mac ../x
refuse "upper case" 1 mac Clarus
refuse "a leading digit" 1 mac 1st
refuse "no name" 1 mac
refuse "renaming root" 1 root clarus
refuse "an account that is not there" 1 bob clarus
mkdir "$t/r/home/clarus" "$t/same/home/clarus"
refuse "a home folder that exists" 3 mac clarus
fresh; for r in r same; do sed 's/^mac::/mac:$5$x$y:/' "$src/etc/shadow" > "$t/$r/etc/shadow"; done
refuse "an account with a password" 1 mac clarus
echo "nameuser: $n checks, $bad failed"
[ $bad = 0 ]
