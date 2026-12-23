#!/usr/bin/env python3
"""Run a universal-image card with the overnight harness in QEMU q800.

    python3 tools/overnight/qemu-check.py CARD.hda --key PRIVKEY [--out DIR]
        [--ram 128] [--timeout 3600] [--boots 1] [--kill-first SECS]
        [--depth 8] [--shots SECS]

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
--no-net: no network card at all. Nothing can be pushed and SSH cannot be
reached, so it waits for the harness's "stop" line on the serial console,
stops QEMU, and reads the results off the disk with extract.sh, as the
owner would from an SD card.
--depth 1|2|4|8|24: the screen depth (q800's DAFB has no 16-bit mode; its
24-bit mode is 32 bits per pixel in memory, as Millions on a NuBus card).
--shots SECS: a PNG screenshot every SECS through QEMU's monitor, as
OUT/shot-BOOT-SECS.png.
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
import threading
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
ap.add_argument("--no-net", action="store_true")
ap.add_argument("--depth", type=int, default=8, choices=[1, 2, 4, 8, 24])
ap.add_argument("--shots", type=int, default=0)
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

def shooter(q, n, mon):
    """A screenshot every --shots seconds while QEMU runs (HMP screendump)."""
    t0 = time.time()
    while q.poll() is None:
        time.sleep(a.shots)
        secs = int(time.time() - t0)
        png = os.path.abspath(os.path.join(a.out, f"shot-{n}-{secs:05d}.png"))
        try:
            s = socket.socket(socket.AF_UNIX)
            s.settimeout(10)
            s.connect(mon)
            s.recv(4096)
            s.sendall(f"screendump {png} -f png\n".encode())
            time.sleep(2)
            s.close()
        except OSError:
            pass

def boot(n):
    log = os.path.join(a.out, f"serial-{n}.log")
    mon = os.path.join("/tmp", f"qemu-check-{os.getpid()}-{n}.mon")
    q = subprocess.Popen(
        ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-append", cmdline,
         "-display", "none", "-g", f"640x480x{a.depth}", "-serial", f"file:{log}",
         *(["-monitor", f"unix:{mon},server,nowait"] if a.shots else []),
         *(["-nic", "none"] if a.no_net else ["-nic", f"user,model=dp83932,hostfwd=tcp:127.0.0.1:{ssh_port}-:22"]),
         "-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"],
        stdin=subprocess.DEVNULL, stdout=open(os.path.join(a.out, f"qemu-{n}.out"), "wb"), stderr=subprocess.STDOUT)
    if a.shots:
        threading.Thread(target=shooter, args=(q, n, mon), daemon=True).start()
    return q, log

def runs():
    d = os.path.join(push_dir, card)
    return sorted(os.listdir(d)) if os.path.isdir(d) else []

def ssh(cmd, timeout=120):
    return subprocess.run(["ssh", "-i", a.key, "-p", str(ssh_port), "-o", "StrictHostKeyChecking=no",
                           "-o", "UserKnownHostsFile=/dev/null", "-o", "ConnectTimeout=20", "-o", "LogLevel=ERROR",
                           "mac@127.0.0.1", cmd], capture_output=True, text=True, timeout=timeout)

fps = []

def no_net_check():
    """One boot without a network; the results come off the disk image."""
    q, log = boot(1)
    t0 = time.time()
    while time.time() - t0 < a.timeout and q.poll() is None:
        time.sleep(10)
        txt = open(log, errors="replace").read() if os.path.exists(log) else ""
        if "copland-overnight: stop " in txt:
            time.sleep(15)     # the final sync and pushes that cannot go anywhere
            break
    txt = open(log, errors="replace").read() if os.path.exists(log) else ""
    step("no network: harness reached its stop step", "copland-overnight: stop " in txt,
         f"{int(time.time() - t0)} s")
    q.terminate(); q.wait()
    raw = os.path.join(a.out, "disk.raw")
    subprocess.run(["qemu-img", "convert", "-O", "raw", ovl, raw], check=True)
    ex = os.path.join(a.out, "from-disk")
    shutil.rmtree(ex, ignore_errors=True)
    r = subprocess.run([os.path.join(here, "extract.sh"), raw, ex], capture_output=True, text=True)
    os.unlink(raw)
    runs_on_disk = sorted(os.listdir(os.path.join(ex, "copland-test", card))) if os.path.isdir(os.path.join(ex, "copland-test", card)) else []
    step("no network: extract.sh read the results off the disk", r.returncode == 0 and bool(runs_on_disk),
         (r.stderr.strip()[-200:] or str(runs_on_disk)))
    if not runs_on_disk:
        return
    rd = os.path.join(ex, "copland-test", card, [x for x in runs_on_disk if x[0].isdigit()][-1])
    summary = open(os.path.join(rd, "summary.txt")).read() if os.path.exists(os.path.join(rd, "summary.txt")) else ""
    print(summary)
    steps = open(os.path.join(rd, "steps.tsv")).read() if os.path.exists(os.path.join(rd, "steps.tsv")) else ""
    print(steps, end="")
    step("no network: summary on the disk says STOPPED", "STOPPED" in summary)
    # q800's on-board Ethernet stays as eth0 without a network behind it,
    # as a BlueSCSI whose Wi-Fi never joins: FAIL "no DHCP lease"
    step("no network: Wi-Fi reported without a lease, not a hang",
         "\twifi\tSKIP\t" in steps or "\twifi\tFAIL\tinterface without an address" in steps)
    # With push= set, every push fails quickly and is only logged
    pl = os.path.join(rd, "push.log")
    pushes = open(pl).read().count("push of") if os.path.exists(pl) else 0
    step("no network: failed pushes were logged, none blocked a test", pushes > 0, f"{pushes} failed pushes")

try:
    if a.no_net:
        no_net_check()
        print(f"{sum(results)}/{len(results)} passed; serial log and results in {a.out}")
        raise SystemExit(0 if all(results) else 1)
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
        # summary.txt is rewritten (and pushed) after every test, so a hang
        # still leaves one: more than the final push must have arrived
        sp = open(os.path.join(a.out, "listen.log")).read().count(f"/{new[-1]}/summary.txt ")
        step(f"boot {n}: summary.txt pushed after each test, not only at the stop", sp > 2, f"{sp} pushes")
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
