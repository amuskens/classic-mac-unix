#!/usr/bin/env python3
"""Run a universal-image card with the overnight harness in QEMU q800.

    python3 tools/overnight/qemu-check.py CARD.hda --key PRIVKEY [--out DIR]
        [--ram 128] [--timeout 3600] [--boots 1] [--kill-first SECS]

Boots CARD.hda (built by scripts/make-universal.sh with --overnight and
--remote-key) with out/vmlinux and the card's own command line, read from
the image's Penguin line in cards.txt next to it, so rcS trusts it. Runs
tools/overnight/listen.py for the pushes (QEMU's 10.0.2.2:8765 is the host),
forwards SSH to 127.0.0.1, and checks:
  - the harness pushed a summary and a STOPPED line before the timeout
  - its steps.tsv has no FAIL that QEMU can explain away is not counted:
    every FAIL is printed, the run fails on any
  - SSH as mac works with the key, and the results folder is readable by mac
--kill-first SECS: kill the first boot after SECS (a power cut), then boot
again and check that the second run reports the unclean end.
The disk is used through a qcow2 overlay; the image is never written.
QEMU timings are not real-Mac measurements.
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import sys
import time

ap = argparse.ArgumentParser()
ap.add_argument("hda")
ap.add_argument("--key", required=True)
ap.add_argument("--out", default="out/universal-image/qemu-check")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--timeout", type=int, default=3600)
ap.add_argument("--boots", type=int, default=1)
ap.add_argument("--kill-first", type=int, default=0)
ap.add_argument("--port", type=int, default=8765)
a = ap.parse_args()

here = os.path.dirname(os.path.abspath(__file__))
os.makedirs(a.out, exist_ok=True)
cards = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(a.hda))), "cards.txt")
card_dir = os.path.basename(os.path.dirname(os.path.abspath(a.hda)))
card = card_dir[len("card-"):]
cmdline = None
for line in open(cards):
    f = line.rstrip("\n").split("\t")
    if len(f) == 4 and f[0] == card:
        cmdline = f[3]
if not cmdline:
    sys.exit(f"no command line for card {card} in {cards}")

results = []
def step(name, ok, detail=""):
    results.append(ok)
    print(f"{'PASS' if ok else 'FAIL'}: {name}{' - ' + detail if detail else ''}", flush=True)

push_dir = os.path.join(a.out, "pushed")
shutil.rmtree(push_dir, ignore_errors=True)
listener = subprocess.Popen([sys.executable, "-I", os.path.join(here, "listen.py"), "--bind", "127.0.0.1",
                             "--port", str(a.port), "--out", push_dir],
                            stdout=open(os.path.join(a.out, "listen.log"), "w"), stderr=subprocess.STDOUT)
ovl = os.path.join(a.out, "disk.qcow2")
if os.path.exists(ovl):
    os.unlink(ovl)
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.hda), ovl], check=True)
ssh_port = 2200 + os.getpid() % 500

def boot(n):
    log = os.path.join(a.out, f"serial-{n}.log")
    return subprocess.Popen(
        ["qemu-system-m68k", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-append", cmdline,
         "-display", "none", "-g", "640x480x8", "-serial", f"file:{log}",
         "-nic", f"user,model=dp83932,hostfwd=tcp:127.0.0.1:{ssh_port}-:22",
         "-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"],
        stdin=subprocess.DEVNULL, stdout=open(os.path.join(a.out, f"qemu-{n}.out"), "wb"), stderr=subprocess.STDOUT), log

def runs():
    d = os.path.join(push_dir, card)
    return sorted(os.listdir(d)) if os.path.isdir(d) else []

def ssh(cmd, timeout=120):
    return subprocess.run(["ssh", "-i", a.key, "-p", str(ssh_port), "-o", "StrictHostKeyChecking=no",
                           "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=20", "-o", "LogLevel=ERROR",
                           "mac@127.0.0.1", cmd], capture_output=True, text=True, timeout=timeout)

fps = []
try:
    boots = a.boots + (1 if a.kill_first else 0)
    for n in range(1, boots + 1):
        before = runs()
        q, log = boot(n)
        t0 = time.time()
        killed = False
        restarts = 0
        while True:
            time.sleep(10)
            new = [r for r in runs() if r not in before]
            # q800 started with -kernel cannot restart itself: when Linux
            # reboots (e2fsck repaired the root, or a reboot cycle), start
            # the same disk again, as the Mac's ROM would
            if q.poll() is not None and not new and restarts < 3:
                restarts += 1
                print(f"boot {n}: Linux restarted the machine; starting it again", flush=True)
                q, log = boot(f"{n}r{restarts}")
                continue
            if a.kill_first and n == 1 and time.time() - t0 > a.kill_first:
                # SIGTERM: QEMU flushes its own disk caches and stops the
                # guest without warning, like a power cut. SIGKILL would
                # also lose qcow2 metadata that only QEMU held.
                q.terminate(); q.wait(); killed = True
                step(f"boot {n}: killed after {a.kill_first} s (power cut)", bool(new), f"runs pushed: {new}")
                break
            if new and os.path.exists(os.path.join(push_dir, card, new[-1], "summary.txt")) and \
               "STOPPED" in open(os.path.join(push_dir, card, new[-1], "summary.txt")).read():
                break
            if time.time() - t0 > a.timeout or q.poll() is not None:
                break
        if killed:
            continue
        new = [r for r in runs() if r not in before]
        if not new:
            step(f"boot {n}: harness pushed results", False, "nothing pushed")
            q.terminate(); q.wait(); continue
        rd = os.path.join(push_dir, card, new[-1])
        summary = open(os.path.join(rd, "summary.txt")).read()
        step(f"boot {n}: harness stopped cleanly within {int(time.time() - t0)} s", "STOPPED" in summary, new[-1])
        steps = open(os.path.join(rd, "steps.tsv")).read() if os.path.exists(os.path.join(rd, "steps.tsv")) else ""
        print(steps, end="")
        fails = [l for l in steps.splitlines() if l.split("\t")[2:3] == ["FAIL"]]
        step(f"boot {n}: no failed steps", not fails, "; ".join(fails))
        if a.kill_first and n == 2:
            step("boot 2 reports the unclean end of boot 1", "without a clean stop" in summary)
        r = ssh("id; ls /var/lib/copland-test; cat /var/lib/copland/hostkey.fp; tar -C /var/lib/copland-test -cf - . | wc -c")
        step(f"boot {n}: SSH as mac, results readable without doas", r.returncode == 0 and "copland-test" not in r.stderr,
             (r.stdout + r.stderr).strip().replace("\n", " | ")[:300])
        r = ssh("cat /run/copland/machine /run/copland/macbox.env /etc/hostname /etc/copland/card /etc/copland/build")
        print(r.stdout)
        # Provisioning runs once per card: a later boot must not repeat it
        # or make a new host key
        r = ssh("grep -c 'first boot of card' /var/lib/copland/s05.log; cat /var/lib/copland/hostkey.fp")
        lines = r.stdout.split("\n")
        fps.append(lines[1] if len(lines) > 1 else "")
        step(f"boot {n}: provisioned once, same host key as boot 1",
             r.returncode == 0 and lines[0].strip() == "1" and fps[-1] and fps[-1] == fps[0],
             r.stdout.strip().replace("\n", " | "))
        q.terminate(); q.wait()
finally:
    listener.kill()
print(f"{sum(results)}/{len(results)} passed; serial logs and pushes in {a.out}")
sys.exit(0 if all(results) else 1)
