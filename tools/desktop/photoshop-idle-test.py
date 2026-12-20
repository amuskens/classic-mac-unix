#!/usr/bin/env python3
"""Measure Photoshop idle CPU while Clock takes and returns focus.

Run on a prepared 48 MB Quadra HDA with its matching kernel. Only the
disposable QEMU overlay is writable. --baseline tests the earlier image
without Photoshop background pauses, using the same sampler in /tmp.
The instruction rate is synthetic. Compare guest CPU shares across runs.
"""
import argparse
import base64
import gzip
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

DESK = "/run/desk/desk.log"
LOG = "/var/log/macbox-app-mac-Photoshop-1.log"


def check(d, name, ok):
    d.step(name, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(name)


def baseline_sampler(d):
    # Keep individual serial console lines short.
    code = Path("rootfs/usr/bin/deskstat").read_bytes()
    payload = base64.b64encode(gzip.compress(code)).decode()
    for i in range(0, len(payload), 300):
        d.sh(f"echo {payload[i:i+300]} >>/tmp/deskstat.b64")
    size = d.sh("base64 -d /tmp/deskstat.b64 | gzip -dc >/tmp/deskstat; wc -c </tmp/deskstat")
    check(d, "Sampler installed in disposable guest", size.strip() == str(len(code)))
    return "sh /tmp/deskstat"


def sample(d, sampler, pid, label, nice, pauses_expected):
    # Time the quiet interval only, excluding the two MacBox log requests.
    report = d.sh(f"kill -USR2 {pid}; sleep 2; {sampler} -s 60; "
                  f"kill -USR2 {pid}; sleep 2; grep 'background idle pauses' {LOG} | tail -2")
    d.note(f"{label}\n{report.strip()}")
    check(d, f"{label} measured guest ticks", re.search(r"^CPU [1-9]\d* ticks", report, re.M))
    rows = [line.split() for line in report.splitlines() if line.split()[:1] == [pid]]
    check(d, f"{label} includes process, main thread and helpers",
          len(rows) >= 4 and all(len(r) == 8 for r in rows) and
          rows[0][1:3] == ["-", "macbox"] and rows[1][1:3] == [pid, "main"])
    check(d, f"{label} main nice {nice}, helpers nice 0",
          rows[1][3] == str(nice) and all(r[3] == "0" for r in rows[2:]))
    counters = re.findall(r"background idle pauses (\d+), foreground waits (\d+)", report)
    check(d, f"{label} recorded both idle counters", len(counters) == 2)
    pauses = int(counters[1][0]) - int(counters[0][0])
    check(d, f"{label} recorded {pauses} background pauses",
          pauses > 0 if pauses_expected else pauses == 0)
    return float(rows[0][-1])


def active_title(d, label):
    # The upper-right application name excludes the time at its left.
    w, _, pixels = d.screen(label)
    return b"".join(pixels[3*(w*y+572):3*(w*y+635)] for y in range(2, 18))


def run(d, baseline):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    sampler = baseline_sampler(d) if baseline else "deskstat"
    d.sh("deskclock >/tmp/clock.log 2>&1 & true")
    check(d, "Clock opened", d.wait_log(DESK, 'window [0-9]+ "Clock"', 30, 1))
    d.ptr_home()
    d.ptr_to(276, 155)
    clock = active_title(d, "clock")
    d.sh("desk-app Photoshop >/tmp/applog 2>&1 & true")
    check(d, "Photoshop restored", d.wait_log(LOG, "restore: first idle", 120, 1))
    check(d, "Photoshop visible", d.wait_log(DESK, "app Photoshop: 4 surfaces", 30, 1))
    peer = re.search(r"client Photoshop \(pid (\d+)\): Mac window", d.desk_log())
    check(d, "Found Photoshop client", peer)
    pid = peer[1]
    enabled = d.sh(f"grep -c 'background idle suspension enabled' {LOG}").strip()
    check(d, "Photoshop idle policy matches image", enabled == ("0" if baseline else "1"))
    app = active_title(d, "foreground")
    check(d, "Photoshop came forward", app != clock)
    before = sample(d, sampler, pid, "Photoshop in front", -2, False)
    d.key("meta_l-shift-tab", 1)
    check(d, "Clock took focus", active_title(d, "background") == clock)
    behind = sample(d, sampler, pid, "Clock in front", 15, not baseline)
    d.key("meta_l-tab", 1)
    check(d, "Photoshop regained focus", active_title(d, "restored") == app)
    after = sample(d, sampler, pid, "Photoshop back in front", -2, False)
    d.note(f"MacBox CPU with Photoshop / Clock / Photoshop in front: {before}% / {behind}% / {after}%")
    if not baseline:
        check(d, "Photoshop used less CPU behind Clock", behind < min(before, after))
    d.ptr_to(48, 10)
    d.press()
    try:
        check(d, "Photoshop opened its File menu after waking",
              d.wait_log(DESK, "app Photoshop: 5 surfaces", 15, 1))
        d.screen("file")
    finally:
        d.release()
    d.key("meta_l-q", 1)
    check(d, "Photoshop quit normally", d.wait_log(LOG, "the Mac was shut down", 60, 1))
    check(d, "No dropped events", d.wait_log(DESK, rf"client Photoshop .*{pid}.*gone, 0 events dropped", 30, 1))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--baseline", action="store_true", help="expect no Photoshop background pauses")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    out = args.out or "out/photoshop-idle/" + ("baseline" if args.baseline else "candidate")
    desk = Desk(out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="none",
                icount="shift=8,sleep=off")
    try:
        run(desk, args.baseline)
    finally:
        desk.finish()
