"""The low-RAM tiers (docs/low-ram.md) in QEMU q800, with a disk root.

Boots the desktop at --ram MB (20: the IIcx's 16 MB of MemTotal; 16: the
16 MB SE/30's 12 MB; 12: the Duo's 8 MB), then launches the 2 MB SimpleText
app Mac (cold, with its snapshot), a second one from the snapshot, and a
third that must be refused, and records the memory at each step: meminfo,
swap, and RssAnon/RssFile/RssShmem/VmSwap of desk, its programs and each
macbox. It checks that the OOM killer ended nothing, that desk, the Finder
and the SSH server (started by the test, as desk-ssh would) kept their
pids, and that the out-of-memory scores are set.

QEMU's 68040 runs much faster than a IIcx: its times say nothing about a
real Mac. Run through tools/appmacs/run-low-ram-tier-test.sh.
"""
import argparse
import re
import time
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("base", help="the minimal SimpleText System disk (sda)")
parser.add_argument("root", help="ext2 root made by run-low-ram-tier-test.sh (sdb)")
parser.add_argument("--ram", type=int, default=20)
parser.add_argument("--out", default="out/low-ram")
parser.add_argument("--hold", type=int, default=60, help="seconds with two Macs running")
args = parser.parse_args()

PROCS = "desk deskfinder deskindex dropbear macbox macbox-ns macbox-init macbox-pty macprintd macpapd bluescsi-wifi"
# Each process by its name (comm): desk, the Finder and the indexer are one
# program, so pidof desk lists all three
MEM = ("for d in /proc/[0-9]*; do read -r c < $d/comm 2>/dev/null || continue; case \" " + PROCS + " \" in *\" $c \"*) ;; *) continue;; esac; "
       "awk -v n=$c/${d#/proc/} '/^(VmRSS|RssAnon|RssFile|RssShmem|VmSwap):/ { v[$1] = $2 } "
       "END { printf \"proc %-18s %5s rss %5s anon %5s file %5s shmem %5s swap\\n\", n, "
       "v[\"VmRSS:\"], v[\"RssAnon:\"], v[\"RssFile:\"], v[\"RssShmem:\"], v[\"VmSwap:\"] }' $d/status; "
       "echo oom $c/${d#/proc/} $(cat $d/oom_score_adj); done; "
       "grep -E '^(MemTotal|MemFree|MemAvailable|Buffers|Cached|AnonPages|Mapped|Shmem|Slab|KernelStack|PageTables|SwapTotal|SwapFree):' /proc/meminfo; "
       "grep -E '^(oom_kill|pswpin|pswpout|workingset_refault_file) ' /proc/vmstat; cat /proc/swaps")


def meminfo(text, key):
    m = re.search(rf"^{key}:\s+(\d+)", text, re.M)
    return int(m.group(1)) if m else -1


def vmstat(text, key):
    m = re.search(rf"^{key} (\d+)", text, re.M)
    return int(m.group(1)) if m else -1


d = Desk(args.out, [args.base, args.root], ram=args.ram, initrd=None, geometry="640x480x8",
         append="root=/dev/sdb ro init=/init desktop rootshell", test_password=False)
stages = {}


def stage(name):
    out = d.sh(MEM, 60)
    stages[name] = out
    d.note(f"== {name} (uptime {d.sh('cut -d. -f1 /proc/uptime').strip()} s)\n{out}")
    return out


def logname(out, default):
    m = re.search(r"log (/var/log/\S+\.log)", out)
    return m.group(1) if m else default


def pid(name):
    return d.sh(f"pidof {name}").strip()


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text() or "desk: desktop started" in d.log_text(), 300, 2), "no boot"
    d.serial().sendall(b"\n")
    time.sleep(2)
    sh = d.sh
    env = ""
    for _ in range(10):
        env = sh("cat /run/copland/macbox.env /run/copland/desk.env")
        if "COPLAND_MEM_TIER" in env:
            break
        time.sleep(10)
    d.note("== macbox.env, desk.env\n" + env)
    tier = re.search(r"COPLAND_MEM_TIER=(\w+)", env)
    tier = tier.group(1) if tier else "?"
    mmax = re.search(r"COPLAND_MACS_MAX=(\d*)", env)
    mmax = int(mmax.group(1)) if mmax and mmax.group(1) else 0
    # An SSH server as desk-ssh runs it (the image has no key for QEMU):
    # a child of desk's session would inherit desk's score; this one gets
    # it the way S50remote's watch does
    sh("mkdir -p /etc/remote && cd /etc/remote && [ -s hostkey ] || dropbearkey -t ed25519 -f hostkey >/dev/null 2>&1; "
       "( echo -800 > /proc/self/oom_score_adj; exec setsid dropbear -F -r /etc/remote/hostkey -p 22 </dev/null >/dev/null 2>&1 ) & true", 300)
    # Wait for the desktop to settle: the indexer's first walk and the
    # swap file (S07swap, in the background)
    d.wait_for(lambda: "COPLAND_SWAP_MB=0" in env or "swapfile" in sh("cat /proc/swaps; ls /etc/copland/no-swap 2>/dev/null"), 240, 10)
    time.sleep(60)
    pids0 = {p: pid(p) for p in ("desk", "deskfinder", "dropbear")}
    d.note(f"pids: {pids0}")
    idle = stage("idle desktop")
    d.screen("idle")

    log1 = "/var/log/macbox-app-mac-SimpleText-1.log"
    # The second and third Macs are other applications (profiles Notes and
    # Notes2, SimpleText again): macbox-app runs one launch per profile.
    # The second cold-boots and takes its own snapshot beside the first,
    # the harder case: nothing of the first Mac's snapshot is shared.
    log2 = "/var/log/macbox-app-mac-Notes-1.log"
    t0 = time.time()
    # macbox-app as desk-app runs it, without --fg: desk-app with a launch
    # running would only bring that one to the front
    # (the log's number is whatever instance macbox-app picked: a prepare
    # run may hold -1, so take the name from what it prints)
    sh("su mac -c 'doas -n /usr/sbin/macbox-app SimpleText' >/tmp/launch1 2>&1; true", 120)
    launch1 = sh("cat /tmp/launch1")
    log1 = logname(launch1, log1)
    refused = "not enough free memory" in launch1
    if not refused:
        d.wait_log(log1, "restore: first idle|ended after", 900, 5)
    out1 = sh(f"cat /tmp/launch1; grep -E '^macbox-app|snapshot taken|first idle|paused' {log1} 2>/dev/null")
    d.note(f"== first launch ({time.time() - t0:.0f} s)\n{out1}")
    one_ok = "restore: first idle" in out1
    if refused:
        # (the 12 MB Duo: what is free does not hold a 2 MB Mac; the
        # refusal, with its reason, is the result)
        d.step("the first Mac is refused with the reason", True, launch1.strip()[-160:])
    else:
        d.step("one Mac starts (cold, snapshot, clone)", one_ok, f"tier {tier}")
    if one_ok:
        time.sleep(20)
        stage("one Mac")
        d.screen("one-mac")
        t0 = time.time()
        sh("su mac -c 'doas -n /usr/sbin/macbox-app Notes' >/tmp/launch2 2>&1; true", 120)
        time.sleep(5)
        log2 = logname(sh("cat /tmp/launch2"), log2)
        out2 = sh(f"cat /tmp/launch2; grep -E '^macbox-app|first idle' {log2} 2>/dev/null")
        if mmax == 1:
            d.step("a second Mac is refused (one at a time)", "at a time" in out2 or "not enough free memory" in out2, out2.strip()[-160:])
        else:
            two_ok = d.wait_log(log2, "restore: first idle|ended after|not enough|at a time", 900, 5)
            out2 = sh(f"cat /tmp/launch2; grep -E '^macbox-app|first idle|snapshot taken|paused' {log2} 2>/dev/null")
            d.note(f"== second launch ({time.time() - t0:.0f} s)\n{out2}")
            two_ok = two_ok and "restore: first idle" in out2
            d.step("a second Mac starts beside the first", two_ok)
            if two_ok:
                time.sleep(20)
                stage("two Macs")
                d.screen("two-macs")
                # Something for each Mac to do: type into the front one
                d.type("Two Macs on a small machine.")
                out3 = sh("su mac -c 'doas -n /usr/sbin/macbox-app Notes2' 2>&1; true", 120)
                d.note("== third launch\n" + out3)
                d.step("a third Mac is refused", "at a time" in out3 or "not enough free memory" in out3, out3.strip()[-160:])
                time.sleep(args.hold)
                stage(f"two Macs after {args.hold} s")
                d.screen("two-macs-later")
                alive = sh("for p in $(pidof macbox); do [ \"$(cat /proc/$p/comm)\" = macbox ] && echo $p; done").split()
                d.step("both Macs still run", len(alive) >= 2, " ".join(alive))
    end = stage("end")
    pids1 = {p: pid(p) for p in ("desk", "deskfinder", "dropbear")}
    # (dropbear only on an image built with REMOTE_KEY)
    want = {p: v for p, v in pids0.items() if v or p != "dropbear"}
    d.step("desk, the Finder and SSH kept running", all(want[p] and pids1[p] == want[p] for p in want), f"{pids0} -> {pids1}")
    # (/proc/vmstat has no oom_kill line on this kernel: dmesg then)
    killed = sh("dmesg | grep -iE 'out of memory|oom-kill|Killed process' | tail -5").strip()
    kills = vmstat(end, "oom_kill") - vmstat(idle, "oom_kill") if vmstat(end, "oom_kill") >= 0 else 0
    d.step("no out-of-memory kill", kills == 0 and not killed, f"{kills} kills; dmesg: {killed}")
    d.step("Macs are the OOM killer's first choice", all(
        int(m.group(1)) >= 800 for m in re.finditer(r"^oom macbox/\d+ (-?\d+)", end, re.M)) and
        re.search(r"^oom desk/\d+ -800", end, re.M) is not None and re.search(r"^oom deskfinder/\d+ -800", end, re.M) is not None)
    for a in ("SimpleText", "Notes"):
        sh(f"su mac -c 'doas -n /usr/sbin/macbox-app --stop {a}'", 60)
    time.sleep(10)
    stage("after the Macs")
    d.note(sh("dmesg | tail -30"))
finally:
    d.finish()
    d.note("RESULT: " + ", ".join(f"{n}={'PASS' if ok else 'FAIL'}" for n, ok in d.results))
