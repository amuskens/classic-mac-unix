#!/usr/bin/env python3
"""Compare ADB motion with a competing task on disposable 48 MB Quadra images.

Run from the repository root with a matching kernel. Clock alignment trades
speed for comparable input rates across builds. The queue statistics measure
evdev timestamp to desktop read in the guest. Screen samples estimate when
the cursor settles in QEMU after the last move, not physical cursor latency.
"""
import argparse
from pathlib import Path
import re
import socket
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

POINTS = ((180, 150), (420, 190))


def check(d, label, ok):
    d.step(label, ok)
    if not ok:
        raise AssertionError(label)


def counters(d):
    # Closing a polled window dumps the server's cumulative queue counters.
    # This works as mac, without sending privileged signals or editing the HDA.
    text = d.sh("deskbench idle 2 && sleep 1 && grep 'mouse queue:' /run/desk/desk.log | tail -1")
    match = re.search(r"mouse queue: (\d+) reports, (\d+) >=17 ms, (\d+) >=50 ms", text)
    if not match:
        raise RuntimeError(f"No desktop queue counters in {text!r}")
    return tuple(map(int, match.groups()))


def cpu(d):
    text = d.sh("awk '{print $19,$14+$15}' /proc/$load/stat")
    if not re.fullmatch(r"0 \d+", text.strip()):
        raise RuntimeError(f"Expected a normal-priority competing task, got {text!r}")
    return int(text.split()[1])


def patches(frame):
    width, _, pixels = frame
    return tuple(b"".join(pixels[3*(width*r+x-16):3*(width*r+x+16)] for r in range(y-16, y+16))
                 for x, y in POINTS)


def samples(d, monitor, last_move):
    # Keep one monitor socket. Read just the two patches from each raw dump.
    # A status response after each dump confirms QEMU finished writing it.
    ppm = Path(d.out) / "sample.ppm"
    result = []
    for delay in (20, 40, 60, 100, 150, 200, 300, 400, 500, 750, 1000, 1500, 2000, 2500):
        time.sleep(max(0, last_move + delay/1000 - time.monotonic()))
        before = time.monotonic()
        monitor.sendall(f'screendump "{ppm}"\ninfo status\n'.encode())
        tail = b""
        while b"VM status: running" not in tail:
            data = monitor.recv(16384)
            if not data:
                raise EOFError("QEMU monitor closed during sweep")
            tail = tail[-32:] + data
        after = time.monotonic()
        raw = ppm.read_bytes()
        ppm.unlink()
        header = re.match(rb"P6\s+640\s+480\s+255\s", raw)
        if not header or len(raw) != header.end() + 640*480*3:
            raise RuntimeError("Incomplete 640x480 QEMU sample")
        result.append(((before-last_move)*1000, (after-last_move)*1000,
                       patches((640, 480, raw[header.end():]))))
    return result


def sweep(d, direction):
    # 13 passes, each 40 relative moves. Start at (180,150) and finish at
    # (420,190), or vice versa. Keep one connection and drain monitor echoes.
    with socket.socket(socket.AF_UNIX) as monitor:
        monitor.settimeout(3)
        monitor.connect(d.mon)
        start = due = time.monotonic()
        for _ in range(13):
            step = b"mouse_move 6 1\n" if direction > 0 else b"mouse_move -6 -1\n"
            for _ in range(40):
                last_move = time.monotonic()
                monitor.sendall(step)
                try:
                    monitor.recv(16384, socket.MSG_DONTWAIT)
                except BlockingIOError:
                    pass
                due += 1/60
                time.sleep(max(0, due - time.monotonic()))
            direction *= -1
        duration = time.monotonic() - start
        return duration, samples(d, monitor, last_move)


def measure(d, name):
    d.ptr_home()
    d.ptr_to(*POINTS[0])
    d.sh("sh -c 'while :; do :; done' >/dev/null 2>&1 & load=$!; echo $load")
    try:
        before = counters(d)
        first = before
        frames = [patches(d.screen(name + "-start"))]
        for label, direction in (("out", 1), ("back", -1)):
            initial = cpu(d)
            seconds, snapshots = sweep(d, direction)
            ticks = cpu(d) - initial
            frame = patches(d.screen(f"{name}-{label}"))
            frames.append(frame)
            # A reversing path can pass through its endpoint before stopping.
            # Count only a match sustained through the remaining samples.
            last_miss = 0
            first_match = None
            for start, end, pair in snapshots:
                if pair != frame:
                    last_miss, first_match = start, None
                elif first_match is None:
                    first_match = end
            bound = f"{last_miss:.0f}–{first_match:.0f}" if first_match else f">{last_miss:.0f}"
            d.note(f"{name} {label} visible settling after last move: {bound} ms (host samples)")
            after = counters(d)
            n, late, slow = (b-a for a, b in zip(before, after))
            check(d, f"{name} {label} captured motion and CPU contention",
                  ticks > 0 and n >= 100 and 0 <= slow <= late <= n)
            d.note(f"{name} {label}: 520 commands in {seconds:.2f} s, {n} reports, "
                   f"{late} >=17 ms, {slow} >=50 ms, competitor advanced {ticks} CPU ticks")
            before = after
        n, late, slow = (b-a for a, b in zip(first, after))
        d.note(f"{name} total: {n} reports, {late} ({late/n:.1%}) >=17 ms, {slow} ({slow/n:.1%}) >=50 ms")
        for point, (a, b, c) in zip(POINTS, zip(*frames)):
            check(d, f"{name} cursor moved and restored pixels at {point}", a != b and a == c)
    finally:
        d.sh('kill "$load"; wait "$load" 2>/dev/null')


def run(d):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    check(d, "Normal console user", d.sh("id -un").strip() == "mac")
    measure(d, "Finder")
    d.sh("desk-app SimpleText >/tmp/stlog 2>&1 & true")
    log = "/var/log/macbox-app-mac-SimpleText-1.log"
    check(d, "SimpleText snapshot restored", d.wait_log(log, "restore: first idle", 150, 2))
    check(d, "SimpleText ready", d.wait_log(log, "sent first active window layout", 90, 1))
    measure(d, "SimpleText")
    d.key("meta_l-q", 1)
    check(d, "SimpleText quit normally without dropped events",
          d.wait_log("/run/desk/desk.log", r"client SimpleText .*gone, 0 events dropped", 60, 1))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out", default="out/pointer-load/test")
    parser.add_argument("--kernel", default="out/vmlinux")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    desk = Desk(args.out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="none",
                icount="shift=8,align=on,sleep=on")
    try:
        run(desk)
    finally:
        desk.finish()
