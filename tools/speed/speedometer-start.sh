#!/bin/sh
# Start Speedometer 4.02 from the open "Speedometer 4.02" folder window on
# the Quadra (as speedometer-cpu.sh expects it) and make one warm-up CPU
# run, leaving "The tests are done!" showing.
#
#   speedometer-start.sh SOCK
#
# Positions are for desk at 640x480 with the folder window where the
# Finder opens it; APPX,APPY is the application's icon in it (default
# 200,118). The Performance Rating dialog keeps the ticks of the
# last session: the run reads them (score-read.py --ticks) and leaves
# CPU alone ticked.
set -eu
here=$(cd "$(dirname "$0")" && pwd)
sock=$1
r() { python3 "$here/rfb.py" "$sock" "$@"; }
r dclick ${APPX:-200} ${APPY:-118} wait 75            # the application: the Mac boots
r click 320 200 wait 8              # splash
r click 375 290 wait 10             # registration: Not Yet
r key cmd-r wait 3                  # Performance Rating dialog
# Speedometer remembers its ticks: read them, click only the wrong ones
shot=$(mktemp -t speedo.XXXXXX)
for try in 1 2 3; do
	r move 450 400 wait 0.5 shot "$shot"
	on=" $(python3 "$here/score-read.py" --ticks "$shot") "
	[ "$on" = " cpu " ] && break
	case $on in *" cpu "*) ;; *) r click 290 146 wait 0.7;; esac
	case $on in *" graphics "*) r click 290 167 wait 0.7;; esac
	case $on in *" disk "*) r click 290 188 wait 0.7;; esac
	case $on in *" math "*) r click 290 209 wait 0.7;; esac
done
# after the third try's clicks, read what they left
[ "$on" = " cpu " ] || { r move 450 400 wait 0.5 shot "$shot"; on=" $(python3 "$here/score-read.py" --ticks "$shot") "; }
rm -f "$shot"
[ "$on" = " cpu " ] || { echo "speedometer-start: ticks are$on, not cpu alone" >&2; exit 1; }
r key return wait 45 move 600 400
r shot "${2:-/dev/null}"
