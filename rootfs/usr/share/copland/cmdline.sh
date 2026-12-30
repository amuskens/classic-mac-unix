# Sourced by root's boot scripts (rcS, S05machine, S48volumes): the kernel
# command line, read once with the shell's own read, and cmdline_word WORD,
# which is true where "grep -qw WORD /proc/cmdline" is. Each grep is a
# program the shell has to start, about 0.4 s on a 16 MHz IIcx at boot
# (docs/cards-runbook.md, "Boot steps"); read and case start none.
#   copland_cmdline   the line as /proc/cmdline has it (COPLAND_CMDLINE_FILE:
#                     another file, for tests)
# SPDX-License-Identifier: GPL-2.0-or-later
copland_cmdline=
{ read -r copland_cmdline < "${COPLAND_CMDLINE_FILE:-/proc/cmdline}"; } 2>/dev/null
# grep -w: WORD with no letter, digit or underscore just before or after it
# (the spaces added at both ends stand for the start and the end of the line)
cmdline_word() {
    case " $copland_cmdline " in
        *[!A-Za-z0-9_]"$1"[!A-Za-z0-9_]*) return 0;;
    esac
    return 1
}
