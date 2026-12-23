# Sourced by root's scripts (S49desktop, autologin, copland-overnight):
# no_password USER [SHADOW] is true unless SHADOW (default /etc/shadow) has
# an entry for USER whose password field is not empty. An unreadable file
# or no entry counts as no password, so that an error never lets anything
# run as a user before the first password (docs/accounts.md, "First
# password, and doas"). The same rule as desk's (desktop/src/
# first_password.h, shadow_no_password) and stricter than BusyBox login,
# which falls back to /etc/passwd. Test: tools/accounts/test-no-password.sh.
# SPDX-License-Identifier: GPL-2.0-or-later
no_password() {
    awk -F: -v u="$1" '!f && u != "" && $1 == u { f = 1; p = ($2 != "") }
        END { exit (f && p) ? 3 : 0 }' "${2:-/etc/shadow}" 2>/dev/null
    [ $? != 3 ]
}
