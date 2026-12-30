# Memory admission for MacBoxes on small machines (docs/low-ram.md).
# Sourced by root's scripts: macbox-app, macbox-local, macbox-start and
# copland-overnight. They all use the same rule, so the overnight harness
# skips a launch exactly when the launcher would refuse it.
#
# S05machine writes the tier for this machine to /run/copland/macbox.env,
# which is read here with awk and never sourced:
#   COPLAND_MACS_MAX      Macs at once (empty: no limit)
#   COPLAND_MEM_RESERVE   KB of MemAvailable that must stay free after a
#                         new Mac has taken what it needs (empty: 0)
# A Mac needs, in KB of MemAvailable (mac_need_kb):
#   cold   RAM + MAC_FIXED_KB: a boot touches nearly all of its RAM
#   clone  RAM / 2 + MAC_FIXED_KB: a restore maps the snapshot's RAM
#          MAP_PRIVATE, and only the pages it writes become its own
#          (a 2 MB SimpleText clone in QEMU at 16 MB MemTotal: about 1.1 MB
#          of anonymous memory, docs/low-ram.md)
# MAC_FIXED_KB is macbox itself: its threads, heap, page tables and
# sandbox helpers, and the window desk keeps for it (640x480 at 8 bpp:
# 300 KB). The caller adds what a larger screen costs.
# SPDX-License-Identifier: GPL-2.0-or-later
MAC_FIXED_KB=1536
mem_env() { awk -F= -v k="$1" '$1 == k { print $2; exit }' /run/copland/macbox.env 2>/dev/null; }
mem_info() { awk -v k="$1:" '$1 == k { print $2; exit }' /proc/meminfo 2>/dev/null; }
# The running Macs: every process named macbox that runs /usr/bin/macbox
# (the Bluebox, app Macs, private Macs and their hidden boots; the
# rule of macbox-pid, without a fork per process, which costs seconds on
# a 68030: pidof, the shell's read and test -ef are all in BusyBox)
macs_running() {
    n=0
    for p in $(pidof macbox 2>/dev/null); do
        c=; read -r c < "/proc/$p/comm" 2>/dev/null
        [ "$c" = macbox ] && [ "/proc/$p/exe" -ef /usr/bin/macbox ] && n=$((n + 1))
    done
    echo $n
}
# KB of MemAvailable a new Mac of MB megabytes takes; KIND cold or clone
mac_need_kb() {
    case $2 in
        clone) echo $(( $1 * 512 + MAC_FIXED_KB ));;
        *) echo $(( $1 * 1024 + MAC_FIXED_KB ));;
    esac
}
# What may still be given to Macs, in KB: MemAvailable, plus half of the
# free swap (S07swap's file, docs/low-ram.md): pages that move to swap
# cost time, so only half of it counts, and never more than half of
# MemAvailable, so a Mac stays mostly in RAM (a 12 MB Duo with 2 MB
# free is not let in on its swap alone)
mem_usable_kb() {
    a=$(mem_info MemAvailable); s=$(mem_info SwapFree)
    case $a in ''|*[!0-9]*) a=;; esac
    case $s in ''|*[!0-9]*) s=0;; esac
    s=$(( s / 2 )); [ "$s" -le $(( a / 2 )) ] 2>/dev/null || s=$(( ${a:-0} / 2 ))
    [ -z "$a" ] || echo $(( a + s ))
}
# mac_admit MB KIND [EXTRA_KB]: true if a new Mac fits now; else false,
# with the reason on stdout ("too many" or "memory: ..."). EXTRA_KB: what
# this Mac costs beyond MAC_FIXED_KB (a large screen).
mac_admit() {
    max=$(mem_env COPLAND_MACS_MAX)
    case $max in ''|*[!0-9]*|0) max=;; esac
    if [ -n "$max" ] && [ "$(macs_running)" -ge "$max" ]; then
        echo "too many"
        return 1
    fi
    reserve=$(mem_env COPLAND_MEM_RESERVE)
    case $reserve in ''|*[!0-9]*) reserve=0;; esac
    need=$(( $(mac_need_kb "$1" "$2") + ${3:-0} ))
    usable=$(mem_usable_kb)
    [ -n "$usable" ] || return 0
    if [ "$usable" -lt $((need + reserve)) ]; then
        echo "memory: ${usable} KB available, $need KB needed and $reserve KB kept for the desktop"
        return 1
    fi
    return 0
}
# The text for "too many": the limit in words
macs_max_words() {
    case $(mem_env COPLAND_MACS_MAX) in
        1) echo "one Mac";; 2) echo "two Macs";; 3) echo "three Macs";; *) echo "$(mem_env COPLAND_MACS_MAX) Macs";;
    esac
}
# Make the calling (sub)shell, and so the macbox it execs, the out-of-memory
# killer's first choice: a Mac that is ended reports "out of memory" and
# can be started again; desk, the Finder and SSH keep running (S49desktop
# and S50remote lower theirs). VALUE 0 to 1000.
mac_oom_first() { echo "${1:-1000}" > /proc/self/oom_score_adj 2>/dev/null || :; }

# The Finder's indexer (deskindex) of user UID, stopped while a Mac starts
# on a machine with COPLAND_INDEX_PAUSE=1, so the two do not compete for
# the CPU, the disk and the page cache. index_pause prints the pids it
# stopped; index_resume_after UID LOG MARK PIDS continues them in the
# background once LOG shows, after the line containing MARK (this
# launch's first line: the log may still hold the last launch's lines),
# that the Mac is idle or has ended, at the latest after 900 s. Only
# processes named deskindex that belong to UID are stopped or continued.
# The wait forks nothing while it waits, as a fork and exec costs 100-120
# ms on a 68030: the shell's read follows the log on fd 5 as it grows, and
# pauses 2 s at a time with a read with a timeout (BusyBox ash's read -t)
# on fd 6, a FIFO nobody writes (sleep if that does not work).
index_pause() { # UID
    [ "$(mem_env COPLAND_INDEX_PAUSE)" = 1 ] || return 0
    # (pidof: no fork per process, which costs seconds on a 68030)
    for p in $(pidof deskindex 2>/dev/null); do
        [ "$(stat -c %u "/proc/$p" 2>/dev/null)" = "$1" ] || continue
        kill -STOP "$p" 2>/dev/null && printf '%s ' "$p"
    done
}
index_resume() { # UID PIDS: continue them if they are still the user's indexer
    u=$1; shift
    for p in "$@"; do
        [ "$(cat "/proc/$p/comm" 2>/dev/null)" = deskindex ] &&
            [ "$(stat -c %u "/proc/$p" 2>/dev/null)" = "$u" ] && kill -CONT "$p" 2>/dev/null
    done
    :
}
index_resume_after() { # UID LOG MARK PIDS
    [ -n "${4:-}" ] || return 0
    (
        u=$1 log=$2 mark=$3; shift 3
        trap 'index_resume "$u" "$@"' EXIT
        trap 'exit 0' HUP INT TERM
        fifo=/run/copland/.index-nap.$$.$u nap=
        if mkfifo -m 600 "$fifo" 2>/dev/null; then
            { command exec 6<> "$fifo"; } 2>/dev/null && nap=1
            rm -f "$fifo"
        fi
        read -r t _ < /proc/uptime; end=$(( ${t%.*} + 900 ))
        seen= open= part=
        while :; do
            # Until this launch's first line is in it, the log may still be
            # the last launch's, about to be emptied by macbox-logcap: read
            # it again from its start each time
            if [ -z "$seen" ]; then
                open= part=
                [ -f "$log" ] && { command exec 5< "$log"; } 2>/dev/null && open=1
            fi
            while [ -n "$open" ]; do
                IFS= read -r l <&5 || { part=$part$l; break; }
                l=$part$l part=
                case $l in *"$mark"*) seen=1; continue;; esac
                [ -n "$seen" ] || continue
                case $l in
                *'restore: first idle'*|*'snapshot taken'*|*'ended after'*|*'could not start'*) exit 0;;
                *'idle '[0-9.]*' s after start'*)
                    n=${l#*idle }; n=${n%% s after start*}
                    case $n in ''|*[!0-9.]*) ;; *) exit 0;; esac;;
                esac
            done
            read -r t _ < /proc/uptime; [ "${t%.*}" -lt "$end" ] || exit 0
            if [ -n "$nap" ]; then
                read -r -t 2 _ <&6 2>/dev/null
                [ $? -gt 128 ] || { nap=; sleep 2; }
            else
                sleep 2
            fi
        done
    ) < /dev/null > /dev/null 2>&1 &
}
