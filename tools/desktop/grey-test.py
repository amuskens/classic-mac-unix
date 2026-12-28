#!/usr/bin/env python3
"""Greys on request (copland.grays), in QEMU q800: the desktop and a full-screen Mac.

    python3 tools/desktop/grey-test.py [--out out/grey-test]
        [--initrd out/initramfs.cpio.gz] [--kernel out/vmlinux]
        [--disk images/system753.dsk]

QEMU's DAFB is a colour screen and macfb names it "DAFB", so no automatic
rule of S05machine applies; the boot word stands in for a grey panel.

  1. desktop at 640x480x4 with copland.grays: S05machine writes
     DESK_GRAYSCALE=1, desk uses its grey ramp, and every pixel of the
     screenshot is grey (R = G = B)
  2. the same without the word: no DESK_GRAYSCALE (the number of
     coloured pixels is recorded)
  3. a full-screen Mac (macbox, no desktop) at 640x480x8 with
     copland.grays: macbox-start passes MACBOX_GRAYS=1, macbox logs the
     switch to Grays with SetDepth result 0, and the Finder screen is grey

Screenshots and report.txt go to OUT. A QEMU run is not a PowerBook.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/grey-test")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--disk", default="images/system753.dsk")
a = ap.parse_args()
failed = []


def coloured(img):
    w, h, px = img
    return sum(1 for i in range(0, len(px), 3)
               if max(px[i:i + 3]) - min(px[i:i + 3]) > 8)


def boot(name, geometry, append, disks=()):
    d = Desk(os.path.join(a.out, name), list(disks), geometry=geometry, ram=128, kernel=a.kernel,
             initrd=a.initrd, append=append + " rootshell nodhcp",
             ethernet="user,restrict=on,model=dp83932")
    d.step("boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1))
    d.serial().sendall(b"\n")
    d.step("serial shell", d.wait_for(lambda: re.search(r"root@copland[-a-z0-9]*:", d.log_text()), 60, 1))
    return d


def desktop(name, word, want_grey):
    d = boot(name, "640x480x4", "desktop " + word)
    try:
        env = d.sh("cat /run/copland/desk.env")
        d.step("desk.env", ("DESK_GRAYSCALE=1" in env) == want_grey, env.strip() or "(empty)")
        time.sleep(8)
        d.step("desk on 4 bpp", "screen 640x480, 4 bpp," in d.desk_log())
        img = d.screen("desktop")
        n = coloured(img)
        if want_grey:
            d.step("screen grey", n == 0, f"{n} coloured pixels")
        else:	# (the default pattern may be grey: a count, not a check)
            d.note(f"control: {n} coloured pixels")
    except Exception as e:
        d.step("harness", False, repr(e))
    finally:
        d.finish()
    failed.extend(f"{name}: {s}" for s, ok in d.results if not ok)


def fullscreen():
    d = boot("fullscreen", "640x480x8", "macbox copland.grays", [a.disk])
    try:
        d.step("desk.env", "DESK_GRAYSCALE=1" in d.sh("cat /run/copland/desk.env"))
        ok = d.wait_log("/var/log/macbox.log", "SetDepth result", 300, 5)
        log = d.sh("grep -E 'grey screen|grays at|color at|screen [0-9]+x' /var/log/macbox.log")
        d.note(log)
        d.step("macbox asked for Grays", "grey screen: the Mac starts in Grays" in log)
        # (at the Mac's own depth: System 7.5.3 may keep 16 colours on the
        # 8 bpp screen, through the shadow)
        d.step("SetDepth to Grays succeeded",
               ok and re.search(r"screen grays at [1248] bpp: SetDepth result 0", log))
        time.sleep(20)
        img = d.screen("finder")
        n = coloured(img)
        d.step("Finder screen grey", n == 0, f"{n} coloured pixels")
    except Exception as e:
        d.step("harness", False, repr(e))
    finally:
        d.finish()
    failed.extend(f"fullscreen: {s}" for s, ok in d.results if not ok)


desktop("desktop-grays", "copland.grays", True)
desktop("desktop-colours", "", False)
fullscreen()
print("failures:", len(failed))
for f in failed:
    print("  FAIL", f)
sys.exit(1 if failed else 0)
