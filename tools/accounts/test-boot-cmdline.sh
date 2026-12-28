#!/bin/bash
# Host test of "boot-cmdline check" (rootfs/usr/sbin/boot-cmdline) under
# BusyBox: which changes to Penguin's command line rcS still trusts
# (docs/accounts.md, "Boot volume"; docs/cards-runbook.md, section 5).
#   tools/accounts/test-boot-cmdline.sh
# SPDX-License-Identifier: GPL-2.0-or-later
set -euo pipefail
cd "$(dirname "$0")/../.."
docker run --rm -i -v "$PWD/rootfs/usr/sbin/boot-cmdline:/bc:ro" busybox:latest sh -s <<'SH'
set -u
fails=0
rec='root=PARTLABEL=Copland-0123456789abcdef rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 macbox desktop'
printf '%s\n' "$rec" > /want
# t NAME EXPECT(trusted|untrusted) RUNNING-LINE [WORDS]
t() {
    printf '%s\n' "$3" > /have
    out=$(sh /bc check /want /have); rc=$?
    if [ "$2" = trusted ]; then r=0; else r=1; fi
    if [ $rc = $r ] && { [ $# -lt 4 ] || [ "$out" = "$4" ]; }; then
        echo "PASS: $1"
    else
        echo "FAIL: $1 (rc $rc, words '$out')"; fails=$((fails + 1))
    fi
}
t "same line" trusted "$rec" ""
t "same line, other spacing" trusted "  $(echo "$rec" | sed 's/ /   /g')  " ""
t "card report" trusted "$rec nubus.populate_procfs=1 cardreport" "+nubus.populate_procfs=1 +cardreport"
t "card report in the middle" trusted "root=PARTLABEL=Copland-0123456789abcdef rootfstype=ext2 ro rootwait init=/init nubus.populate_procfs=1 console=tty0 console=ttyS0 cardreport macbox desktop"
t "pseudo-DMA off" trusted "$rec mac5380=-1,-1,-1,-1,-1,0" "+mac5380=-1,-1,-1,-1,-1,0"
t "macfb vidtest" trusted "$rec video=macfb:vidtest" "+video=macfb:vidtest"
t "serial speed 38400 for the bare console" trusted "$(echo "$rec" | sed 's/console=ttyS0 /console=ttyS0,38400 /')" "+console=ttyS0,38400 -console=ttyS0"
t "serial speed 9600 (getty runs at 38400)" untrusted "$rec console=ttyS0,9600"
t "serial speed 115200" untrusted "$(echo "$rec" | sed 's/console=ttyS0 /console=ttyS0,115200 /')"
t "serial speed 38400 added" trusted "$rec console=ttyS0,38400"
t "serial console taken away" trusted "$(echo "$rec" | sed 's/ console=ttyS0//')" "-console=ttyS0"
t "safe mode" trusted "$rec copland.safe" "+copland.safe"
t "greys" trusted "$rec copland.grays" "+copland.grays"
t "colours" trusted "$rec copland.colors" "+copland.colors"
t "greys with another value" untrusted "$rec copland.grays=1"
t "everything at once" trusted "$rec nubus.populate_procfs=1 cardreport mac5380=-1,-1,-1,-1,-1,0 video=macfb:vidtest copland.safe" \
    "+nubus.populate_procfs=1 +cardreport +mac5380=-1,-1,-1,-1,-1,0 +video=macfb:vidtest +copland.safe"
t "init= added" untrusted "$rec init=/bin/sh"
t "init= with the card report" untrusted "$rec nubus.populate_procfs=1 cardreport init=/bin/sh"
t "init= changed" untrusted "$(echo "$rec" | sed 's#init=/init#init=/bin/sh#')"
t "rdinit= added" untrusted "$rec rdinit=/bin/sh"
t "rootshell added" untrusted "$rec rootshell"
t "root= changed" untrusted "$(echo "$rec" | sed 's/PARTLABEL=Copland-0123456789abcdef/\/dev\/sda5/')"
t "ro taken away" untrusted "$(echo "$rec" | sed 's/ ro / /')"
t "lsm= added" untrusted "$rec lsm=capability"
t "MACBOX_ variable added" untrusted "$rec MACBOX_DEBUG=1"
t "other mac5380 values" untrusted "$rec mac5380=-1,-1,-1,7,-1,0"
t "other video= option" untrusted "$rec video=macfb:inverse"
t "console on another port" untrusted "$rec console=ttyS1,38400"
t "word order changed" untrusted "root=PARTLABEL=Copland-0123456789abcdef rootfstype=ext2 rootwait ro init=/init console=tty0 console=ttyS0 macbox desktop"
t "word repeated" untrusted "$rec macbox"
t "quoted word" untrusted "$rec \"cardreport\""
t "quote across words" untrusted "$rec x=\"cardreport copland.safe\""
t "glob character" untrusted "$rec *"
t "init arguments after --" untrusted "$rec -- single"
t "carriage return in a word" untrusted "$rec cardreport$(printf '\r')init=/bin/sh"
t "empty line (Penguin lost it)" untrusted ""
t "half a line" untrusted "root=PARTLABEL=Copland-0123456789abcdef rootfstype=ext2"
# A recorded line with diagnostic words: dropping them is fine.
printf '%s\n' "$rec nubus.populate_procfs=1 cardreport" > /want
t "recorded report words dropped" trusted "$rec" "-nubus.populate_procfs=1 -cardreport"
# A recorded line with a quote: only the same line is trusted.
printf '%s\n' "$rec x=\"a b\"" > /want
t "recorded quote, same line" trusted "$rec x=\"a b\"" ""
t "recorded quote, report added" untrusted "$rec x=\"a b\" cardreport"
# No /etc/boot-cmdline at all: never trusted by check (rcS does not call it)
rm /want
exec 2>/dev/null
t "missing recorded line" untrusted "$rec"
echo "$fails failure(s)"
[ $fails = 0 ]
SH
