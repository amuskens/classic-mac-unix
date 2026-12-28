#!/usr/bin/env python3
"""The native desktop at every frame buffer depth QEMU's q800 offers.

    python3 tools/desktop/depth-test.py [--out out/desktop-depths]
        [--initrd out/initramfs.cpio.gz] [--kernel out/vmlinux]
        [--ram 64] [GEOMETRY ...]

GEOMETRY is WxHxBPP; the default list is 640x480 at 1, 2, 4, 8 and 24 bpp,
800x600 at 24 and 1152x870 at 8. q800's DAFB has no 16 bpp mode and no
1152x870 mode above 8 bpp, and its 24 bpp mode is 32 bits per pixel in
memory (4096-byte rows at 640x480), like Millions on a NuBus card. The
16 bpp paths are covered by the host tests (test_display, test_render). Each
one boots `desktop rootshell nodhcp` without a Mac disk and checks, from
the root serial console and QEMU screenshots:

  1. desk starts and reports the screen's size and depth
  2. the menu bar shows black text on white, and the desktop below it
     is drawn (not one colour)
  3. the Apple menu changes the screen, and the Displays panel opens
     (screenshots to look at: the panel names the desktop's depth)
  4. memory: MemTotal, MemAvailable and desk's VmRSS, written to the
     report for comparison with another build

Screenshots and report.txt go to OUT/GEOMETRY. QEMU timings and memory
figures are not real-Mac measurements, and QEMU's DAFB always has a
palette writer, so the static-palette paths are not covered here.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/desktop-depths")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--ram", type=int, default=64)
ap.add_argument("geometry", nargs="*",
                default=["640x480x1", "640x480x2", "640x480x4", "640x480x8", "640x480x24",
                         "800x600x24", "1152x870x8"])
a = ap.parse_args()

failed = []
# the server's pid (the desktop's clients are the same binary, also "desk")
DESK = "$(ps -o pid,args | awk '$2 == \"/usr/bin/desk\" { print $1; exit }')"


def colours(img, w, x0, x1, y0, y1):
    seen = set()
    for y in range(y0, y1):
        row = img[3 * (y * w + x0):3 * (y * w + x1)]
        for i in range(0, len(row), 3):
            seen.add(row[i:i + 3])
    return seen


def memory(d, label):
    mem = d.sh("grep -E '^(MemTotal|MemAvailable):' /proc/meminfo; "
               "grep -E '^(VmRSS|VmSize):' /proc/" + DESK + "/status")
    figures = dict(re.findall(r"(\w+):\s+(\d+) kB", mem))
    d.note(f"memory {label}: " + ", ".join(f"{k} {v} KB" for k, v in figures.items()))
    return figures


def run(geometry):
    w, h, bpp = (int(v) for v in geometry.split("x"))
    d = Desk(os.path.join(a.out, geometry), [], geometry=geometry, ram=a.ram, kernel=a.kernel,
             initrd=a.initrd, append="desktop rootshell nodhcp",
             ethernet="user,restrict=on,model=dp83932")
    try:
        d.step("boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1))
        d.serial().sendall(b"\n")
        d.step("serial shell", d.wait_for(lambda: re.search(r"root@copland[-a-z0-9]*:", d.log_text()), 60, 1))
        time.sleep(5)
        log = d.desk_log()
        d.step("desk reports the screen", f"screen {w}x{h}, {bpp} bpp," in log,
               (re.search(r"screen \d+x\d+, \d+ bpp, \d+ bytes/row", log) or [""])[0])
        d.step("desk running", d.sh("echo " + DESK).strip().isdigit())
        sw, sh, img = d.screen("desktop")
        bar = colours(img, sw, 0, sw, 0, 19)
        d.step("menu bar has black and white", (0, 0, 0) in {tuple(c) for c in bar} and
               (255, 255, 255) in {tuple(c) for c in bar}, f"{len(bar)} colours")
        below = colours(img, sw, 0, sw, 40, sh - 40)
        d.step("desktop drawn below the menu bar", len(below) >= 2, f"{len(below)} colours")
        memory(d, "desktop up")
        d.ptr_home()
        d.ptr_to(15, 10)
        d.press()
        time.sleep(1)
        _, _, menu = d.screen("apple-menu")
        d.step("Apple menu drawn", menu != img)
        d.ptr_to(90, 60)
        d.ptr_to(205, 60)
        d.release()
        d.key("esc")
        time.sleep(1)
        d.point_to_panel("Displays")
        d.release()
        time.sleep(2)
        d.screen("displays")
        log = d.desk_log()
        front = d.front()
        d.step("Displays panel opens", front == "Displays", f"front window {front!r}")
        memory(d, "Displays open")
        d.note("desk log screen lines: " + "; ".join(l for l in log.splitlines()
                                                     if "screen" in l or "palette" in l)[:600])
    except Exception as e:
        d.step("harness", False, repr(e))
    finally:
        d.finish()
    failed.extend(f"{geometry}: {n}" for n, ok in d.results if not ok)


for g in a.geometry:
    run(g)
print("failures:", len(failed))
for f in failed:
    print("  FAIL", f)
sys.exit(1 if failed else 0)
