#!/usr/bin/env python3
"""Exercise the ADB numeric keypad on a disposable 48 MB Quadra desktop.

Run from the repository root with a prepared HDA and its matching kernel.
QEMU's q800 maps kp_equals to ADB 0x51 and num_lock to Clear (0x47).
The localized kp_comma key is ignored by QEMU 11.1.2's ADB keyboard.
"""
import argparse
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

DESK_LOG = "/run/desk/desk.log"
TEXT = "0123456789+-*/.="
KEYS = {"+": "add", "-": "subtract", "*": "multiply", "/": "divide",
        ".": "decimal", "=": "equals", "\n": "enter"}


def keypad(d, text):
    for ch in text:
        d.key("kp_" + KEYS.get(ch, ch))


def require(d, label, passed):
    d.step(label, passed)
    if not passed:
        if d.qemu.poll() is None:
            d.screen("failed")
        raise AssertionError(label)


def finder(d):
    require(d, "Finder ready", d.wait_log(DESK_LOG, 'client Finder: window .*"Finder"', 30, 1))
    # wm_key ignores input for the first 1.5 guest seconds of the splash.
    d.sh("sleep 2")
    d.key("meta_l-shift-h", .7)
    require(d, "Home opened", d.wait_log(DESK_LOG, 'client Finder: window .*"Home"', 10, 1))
    d.key("meta_l-n")
    d.type("keypad")
    d.key("ret", .7)
    require(d, "Finder created a selected folder", d.sh("test -d ~/keypad && echo ok").strip() == "ok")
    keypad(d, "\n610.2\n")
    d.screen("finder")
    d.step("Keypad Enter starts and confirms Finder rename",
           d.sh("test -d ~/610.2 && test ! -e ~/keypad && echo ok").strip() == "ok")
    d.key("esc")
    # Go to Folder has its own event handler. Use a separate target so this
    # check can identify an independent failure even when rename is broken.
    require(d, "Go to Folder target ready", d.sh("mkdir ~/610 && echo ok").strip() == "ok")
    d.key("meta_l-shift-g", .7)
    keypad(d, "610\n")
    d.screen("go-to-folder")
    d.step("Go to Folder accepts keypad digits and Enter",
           d.wait_log(DESK_LOG, 'client Finder: window .*"610"', 5, 1))
    d.key("meta_l-w")
    d.key("meta_l-w")


def terminal(d):
    d.sh("deskterm >/tmp/termlog 2>&1 & true")
    require(d, "Terminal opened", d.wait_log(DESK_LOG, "client Terminal: window", 30, 1))
    # Capture the PTY's cooked input. The first line must work on boot,
    # before Clear is pressed. Clear sends Ctrl-L and leaves digits enabled.
    d.type("cat")
    d.key("shift-dot")
    d.type("/tmp/keypad")
    d.key("ret")
    require(d, "Terminal recording", d.sh("test -f /tmp/keypad && echo ok").strip() == "ok")
    keypad(d, TEXT + "\n")
    d.key("num_lock")
    keypad(d, "42\n")
    d.screen("terminal")
    first, enter, second = d.sh("cat /tmp/keypad").partition("\n")
    d.step("Terminal digits, operators, decimal, equals and Enter",
           first == TEXT and enter == "\n", repr(first + enter))
    d.step("Clear sends Ctrl-L and keeps numeric entry enabled", second == "\f42\n", repr(second))
    d.key("meta_l-w")
    require(d, "Terminal closed", d.wait_log(DESK_LOG, "client Terminal .*gone", 30, 1))


def simpletext(d):
    d.sh("desk-app SimpleText >/tmp/stlog 2>&1 & true")
    log = "/var/log/macbox-app-mac-SimpleText-1.log"
    require(d, "SimpleText ready", d.wait_log(log, "sent first active window layout", 150, 1))
    d.key("meta_l-a", .7)
    keypad(d, TEXT + "\n2")
    d.screen("simpletext")
    d.key("meta_l-a", .7)
    d.key("meta_l-c", .7)
    require(d, "SimpleText copied the document", d.wait_log(DESK_LOG, "clipboard .* set by SimpleText", 15, 1))
    # Classic Mac OS distinguishes keypad Enter (0x03) from Return (0x0d).
    actual = d.sh("macpaste --desk")
    d.step("SimpleText receives raw keypad keys including Enter", actual == TEXT + "\x03" + "2", repr(actual))


def run(d):
    require(d, "Desktop booted", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    require(d, "ADB keyboard attached", "(ADB keyboard)" in d.desk_log())
    finder(d)
    terminal(d)
    simpletext(d)
    if not all(passed for _, passed in d.results):
        raise SystemExit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out", default="out/keypad-tests/test")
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
