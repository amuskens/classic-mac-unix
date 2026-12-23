#!/usr/bin/env python3
"""Run the SDK's example application under the desktop on a QEMU Quadra.

Run from the repository root after building the SDK and the example
(docs/sdk.md). The example, and the desk built with it, are added to the
initramfs as a second archive, so no image has to be rebuilt:

  tools/desktop/sdk-test.py --add usr/bin/hello=PATH/hello --add usr/bin/desk=PATH/desk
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
    """A cpio archive (newc) of {path in the guest: local file}, mode 0755."""
    out = b""
    for ino, (name, data) in enumerate([*files.items(), ("TRAILER!!!", None)], 1):
        body = Path(data).read_bytes() if data else b""
        fields = (ino, 0o100755 if data else 0, 0, 0, 1, 0, len(body), 0, 0, 0, 0, len(name) + 1, 0)
        head = b"070701" + b"".join(b"%08X" % v for v in fields) + name.encode() + b"\0"
        out += head + b"\0" * (-len(head) % 4) + body + b"\0" * (-len(body) % 4)
    return out


def changed(a, b, x0, y0, w, h):
    """Pixels that differ between two screens inside a rectangle."""
    width = a[0]
    return sum(a[2][(y * width + x) * 3:(y * width + x) * 3 + 3] != b[2][(y * width + x) * 3:(y * width + x) * 3 + 3]
               for y in range(y0, y0 + h) for x in range(x0, x0 + w))


def run(d):
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1), "the desktop did not start"
    d.serial().sendall(b"\n")
    d.step("Finder ready", d.wait_log(DESK_LOG, 'client Finder: window', 60, 1))
    d.sh("sleep 2")
    before = d.screen("before")
    d.sh("hello >/tmp/hello.log 2>&1 & true")
    d.step("Hello opened a window", d.wait_log(DESK_LOG, 'client Hello: window', 30, 1))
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
    d.click(x + W - 50, y + H - 24)
    d.step("Quit closes the application", d.wait_log(DESK_LOG, 'client Hello .*gone', 30, 1))
    d.step("It exited with status 0 and wrote nothing", d.sh("wait; cat /tmp/hello.log").strip() == "")
    d.screen("after")
    if not all(ok for _, ok in d.results):
        raise SystemExit(1)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--add", action="append", required=True, metavar="GUEST=LOCAL")
    parser.add_argument("--out", default="out/sdk-test")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)
    initrd = os.path.join(args.out, "initramfs.cpio.gz")
    with open(initrd, "wb") as f:
        f.write(Path(args.initrd).read_bytes())
        f.write(gzip.compress(newc(dict(a.split("=", 1) for a in args.add))))
    desk = Desk(args.out, [], geometry="640x480x8", ram=48, kernel=args.kernel, initrd=initrd,
                append="desktop rootshell")
    try:
        run(desk)
    finally:
        desk.finish()
