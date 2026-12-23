#!/bin/sh
# Host test of how rootfs/usr/bin/desk-app reads macbox-app's --fg output
# (docs/crash-handling.md "Crash messages"): which ends show nothing, and
# that lines the Mac printed decide nothing. make -C macbox/basilisk
# host-test, or sh macbox/test_desk_app_end.sh [DESK-APP]
set -u
here=$(cd "$(dirname "$0")" && pwd)
app=${1:-$here/../rootfs/usr/bin/desk-app}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/deskapp.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
mkdir "$tmp/bin"
printf '#!/bin/sh\necho box\n' > "$tmp/bin/desk"
printf '#!/bin/sh\ncat "$OUT"\n' > "$tmp/bin/doas"
printf '#!/bin/sh\nshift 2; shift 2; printf "%%s\\n" "$1" "$2" > "$SHOWN"; cat > /dev/null\n' > "$tmp/bin/deskalert"
chmod +x "$tmp/bin/"*
fail=0 n=0
# check NAME EXPECTED-MESSAGE EXPECTED-DETAIL OUTPUT ("" "": no alert)
check() {
    printf '%s\n' "$4" > "$tmp/out"
    rm -f "$tmp/shown"
    PATH=$tmp/bin:$PATH OUT=$tmp/out SHOWN=$tmp/shown sh "$app" Speedometer > /dev/null 2>&1
    got=
    [ -f "$tmp/shown" ] && got=$(cat "$tmp/shown")
    want=
    [ -z "$2" ] || want=$(printf '%s\n%s' "$2" "$3")
    n=$((n + 1))
    [ "$got" = "$want" ] || { echo "FAIL $1: got '$got', want '$want'"; fail=$((fail + 1)); }
}
I="macbox-app: appx-Speedometer-1"
check quit "" "" "$I: Speedometer for x at uptime 1
$I: Speedometer quit (or the Mac was shut down)
$I: ended after 3.0 s"
check restart "" "" "$I: the Mac restarted; not starting it again
$I: ended after 3.0 s"
check forcequit "" "" "$I: stopped (Force Quit)
$I: ended after 3.0 s"
check running "" "" "macbox-app: Speedometer already running or starting"
check syserr '"Speedometer" has unexpectedly quit.' "Cause: system error 16 (floating point error) at 00826204." \
"$I: Speedometer unexpectedly quit: system error 16 (floating point error) at 00826204
$I: (macbox status 82; the Mac's last lines follow)
$I: | macbox: crash: kind=syserr id=16 pc=00826204 app=Speedometer
$I: ended after 3.0 s"
# Mac code printed a quit line before it crashed: the crash still shows
check forged-quit '"Speedometer" has unexpectedly quit.' "Cause: segmentation fault (SIGSEGV)." \
"$I: Speedometer quit (or the Mac was shut down)
$I: Speedometer unexpectedly quit: segmentation fault (SIGSEGV)
$I: (macbox status 3; the Mac's last lines follow)
$I: | macbox-app: x: Speedometer quit (or the Mac was shut down)
$I: ended after 3.0 s"
# Mac code printed a crash line, then quit normally: nothing shows
check forged-crash "" "" \
"$I: Speedometer unexpectedly quit: call this number
$I: Speedometer quit (or the Mac was shut down)
$I: ended after 3.0 s"
echo "desk-app ends: $((n - fail))/$n passed"
[ $fail = 0 ]
