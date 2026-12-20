#!/usr/bin/env python3
"""Verify desktop priorities and guest mouse motion on the prepared Quadra HDA.

Run from the repository root with a matching kernel. Only the disposable
QEMU overlay is writable. Use --baseline for the unboosted build. Timings
use a synthetic instruction rate like tools/speed/display-polls.py.
"""
import argparse
from pathlib import Path
import re
import socket
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk


def sample(d, expected, pids=None):
    # Guest CPU ticks. Exclude guest/guest_nice, already counted in user/nice.
    read = ("awk '$1==\"cpu\" {print $2+$3+$4+$5+$6+$7+$8+$9,$5} "
            "$2~/^\\((desk|deskfinder|deskclock|macbox)\\)$/ {print $1,$2,$19,$14+$15}' "
            "/proc/stat /proc/[0-9]*/stat 2>/dev/null")
    result = d.sh(f"{read}; sleep 60; {read}")
    d.note("Guest samples (total idle, then pid name nice user+system)\n" + result.strip())
    samples = []
    for line in result.splitlines():
        if re.fullmatch(r"\d+ \d+", line):
            samples.append(dict(zip(("total", "idle"), map(int, line.split()))))
        elif re.fullmatch(r"\d+ \(\w+\) -?\d+ \d+", line):
            pid, name, nice, ticks = line.split()
            name = name[1:-1]
            if name in samples[-1]:
                raise AssertionError(f"Multiple {name} instances")
            samples[-1][name] = (pid, int(nice), int(ticks))
    check(d, "Both samples include all four processes",
          len(samples) == 2 and all(expected.keys() <= s.keys() for s in samples))
    start, end = samples
    total = end["total"] - start["total"]
    if total <= 0:
        raise AssertionError("Guest clock did not advance")
    d.note(f"Idle sample over {total} guest ticks, system idle "
           f"{100 * (end['idle'] - start['idle']) / total:.1f}%")
    if pids is None:
        pids = {name: start[name][0] for name in expected}
    for name, nice in expected.items():
        pid, initial, before = start[name]
        pid2, final, after = end[name]
        check(d, f"{name} stayed at nice {nice}", pid == pid2 == pids[name] and initial == final == nice)
        d.note(f"{name} used {after - before} ticks ({100 * (after - before) / total:.1f}%)")
    return pids


def patch(frame, x, y):
    # Avoid the blinking insertion point and the menu bar clock.
    width, _, pixels = frame
    return b"".join(pixels[3*(width*r+x-16):3*(width*r+x+16)] for r in range(y-16, y+16))


def check(d, name, ok):
    d.step(name, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(name)


def check_helpers(d, pid, initial):
    # OpenTransport may start a later worker after the main thread has
    # already been boosted. Check the original normal-priority pool by TID.
    rows = d.sh(f"awk '$1!={pid} {{print $1,$19}}' /proc/{pid}/task/*/stat")
    values = {tid: int(n) for tid, n in re.findall(r"^(\d+) (-?\d+)$", rows, re.M)}
    normal = initial.setdefault(pid, {tid for tid, n in values.items() if n == 0})
    check(d, f"MacBox {pid} launch helpers stay at nice 0, observed {values}",
          len(normal) >= 2 and all(values.get(t) == 0 for t in normal)
          and 5 not in values.values())


def switch_macs(d, priorities_pair, simple_pid, simple_frame, normal_helpers):
    # A separate, framed Finder Mac. Launch no documents in either guest.
    d.sh("desk-app OpenTransport >/tmp/otlog 2>&1 & true")
    log = "/var/log/macbox-app-mac-OpenTransport-1.log"
    check(d, "OpenTransport snapshot restored", d.wait_log(log, "restore: first idle", 120, 1))
    window = d.sh("grep 'client OpenTransport .*Mac window' /run/desk/desk.log")
    peer = re.search(r'client OpenTransport \(pid (\d+)\): Mac window', window)
    check(d, "OpenTransport has a separate window and process", peer and peer[1] != simple_pid)
    ot_pid = peer[1]
    # The desktop shows the active application name at the right of the
    # menu bar. Neither the clock nor the insertion point is in this patch.
    def active_name(frame):
        width, _, pixels = frame
        return b"".join(pixels[3*(width*y+540):3*(width*y+635)] for y in range(2, 18))

    simple = active_name(simple_frame)
    transport = active_name(d.screen("opentransport"))
    check(d, "OpenTransport came forward", transport != simple)
    initial = {}

    def priorities(front, back):
        data = d.sh("awk '$2==\"(macbox)\" {print $1,$19}' /proc/[0-9]*/stat 2>/dev/null")
        observed = {pid: int(nice) for pid, nice in re.findall(r"^(\d+) (-?\d+)$", data, re.M)}
        expected = {front: priorities_pair[0], back: priorities_pair[1]}
        d.note(f"MacBox main thread nice by PID {observed}")
        check(d, f"Both Macs running with {front} in front of {back}", observed == expected)
        if normal_helpers:
            check_helpers(d, front, initial)
            check_helpers(d, back, initial)

    priorities(ot_pid, simple_pid)
    # Macs come first in launch order, followed by the native windows.
    d.key("meta_l-shift-tab", 1)
    check(d, "SimpleText regained focus", active_name(d.screen("switched")) == simple)
    priorities(simple_pid, ot_pid)
    d.key("meta_l-tab", 1)
    check(d, "OpenTransport regained focus", active_name(d.screen("back")) == transport)
    priorities(ot_pid, simple_pid)


def quit_simpletext(d):
    d.key("meta_l-q", 1)
    check(d, "SimpleText quit with no dropped desktop events",
          d.wait_log("/run/desk/desk.log", r'client SimpleText .*gone, 0 events dropped', 60, 1))


def sustained_motion(d):
    """Stress the ADB input path. Host pacing is independent of guest time."""
    d.ptr_to(180, 160)
    # Keep one QEMU monitor connection for the entire sweep. Read its
    # command echoes so they cannot stall the emulated mouse.
    with socket.socket(socket.AF_UNIX) as monitor:
        monitor.connect(d.mon)
        for turn in range(60):
            step = b"mouse_move -6 -1\n" if turn % 2 else b"mouse_move 6 1\n"
            for _ in range(40):
                monitor.sendall(step)
                time.sleep(.002)
                try:
                    monitor.recv(16384, socket.MSG_DONTWAIT)
                except BlockingIOError:
                    pass
    d.screen("returned")
    quit_simpletext(d)
    match = re.search(r"mouse queue: (\d+) reports, (\d+) >=17 ms, (\d+) >=50 ms, max (\d+) ms",
                      d.desk_log())
    check(d, "Server recorded evdev motion timing", match and int(match[1]) > 0)
    total, lag17, lag50, peak = map(int, match.groups())
    d.note(f"{total} reports, >=17 ms {lag17/total:.1%}, >=50 ms {lag50/total:.1%}, max {peak} ms")


def run(d, baseline, balanced, two_macs, motion, normal_helpers=False):
    priorities_pair = (5, 5) if baseline else (2, 10) if balanced else (-2, 15)

    def booted():
        if d.qemu.poll() is not None:
            raise RuntimeError((Path(d.out) / "qemu.out").read_text(errors="replace"))
        return "mac@copland:~$" in d.log_text()

    check(d, "Boot", d.wait_for(booted, 300, 1))
    check(d, "Session owner", d.sh("id -un").strip() == "mac")
    d.sh("deskclock >/tmp/clock.log 2>&1 & true")
    check(d, "Native Clock opened", d.wait_log("/run/desk/desk.log", 'window [0-9]+ "Clock"', 30, 1))
    d.sh("desk-app SimpleText >/tmp/stlog 2>&1 & true")
    log = "/var/log/macbox-app-mac-SimpleText-1.log"
    check(d, "Snapshot restored", d.wait_log(log, "restore: first idle", 120, 1))
    check(d, "SimpleText ready", d.wait_log(log, "sent first active window layout", 90, 1))
    d.ptr_home()
    if motion:
        sustained_motion(d)
        return
    a, b = (146, 122), (462, 118)
    frames = []
    for i, point in enumerate((a, b, a)):
        d.ptr_to(*point)
        frames.append(d.screen(f"position-{i}"))
    for point in (a, b):
        first, moved, returned = (patch(frame, *point) for frame in frames)
        check(d, f"Cursor moved and restored the document at {point}",
              first != moved and first == returned)
    expected = {"desk": 0 if baseline else -3, "deskfinder": 0, "deskclock": 0, "macbox": priorities_pair[0]}
    d.note("SimpleText in front")
    pids = sample(d, expected)
    if two_macs:
        switch_macs(d, priorities_pair, pids["macbox"], frames[-1], normal_helpers)
        return

    # Reverse through the window list to Clock (last native window), then
    # forward to SimpleText (first Mac). The face is behind the document.
    document = patch(frames[-1], *b)
    d.key("meta_l-shift-tab", 1)
    check(d, "Clock in front", patch(d.screen("clock"), *b) != document)
    sample(d, dict(expected, macbox=priorities_pair[1]), pids)
    d.key("meta_l-tab", 1)
    check(d, "SimpleText in front again", patch(d.screen("returned"), *b) == document)
    sample(d, expected, pids)
    quit_simpletext(d)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out")
    parser.add_argument("--kernel", default="out/vmlinux")
    policy = parser.add_mutually_exclusive_group()
    policy.add_argument("--balanced", action="store_true", help="expect Balanced priorities (+2/+10)")
    policy.add_argument("--baseline", action="store_true", help="expect server nice 0 and MacBox nice +5 throughout")
    modes = parser.add_mutually_exclusive_group()
    modes.add_argument("--two-macs", action="store_true", help="switch between SimpleText and OpenTransport")
    parser.add_argument("--normal-helpers", action="store_true",
                        help="also check that both Macs' helpers stay at nice 0 across focus changes")
    modes.add_argument("--motion", action="store_true", help="stress mouse input on a build with queue counters")
    args = parser.parse_args()
    if args.normal_helpers and not args.two_macs:
        parser.error("--normal-helpers requires --two-macs")
    suffix = "-motion" if args.motion else "-two" if args.two_macs else ""
    out = args.out or "out/input-response/" + ("baseline" if args.baseline else "candidate") + suffix
    cmdline = next(s[9:] for s in (args.folder / "build.log").read_text(errors="replace").splitlines()
                   if s.startswith("cmdline: "))
    desk = Desk(out, [str(args.folder / "HD30_512.hda")], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="user,restrict=on,model=dp83932",
                icount="shift=8,sleep=off")
    try:
        run(desk, args.baseline, args.balanced, args.two_macs, args.motion, args.normal_helpers)
    finally:
        desk.finish()
