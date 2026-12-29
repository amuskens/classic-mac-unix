#!/usr/bin/env python3
"""The Opening dialog in QEMU (docs/desktop.md, "The Opening dialog").

  python3 tools/desktop/launch-progress-test.py [--out out/launch-progress-qemu]
      [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]

Boots `desktop macbox rootshell` on a q800 (muted) with the console Mac's
disk and the app base disk (as tools/appmacs/desktop-test.py), pins the
SimpleText profile first in the Dock and restarts the Finder, then:

  1. clicks SimpleText in the Dock: the dialog is up at the first
     screenshot; one screenshot per picture of it until SimpleText's window
     (first launch: the snapshot Mac's boot, its snapshot, the clone's
     restore)
  2. quits SimpleText and opens it again: a restore only
  3. clicks it again while it runs: no dialog, SimpleText stays in front
  4. desk's log has no error about it

QEMU timings are not a real Mac's. Screenshots and report.txt go to --out.
"""
import argparse, os, subprocess, sys, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk  # noqa: E402
from system753 import disk as system_disk  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/launch-progress-qemu")
ap.add_argument("--disk", default=system_disk("system", "images/system753.dsk"))
ap.add_argument("--base", default=system_disk("minimal", "out/appbase.dsk"))
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--geometry", default="1152x870x8")
a = ap.parse_args()

d = Desk(a.out, [a.disk, a.base], geometry=a.geometry, kernel=a.kernel, initrd=a.initrd)
W, H = d.sw, d.sh_
# launch_progress.h: LP_W x LP_H, bottom centre, 10 above the Dock's place
LX, LY = (W - 320) // 2, H - 47 - 10 - 78


def px(img, x, y):
    w, h, p = img
    i = 3 * (y * w + x)
    return p[i:i + 3]


def dialog(img):
    """the Opening dialog's frame: black outside, white inside, the gray
    or black inner frame"""
    return (all(px(img, x, LY) == b"\0\0\0" for x in range(LX, LX + 320, 16))
            and px(img, LX + 1, LY + 1) == b"\xff\xff\xff" and px(img, LX + 2, LY + 40) == b"\xff\xff\xff")


def save(img, name):
    """the screenshot already taken, as OUT/NAME.png"""
    w, h, p = img
    ppm = f"{d.out}/{name}.ppm"
    with open(ppm, "wb") as f:
        f.write(b"P6\n%d %d\n255\n" % (w, h) + p)
    subprocess.run(["sips", "-s", "format", "png", ppm, "--out", f"{d.out}/{name}.png"], capture_output=True)
    os.unlink(ppm)


def region(img):
    w, h, p = img
    return b"".join(p[3 * (y * w + LX):3 * (y * w + LX + 320)] for y in range(LY, LY + 78))


try:
    up = d.wait_for(lambda: "desktop started for mac" in d.log_text(), 900, 5)
    d.step("the desktop runs", up)
    d.step_done.wait(600)
    time.sleep(20)
    # SimpleText first in the Dock: the Finder reads ~/.dock-pins when it starts
    # (the test's profile: SimpleText's, with the base disk on sdb, as desktop-test.py)
    d.sh("sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText")
    d.sh("printf '/etc/macbox/apps/SimpleText\\n' > /home/mac/.dock-pins; chown mac /home/mac/.dock-pins; "
         "kill $(pidof deskfinder); sleep 2; "
         "su mac -c 'cd; setsid deskfinder </dev/null >/tmp/finder.log 2>&1 &'; sleep 15; pidof deskfinder")
    d.ptr_home()
    img = d.screen("0-desktop")
    # The Dock's left edge, then tile 4 (after Finder, Overview, Terminal, Expedition)
    x0 = next(x for x in range(W) if px(img, x, H - 20) == b"\0\0\0")
    tile = (x0 + 5 + 42 * 4 + 21, H - 23)
    d.note(f"Dock from x {x0}; SimpleText's tile at {tile}")

    def dock_click():
        """reveal the Dock (a window hides it), click the tile, move away"""
        d.ptr_to(tile[0], H - 1)
        time.sleep(1.5)
        d.click(*tile)
        d.ptr_to(W // 2, H // 3)

    def launch(tag, until_s=300):
        """Click the tile; screenshot every picture of the dialog until it goes."""
        dock_click()
        t0 = time.time()
        seen, last, n = [], None, 0
        while time.time() - t0 < until_s:
            img = d.screen()
            if not dialog(img):
                if seen:
                    break
                if time.time() - t0 > 20:
                    break
                continue
            r = region(img)
            if r != last:
                n += 1
                name = f"{tag}-{n:02d}"
                save(img, name)
                seen.append((round(time.time() - t0, 1), name))
                last = r
            time.sleep(1)
        return seen, time.time() - t0

    seen, took = launch("1-first")
    d.note(f"first launch: dialog pictures {seen}, gone after {took:.0f} s")
    d.step("the first launch shows the dialog at once", seen and seen[0][0] < 8)
    d.step("the dialog shows several stages of the first launch", len(seen) >= 3)
    time.sleep(5)
    d.screen("1-first-window")
    d.step("SimpleText's window is up", d.window("SimpleText") is not None)

    d.monitor("sendkey meta_l-q")
    d.wait_for(lambda: d.window("SimpleText") is None, 120, 3)
    time.sleep(5)
    seen, took = launch("2-again")
    d.note(f"second launch: dialog pictures {seen}, gone after {took:.0f} s")
    d.step("the second launch shows the dialog", bool(seen))
    time.sleep(5)
    d.screen("2-again-window")

    # opening it while it runs, from the Dock: its tile selects the window
    dock_click()
    shots = []
    for k in range(3):
        img = d.screen(f"3-running-dock-{k}")
        shots.append(dialog(img))
        time.sleep(1)
    d.step("the Dock: opening a running application shows no dialog", not any(shots))
    d.step("and SimpleText is in front", d.front() == "SimpleText")
    # ...and from the Finder (Go > Applications, select it, File > Open):
    # the Finder announces it, desk brings the window forward, no dialog
    d.click(W - 200, H // 2)		# the desktop: the Finder in front
    time.sleep(2)
    d.key("meta_l-shift-a", 3)
    d.type("SimpleText")
    time.sleep(1)
    d.screen("3-finder-applications")
    d.key("meta_l-o", 0.2)
    shots = []
    for k in range(3):
        img = d.screen(f"3-running-finder-{k}")
        shots.append(dialog(img))
        time.sleep(1)
    d.step("the Finder: opening a running application shows no dialog", not any(shots))
    d.step("and brings SimpleText to the front", d.front() == "SimpleText")

    open(f"{d.out}/macbox-app.log", "w").write(
        d.sh("cat /var/log/macbox-app-mac-SimpleText-*.log | grep -E 'macbox(-app)?: ' | cut -c1-200", timeout=60))
    log = d.desk_log()
    open(f"{d.out}/desk.log", "w").write(log)
    bad = [l for l in log.splitlines() if "launch" in l.lower() and ("refused" in l or "error" in l.lower())]
    d.step("desk's log has no launch errors", not bad, "; ".join(bad[:3]))
finally:
    fails = [n for n, ok in d.results if not ok]
    d.note(f"{len(d.results) - len(fails)}/{len(d.results)} passed" + (f"; failed: {fails}" if fails else ""))
    d.qemu.terminate()
