#!/bin/sh
# Host test of rootfs/usr/sbin/macbox-crash-cause (docs/crash-handling.md
# "Crash messages"): make -C macbox/basilisk host-test, or
#   sh macbox/test_crash_cause.sh [SCRIPT]
set -u
here=$(cd "$(dirname "$0")" && pwd)
cause=${1:-$here/../rootfs/usr/sbin/macbox-crash-cause}
tmp=$(mktemp -d "${TMPDIR:-/tmp}/crashcause.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0 n=0
# check NAME EXPECTED STATUS [LOG-LINES [PID]]
check() {
    name=$1 want=$2 st=$3
    printf '%s\n' "${4:-}" > "$tmp/log"
    got=$(sh "$cause" "$st" "$tmp/log" "${5:-}")
    n=$((n + 1))
    if [ "$got" != "$want" ]; then
        echo "FAIL $name: got '$got', want '$want'"
        fail=$((fail + 1))
    fi
}

check syserr16 "system error 16 (floating point error) at 00826204" 82 \
"macbox: system error 16 at 00826204 in Speedometer
macbox: crash: kind=syserr id=16 pc=00826204 app=Speedometer
macbox: startup application Speedometer unexpectedly quit after system error 16; ending the Mac (exit 82)"
check syserr-last "system error 28 (stack ran into heap) at 00012340" 82 \
"macbox: crash: kind=syserr id=25 pc=00000100 app=A
macbox: crash: kind=syserr id=28 pc=00012340 app=B"
check syserr-unknown "system error 777 at 0001a000" 82 "macbox: crash: kind=syserr id=777 pc=0001a000 app="
check syserr-noline "a Mac OS system error" 82 ""
check syserr-forged "a Mac OS system error" 82 \
"macbox: crash: kind=syserr id=16 pc=00826204 app=Look; rm -rf /
macbox: crash: kind=syserr id=1(x) pc=00826204"
check syserr-badpc "system error 1 (bus error)" 82 "macbox: crash: kind=syserr id=1 pc=zz"
check segv-mac "segmentation fault (SIGSEGV) in Mac code at 0001a2b4, address 00000000" 3 \
"macbox: crash: kind=signal sig=SEGV pc=0001a2b4 addr=00000000 in=mac"
check bus-host "bus error (SIGBUS) in macbox itself at 80012345, address 50000000" 3 \
"macbox: crash: kind=signal sig=BUS pc=80012345 addr=50000000 in=host"
check segv-sent "segmentation fault (SIGSEGV) sent by another process" 3 \
"macbox: crash: kind=signal sig=SEGV pc=0001a2b4 addr=00000000 in=mac sent=1"
check segv-noline "segmentation fault or bus error (SIGSEGV or SIGBUS)" 3 "macbox: SIGSEGV somewhere"
check exc-illegal "illegal instruction (Mac exception vector 4) that Mac OS could not take at 00012000, instruction 4afc" 7 \
"macbox: crash: kind=exception vector=4 opcode=4afc pc=00012000"
check exc-fline "line 1111 (F-line) instruction (Mac exception vector 11) that Mac OS could not take at 00012000, instruction f200" 7 \
"macbox: crash: kind=exception vector=11 opcode=f200 pc=00012000"
check exc-fpu "FPU operand error (Mac exception vector 52) that Mac OS could not take at 00012000, instruction f200" 7 \
"macbox: crash: kind=exception vector=52 opcode=f200 pc=00012000"
check exc-mmu "MMU access level violation (Mac exception vector 58) that Mac OS could not take at 00012000, instruction f000" 7 \
"macbox: crash: kind=exception vector=58 opcode=f000 pc=00012000"
check exc-trap "TRAP #15 (Mac exception vector 47) that Mac OS could not take at 00012000, instruction 4e4f" 7 \
"macbox: crash: kind=exception vector=47 opcode=4e4f pc=00012000"
check fpe "floating point exception (SIGFPE) at 00012000, address 00012004" 7 \
"macbox: crash: kind=signal sig=FPE pc=00012000 addr=00012004"
check exc-noline "a Mac exception that Mac OS could not take" 7 ""
check abrt "abort (SIGABRT) at 80001000" 4 "macbox: crash: kind=signal sig=ABRT pc=80001000"
check trap "trace/breakpoint trap (SIGTRAP) at 80001000" 6 "macbox: crash: kind=signal sig=TRAP pc=80001000"
check break "a MACBOX_BREAK breakpoint was reached (debugging)" 5 ""
check fatal "a fatal emulator error" 8 "macbox: crash: kind=fatal"
check refused "the sandbox refused to start the Mac" 9 ""
check startup "the Mac could not start (preferences, ROM, memory or devices)" 1 ""
check forced "a restart forced by the user" 81 ""
check kill "killed (SIGKILL)" 137 "" 1234
printf '%s\n' "[  812.5] Out of memory: Killed process 1234 (macbox) total-vm:40000kB" > "$tmp/kmsg"
MACBOX_CRASH_KMSG=$tmp/kmsg; export MACBOX_CRASH_KMSG
check oom "out of memory: Linux's OOM killer ended it (SIGKILL)" 137 "" 1234
check oom-other-pid "killed (SIGKILL)" 137 "" 123
check oom-nopid "killed (SIGKILL)" 137 ""
printf '%s\n' "oom-kill:constraint=CONSTRAINT_NONE,nodemask=(null),task=macbox,pid=77,uid=1000" > "$tmp/kmsg"
check oom-line2 "out of memory: Linux's OOM killer ended it (SIGKILL)" 137 "" 77
unset MACBOX_CRASH_KMSG
check sigsys "stopped by the sandbox: a refused system call (SIGSYS, seccomp)" 159 ""
check sigsegv-raw "segmentation fault (SIGSEGV)" 139 ""
check sigbus-raw "bus error (SIGBUS)" 135 ""
check sigill "illegal instruction (SIGILL)" 132 ""
check sigfpe "floating point exception (SIGFPE)" 136 ""
check sigabrt "abort (SIGABRT)" 134 ""
check sigterm "stopped (SIGTERM)" 143 ""
check other "macbox exited with status 42" 42 ""
# a crash line of another kind does not leak into a status
check kind-mismatch "a Mac OS system error" 82 "macbox: crash: kind=signal sig=SEGV pc=0001a2b4 addr=00000000 in=mac"
# normal ends: nothing, status 1
for st in 0 80; do
    n=$((n + 1))
    out=$(sh "$cause" $st "$tmp/log"); rc=$?
    [ -z "$out" ] && [ $rc = 1 ] || { echo "FAIL normal $st: '$out' rc $rc"; fail=$((fail + 1)); }
done
n=$((n + 1))
sh "$cause" x 2>/dev/null; [ $? = 2 ] || { echo "FAIL usage"; fail=$((fail + 1)); }
echo "macbox-crash-cause: $((n - fail))/$n passed"
[ $fail = 0 ]
