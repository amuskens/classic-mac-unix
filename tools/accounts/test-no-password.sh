#!/bin/sh
# Host test of rootfs/usr/share/copland/no-password.sh, the rule S49desktop,
# autologin and copland-overnight use (docs/accounts.md, "First password,
# and doas"); the same cases as desk's shadow_no_password() in
# desktop/src/test_first_password.c. Run by "make -C desktop test".
# SPDX-License-Identifier: GPL-2.0-or-later
set -u
here=$(cd "$(dirname "$0")" && pwd)
. "$here/../../rootfs/usr/share/copland/no-password.sh"
t=$(mktemp -d "${TMPDIR:-/tmp}/nopass.XXXXXX")
trap 'rm -rf "$t"' EXIT
n=0 bad=0
case_() { # EXPECT(none|set) USER SHADOW-TEXT
    printf '%b' "$3" > "$t/shadow"
    if no_password "$2" "$t/shadow"; then got=none; else got=set; fi
    n=$((n + 1))
    [ "$got" = "$1" ] || { echo "no-password: '$2' in '$3': $got, expected $1"; bad=$((bad + 1)); }
}
case_ none mac 'root:!:1::::::\nmac::19000:0:99999:7:::\n'
case_ set mac 'mac:$5$salt$hash:19000:0:99999:7:::\n'
case_ set mac 'mac:!:19000::::::\n'
case_ none mac 'mac:'
case_ none mac 'mac:\n'
case_ none mac 'macintosh:$5$x$y:1::::::\nmac::1::::::\n'
case_ set macintosh 'mac::1::::::\nmacintosh:$5$x$y:1::::::\n'
case_ none mac 'root:!:1::::::\n'
case_ none mac ''
case_ none mac 'mac::1::::::\nmac:$5$x$y:1::::::\n'
case_ none '' 'mac:$5$x$y:1::::::\n'
# no file, or one that cannot be read
n=$((n + 1)); no_password mac "$t/missing" || { echo "no-password: a missing file counts as a password"; bad=$((bad + 1)); }
if [ "$(id -u)" != 0 ]; then
    printf 'mac:$5$x$y:1::::::\n' > "$t/shadow"; chmod 000 "$t/shadow"
    n=$((n + 1)); no_password mac "$t/shadow" || { echo "no-password: an unreadable file counts as a password"; bad=$((bad + 1)); }
fi
[ "$bad" = 0 ] || exit 1
echo "no-password: $n checks passed"
