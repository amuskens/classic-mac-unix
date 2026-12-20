#!/usr/bin/env python3
"""Compare Photoshop CPU shares under contention in a disposable 48 MB Quadra.

Run from the repo root with a prepared HDA and its matching kernel. Holding
Photoshop's File menu open keeps the emulation thread busy. A normal-priority
shell loop competes for the same virtual CPU. These are guest scheduler ticks
at a synthetic instruction rate, not timings of Photoshop filters on hardware.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk


def check(d, name, ok):
    d.step(name, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(name)


def sample(d, pid, name, nice):
    # Read the main emulation thread alone. /proc/PID/stat also counts
    # auxiliary threads such as the clock, whose nice should not change.
    read = ("awk '$1==\"cpu\" {print \"cpu\",$2+$3+$4+$5+$6+$7+$8+$9} "
            f"$1=={pid} && $2==\"(macbox)\" {{print \"main\",$19,$14+$15}} "
            "$1==load {print \"load\",$19,$14+$15}' load=$load "
            f"/proc/stat /proc/{pid}/task/{pid}/stat /proc/$load/stat")
    d.ptr_to(48, 10)
    d.press()
    try:
        d.screen(name)
        surfaces = re.findall(r"app Photoshop: (\d+) surfaces", d.desk_log())
        check(d, f"{name} tracking Photoshop's File menu", surfaces[-1:] == ["5"])
        result = d.sh("sh -c 'while :; do :; done' >/dev/null 2>&1 & load=$!; "
                      f"{read}; sleep 50; {read}; kill $load")
    finally:
        d.release()
    d.note(result.strip())
    samples = re.findall(r"^cpu (\d+)\nmain (-?\d+) (\d+)\nload (-?\d+) (\d+)$", result, re.M)
    check(d, f"{name} captured both samples for Photoshop PID {pid}", len(samples) == 2)
    start, end = [list(map(int, row)) for row in samples]
    check(d, f"{name} foreground nice {nice}, competitor nice 0",
          start[1] == end[1] == nice and start[3] == end[3] == 0)
    total, main, load = (end[i] - start[i] for i in (0, 2, 4))
    check(d, f"{name} both tasks made progress", 0 < main < total and 0 < load < total)
    d.note(f"{name} over {total} guest ticks, Photoshop main thread {main} ({main/total:.1%}), "
           f"competitor {load} ({load/total:.1%})")
    return main / total


def choose(d, pid, background, index):
    # The per-app panel takes focus from the live Mac. Save returns focus.
    d.sh("desk box-settings p-Photoshop Photoshop 0 yes")
    nice = d.sh(f"awk '{{print $19}}' /proc/{pid}/stat").strip()
    check(d, f"Photoshop in background at nice {background}", nice == str(background))
    d.click(270, 202)
    d.key("home")
    for _ in range(index):
        d.key("down")
    d.key("ret")
    d.screen(f"selection-{index}")
    d.click(450, 296)


def run(d, baseline):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 120, 1))
    d.sh("desk-app Photoshop >/tmp/applog 2>&1 & true")
    log = "/var/log/macbox-app-mac-Photoshop-1.log"
    check(d, "Photoshop restored", d.wait_log(log, "restore: first idle", 120, 1))
    check(d, "Photoshop visible", d.wait_log("/run/desk/desk.log", "app Photoshop: 4 surfaces", 30, 1))
    peer = re.search(r"client Photoshop \(pid (\d+)\): Mac window", d.desk_log())
    check(d, "Found Photoshop client", peer)
    pid = peer[1]
    d.ptr_home()
    if baseline:
        sample(d, pid, "Original", 2)
        return
    automatic = sample(d, pid, "Automatic", -2)
    choose(d, pid, 15, 1)
    balanced = sample(d, pid, "Balanced", 2)
    choose(d, pid, 10, 2)
    favored = sample(d, pid, "Favor-foreground", -2)
    check(d, "Automatic and Favor foreground both exceed Balanced CPU share",
          min(automatic, favored) > balanced)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--baseline", action="store_true", help="measure a pre-control image with foreground nice +2")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    out = args.out or ("out/macbox-priority/baseline" if args.baseline else "out/macbox-priority/candidate")
    desk = Desk(out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="user,restrict=on,model=dp83932",
                icount="shift=8,sleep=off")
    try:
        run(desk, args.baseline)
    finally:
        desk.finish()
