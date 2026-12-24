#!/usr/bin/env python3
"""Run the SDK's example application under the desktop on a QEMU Quadra.

Run from the repository root after building the SDK and the example
(docs/sdk.md). The example, installed with "make install DESTDIR=STAGE",
and the desk built with it are added to the initramfs as a second archive,
so no image has to be rebuilt:

  tools/desktop/sdk-test.py --tree STAGE --add usr/bin/desk=PATH/desk

The example starts from the Apple menu, then opens a document from Finder.
"""
import argparse
import gzip
import os
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

DESK_LOG = "/run/desk/desk.log"
W, H = 260, 112  # the example's window contents


def newc(files):
    """A cpio archive (newc) of {path in the guest: local file or directory},
    all root's: files keep their permissions, directories are 0755."""
    out = b""
    for ino, (name, data) in enumerate([*files.items(), ("TRAILER!!!", None)], 1):
        folder = data is not None and Path(data).is_dir()
        body = Path(data).read_bytes() if data and not folder else b""
        mode = 0o040755 if folder else 0o100000 | Path(data).stat().st_mode & 0o777 if data else 0
        fields = (ino, mode, 0, 0, 1, 0, len(body), 0, 0, 0, 0, len(name) + 1, 0)
        head = b"070701" + b"".join(b"%08X" % v for v in fields) + name.encode() + b"\0"
        out += head + b"\0" * (-len(head) % 4) + body + b"\0" * (-len(body) % 4)
    return out


def changed(a, b, x0, y0, w, h):
    """Pixels that differ between two screens inside a rectangle."""
    width = a[0]
    return sum(a[2][(y * width + x) * 3:(y * width + x) * 3 + 3] != b[2][(y * width + x) * 3:(y * width + x) * 3 + 3]
               for y in range(y0, y0 + h) for x in range(x0, x0 + w))


def menu_title(img):
    """The left edge of the first menu title after Edit, from a screen:
    the menu titles are dark text separated by gaps of a dozen columns."""
    width, _, px = img
    def dark(x):
        return any(sum(px[(y * width + x) * 3:(y * width + x) * 3 + 3]) < 200 for y in range(4, 16))
    words, gap, x = [], 99, 4
    while x < 400 and len(words) < 4:   # emblem, File, Edit, the next title
        if dark(x):
            if gap >= 8:
                words.append(x)
            gap = 0
        else:
            gap += 1
        x += 1
    return words[3] if len(words) == 4 else None


def tree(stage):
    """{path in the guest: local path} for everything below a staging root."""
    root = Path(stage)
    return {str(p.relative_to(root)): str(p) for p in sorted(root.rglob("*"))}


def windows(d):
    return d.sh(f"grep -c 'client Hello: window' {DESK_LOG}").strip()


def run(d):
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1), "the desktop did not start"
    d.serial().sendall(b"\n")
    d.step("Finder ready", d.wait_log(DESK_LOG, 'client Finder: window', 60, 1))
    d.sh("sleep 2")
    before = d.screen("before")
    # The Apple menu: About, a line, Control Panels, the two Recent
    # submenus, a line, Terminal, Expedition, Clock, then the registered
    # applications, 16 pixels a row below the 20-pixel menu bar.
    d.ptr_home()
    d.ptr_to(13, 10)
    d.press()
    d.ptr_to(70, 20 + 9 * 16 + 8)
    d.screen("apple-menu")
    d.release()
    d.step("Hello starts from the Apple menu", d.wait_log(DESK_LOG, 'client Hello: window', 30, 1))
    line = d.sh(f"grep 'client Hello: window' {DESK_LOG}")
    d.note(line.strip())
    m = re.search(r"at (\d+),(\d+)", line)
    x, y = int(m.group(1)), int(m.group(2))
    shown = d.screen("hello")
    d.step("The greeting is drawn", changed(before, shown, x + 16, y + 14, 200, 18) > 100)
    d.ptr_home()
    d.click(x + 24, y + 52)
    ticked = d.screen("time")
    d.step("The checkbox takes a click", changed(shown, ticked, x + 16, y + 44, 18, 18) > 0)
    d.step("The text changed to the time", changed(shown, ticked, x + 16, y + 14, 200, 18) > 50)
    time.sleep(3)
    later = d.screen("time-later")
    d.step("The time advances by itself", changed(ticked, later, x + 16, y + 14, 200, 18) > 0)
    d.key("meta_l-t")
    hidden = d.screen("command-t")
    d.step("Command-T hides the time again", changed(shown, hidden, x + 16, y + 14, 200, 18) == 0
           and changed(later, hidden, x + 16, y + 14, 200, 18) > 50)
    title = menu_title(hidden)
    d.note(f"Clock menu title at x={title}")
    d.step("The Clock menu follows Edit", title is not None)
    if title is not None:
        d.ptr_to(title + 6, 10)
        d.press()
        d.ptr_to(title + 30, 28)
        d.screen("clock-menu")
        d.release()
        time.sleep(1)
        picked = d.screen("menu-picked")
        d.step("Clock > Show the Time shows the time", changed(hidden, picked, x + 16, y + 14, 200, 18) > 50)
    d.click(x + W - 50, y + H - 24)
    d.step("Quit closes the application", d.wait_log(DESK_LOG, 'client Hello .*gone', 30, 1))
    d.screen("after")
    # A document it declares (open .hello) opens with it by default.
    d.sh("su mac -c 'mkdir -p ~/Documents && echo hi > ~/Documents/notes.hello' && echo ok")
    d.key("meta_l-shift-g")
    time.sleep(1)
    d.type("/home/mac/Documents")
    d.key("ret")
    time.sleep(3)
    d.type("notes")
    time.sleep(1)
    d.screen("documents")
    d.key("meta_l-o")
    ok = d.wait_for(lambda: windows(d) == "2", 30, 1)
    d.step("Finder opens notes.hello with Hello", ok)
    if not ok:
        raise SystemExit(1)
    time.sleep(2)
    opened = d.screen("document")
    line = d.sh(f"grep 'client Hello: window' {DESK_LOG} | tail -1")
    m = re.search(r"at (\d+),(\d+)", line)
    x, y = int(m.group(1)), int(m.group(2))
    d.step("Its greeting names the document", changed(shown, opened, x + 16, y + 14, 200, 18) > 50)
    d.click(x + W - 50, y + H - 24)
    d.wait_log(DESK_LOG, 'client Hello .*gone', 30, 1)
    # Applications and the Dock list it with its icon (checked by eye).
    d.key("meta_l-shift-a")
    time.sleep(3)
    d.screen("applications")
    if not all(ok for _, ok in d.results):
        raise SystemExit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--tree", required=True, metavar="STAGE", help="make install's DESTDIR")
    parser.add_argument("--add", action="append", default=[], metavar="GUEST=LOCAL")
    parser.add_argument("--out", default="out/sdk-test")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    initrd = os.path.join(args.out, "initramfs.cpio.gz")
    with open(initrd, "wb") as f:
        f.write(Path(args.initrd).read_bytes())
        f.write(gzip.compress(newc({**tree(args.tree), **dict(a.split("=", 1) for a in args.add)})))
    desk = Desk(args.out, [], geometry="640x480x8", ram=48, kernel=args.kernel, initrd=initrd,
                append="desktop rootshell")
    try:
        run(desk)
    finally:
        desk.finish()
