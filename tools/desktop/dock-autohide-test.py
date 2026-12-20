#!/usr/bin/env python3
"""Check automatic Dock visibility on a disposable 48 MB Quadra desktop.

Run from the repository root with a prepared HDA and its matching kernel.
Desk writes guest changes to a private qcow2 overlay in the output directory.
"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk, white

DESK_LOG = "/run/desk/desk.log"
MAC_LOG = "/var/log/macbox-app-mac-SimpleText-1.log"


def check(d, label, passed):
    d.step(label, passed)
    if not passed:
        if d.qemu.poll() is None:
            d.screen("failed")
        raise AssertionError(label)


def dock(d, name, visible):
    # The white inner border spans the bottom center even when a tile grows
    # on hover. Leave room for the pointer when revealing from the edge.
    def matching_frame():
        frame = d.screen(name)
        w, h, _ = frame
        line = white(frame, w // 2 - 80, w // 2 + 80, h - 2, h - 1)
        if (visible and line > .9) or (not visible and line < .1):
            return frame

    frame = d.wait_for(matching_frame, 10, .2)
    check(d, f"{name} Dock {'visible' if visible else 'hidden'}", frame)
    return frame


def click_terminal(d, frame):
    # The number of pins and minimized windows changes the left edge.
    w, h, pixels = frame
    left = w // 2
    while left > 0:
        i = 3 * ((h - 2) * w + left - 1)
        if pixels[i:i+3] != b"\xff\xff\xff":
            break
        left -= 1
    # The third 42-pixel tile follows Finder and Window Overview.
    d.click(left + 4 + 2 * 42 + 21, h - 23)


def reveal(d, app):
    d.ptr_to(320, 479)
    dock(d, app + "-edge", True)
    d.ptr_to(320, 457)
    dock(d, app + "-hover", True)
    d.ptr_to(320, 240)
    dock(d, app + "-leave", False)


def run(d):
    ready = d.wait_for(lambda: d.qemu.poll() is not None or "mac@copland:~$" in d.log_text(), 150, 1)
    check(d, "Desktop booted", ready and d.qemu.poll() is None)
    check(d, "Finder ready", d.wait_log(DESK_LOG, 'client Finder: window .*"Finder"', 30, 1))
    d.ptr_home()
    dock(d, "desktop", True)
    d.key("meta_l-shift-h")
    check(d, "Home opened", d.wait_log(DESK_LOG, 'client Finder: window .*"Home"', 15, 1))
    dock(d, "home", False)
    d.key("meta_l-w")
    click_terminal(d, dock(d, "home-closed", True))
    check(d, "Terminal launched from Dock", d.wait_log(DESK_LOG, "client Terminal: window", 30, 1))
    dock(d, "terminal", False)
    reveal(d, "terminal")
    d.key("f12")
    dock(d, "always-visible", True)
    d.key("f12")
    dock(d, "automatic", False)
    d.key("ctrl-2")
    dock(d, "empty-space", True)
    d.key("ctrl-1")
    dock(d, "terminal-space", False)
    d.key("meta_l-m")
    click_terminal(d, dock(d, "minimized", True))
    dock(d, "restored", False)

    # Opening another window must dismiss a temporary reveal even if
    # the pointer has not moved away from the Dock.
    d.ptr_to(320, 479)
    dock(d, "before-clock", True)
    d.sh("deskclock >/tmp/clock.log 2>&1 & true")
    check(d, "Clock opened", d.wait_log(DESK_LOG, "client Clock: window", 30, 1))
    dock(d, "two-apps", False)
    d.key("meta_l-w")
    check(d, "Clock closed", d.wait_log(DESK_LOG, "client Clock .*gone", 30, 1))
    dock(d, "terminal-remaining", False)
    d.key("meta_l-w")
    check(d, "Terminal closed", d.wait_log(DESK_LOG, "client Terminal .*gone", 30, 1))
    dock(d, "terminal-closed", True)

    d.ptr_to(320, 457)
    d.sh("desk-app SimpleText >/tmp/simpletext.log 2>&1 & true")
    check(d, "SimpleText restored", d.wait_log(MAC_LOG, "restore: first idle", 150, 1))
    check(d, "SimpleText visible", d.wait_log(MAC_LOG, "sent first active window layout", 30, 1))
    dock(d, "simpletext", False)
    reveal(d, "simpletext")
    # SimpleText keeps its Mac running after closing the last document.
    d.key("meta_l-w")
    check(d, "Last document closed", d.wait_log(DESK_LOG, "app SimpleText: 0 surfaces$", 30, 1))
    dock(d, "no-document", True)
    d.key("meta_l-n")
    dock(d, "new-document", False)
    d.key("meta_l-q")
    check(d, "SimpleText quit", d.wait_log(DESK_LOG, "client SimpleText .*gone", 60, 1))
    dock(d, "simpletext-closed", True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out", default="out/dock-tests/test")
    parser.add_argument("--kernel", default="out/vmlinux")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    desk = Desk(args.out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="none")
    try:
        run(desk)
    finally:
        desk.finish()
