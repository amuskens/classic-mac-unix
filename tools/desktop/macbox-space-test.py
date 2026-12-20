#!/usr/bin/env python3
"""Check dedicated Photoshop Spaces on a prepared Quadra HDA in QEMU.

Run from the repo root. Only the QEMU overlay is writable. Expect four
ordinary Spaces, a 640x480 display and the default 48 MB scheduling policy.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

DESK = "/run/desk/desk.log"
LOG = "/var/log/macbox-app-mac-Photoshop-1.log"


def check(d, label, ok):
    d.step(label, ok)
    if not ok:
        if d.qemu.poll() is None:
            d.screen("failed")
        raise AssertionError(label)


def patch(frame, left, right, top=120, bottom=240):
    width, _, pixels = frame
    return b"".join(pixels[3*(width*y+left):3*(width*y+right)] for y in range(top, bottom))


def vacant_slot(frame):
    # Space 5 is alone on page 2. The second slot is solid rail grey.
    sample = patch(frame, 190, 320, 20, 92)
    return sample == sample[:3] * (len(sample) // 3)


def run(d, expand_x):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    check(d, "Finder visible", d.wait_log(DESK, 'client Finder: window .*"Finder"', 30, 1))
    d.ptr_home()
    d.ptr_to(276, 155)
    finder = d.screen("finder")
    d.sh("desk-app Photoshop >/tmp/applog 2>&1 & true")
    check(d, "Photoshop restored", d.wait_log(LOG, "restore: first idle", 120, 1))
    check(d, "Photoshop palettes visible", d.wait_log(DESK, "app Photoshop: 4 surfaces", 30, 1))
    clients = re.findall(r"client Photoshop \(pid (\d+)\): Mac window", d.desk_log())
    check(d, "Found Photoshop client", clients)
    pid = clients[-1]

    def state(label, nice, buttons):
        # Also check the real thread, so a stale priority line cannot mask
        # a terminated process or a priority change that failed to apply.
        def matches():
            lines = d.sh(f"awk '$2==\"(macbox)\" {{print $19}}' /proc/{pid}/task/{pid}/stat; "
                         f"grep 'MacBox pid {pid} nice ' {DESK} | tail -1").splitlines()
            return (len(lines) == 2 and lines[0] == str(nice) and
                    lines[1].endswith(f"MacBox pid {pid} nice {nice} buttons {buttons}"))

        check(d, f"{label} keeps PID {pid}, nice {nice}, guest button events {buttons}",
              d.wait_for(matches, 12, .5))
        return d.screen(label)

    # Avoid the cursor, clock and Dock. Integrated Photoshop has the
    # toolbox at the left and Finder wallpaper between the palettes.
    tools = patch(finder, 8, 52)
    wallpaper = patch(finder, 135, 235)
    integrated = state("integrated", -2, 0)
    check(d, "Palettes over Finder", patch(integrated, 8, 52) != tools and
          patch(integrated, 135, 235) == wallpaper)
    d.key("ctrl-meta_l-f", 1)
    full = state("dedicated", -2, 0)
    guest = patch(full, 135, 235)
    check(d, "Dedicated Space covers the wallpaper", guest != wallpaper)
    d.key("f9", 1)
    overview = state("overview", 15, 0)
    check(d, "Overview covers the Mac menu", patch(overview, 35, 245, 2, 18) !=
          patch(full, 35, 245, 2, 18))
    check(d, "Overview opens on page 2", vacant_slot(overview))
    d.key("ctrl-1", 1)
    desktop = state("desktop", 15, 0)
    check(d, "Space 1 has no Photoshop palettes", patch(desktop, 8, 52) == tools)
    d.key("ctrl-5", 1)
    check(d, "Ctrl+5 restores the same guest display", patch(state("returned", -2, 0), 135, 235) == guest)

    # Exercise the native control as well. Overview starts on the page
    # containing Space 5. Show the previous four before choosing Space 1.
    d.key("ctrl-meta_l-f", 1)
    check(d, "Shortcut restores integration", patch(state("collapsed", -2, 0), 135, 235) == wallpaper)
    d.click(expand_x, 9)
    check(d, "Menu-bar control expands Photoshop", patch(state("expanded", -2, 0), 135, 235) == guest)
    d.key("f9", 1)
    second = state("second-page", 15, 0)
    d.key("pgup", 1)
    first = d.screen("first-page")
    check(d, "Page Up shows the ordinary Spaces", vacant_slot(second) and not vacant_slot(first))
    d.click(125, 42)
    check(d, "Overview selects Space 1", patch(state("selected", 15, 0), 8, 52) == tools)
    d.key("ctrl-5", 1)
    state("resumed", -2, 0)

    # The first click seen by the guest must be this real File menu press.
    d.ptr_to(48, 10)
    d.press()
    try:
        check(d, "Photoshop menu opens after returning", d.wait_for(
            lambda: re.findall(r"app Photoshop: (\d+) surfaces", d.desk_log())[-1:] == ["5"], 15, .5))
        d.screen("file")
    finally:
        d.release()
    # Both active modes use nice -2. Take a trip through Overview for
    # a fresh priority log line with the real guest button count.
    d.key("f9", 1)
    state("after-click", 15, 2)
    d.key("esc", 1)
    state("returned-after-click", -2, 2)
    d.key("ctrl-meta_l-f", 1)
    check(d, "Final shortcut restores integration", patch(state("reintegrated", -2, 2), 135, 235) == wallpaper)
    d.key("meta_l-q", 1)
    check(d, "Original guest quit normally", d.wait_log(LOG, "the Mac was shut down", 60, 1))
    check(d, "No dropped events", d.wait_log(DESK, rf"client Photoshop .*{pid}.*gone, 0 events dropped", 30, 1))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out", default="out/macbox-space-test")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--expand-x", default=527, type=int, help="integrated expansion control centre")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    desk = Desk(args.out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="none", icount="shift=8,sleep=off")
    try:
        run(desk, args.expand_x)
    finally:
        desk.finish()
