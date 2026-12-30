#!/usr/bin/env python3
"""The app Mac's window shape scan while the Mac computes (video_desk.cpp,
computing_ms; docs/background-wakes.md), in QEMU.

  python3 tools/desktop/scan-computing-test.py [--out out/scan-computing-test]
      [--scan-ms 500] [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]
      [--disk console.dsk] [--base appbase.dsk]

Boots `desktop macbox rootshell showmac` on a q800 (1152x870) with the
Bluebox and the app base disk, as tools/desktop/bluebox-test.py does.
--scan-ms N puts MACBOX_SCAN_COMPUTING_MS=N on the kernel command line
(macbox-app passes it to macbox); 0 leaves it out (macbox's default).
--switch-file creates /etc/macbox/no-computing-scan before the launch
(the Quadra A/B's switch), which means 100 ms.

  1. the Bluebox's window follows a drag of its title bar
  2. SimpleText opens in a MacBox of its own, whose log names the scan
     interval while the Mac computes
  3. its document window follows a drag (the pixels of the window appear
     at the new place, and desk received a new shape)
  4. Command-Q quits SimpleText and its Mac shuts down: the window goes,
     macbox exits, and the input thread's last line (the computing-scan
     count) is in the log, with no hang or crash box. The log's lines
     for each busy stretch ("window shape scan: busy ...") are
     noted, not checked

QEMU only: no figure here is a timing of a real Mac.
"""
import argparse, os, re, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk, finder_in
from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/scan-computing-test")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", default=system_disk("console", "out/across-console.dsk"))
ap.add_argument("--base", default=system_disk("minimal", "out/appbase.dsk"))
ap.add_argument("--scan-ms", type=int, default=0)
ap.add_argument("--switch-file", action="store_true", help="touch /etc/macbox/no-computing-scan first (expects 100 ms)")
a = ap.parse_args()
a.kernel, a.initrd, a.disk, a.base = (os.path.abspath(p) for p in (a.kernel, a.initrd, a.disk, a.base))
a.out = os.path.abspath(a.out)
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

append = "desktop macbox rootshell showmac"
if a.scan_ms:
    append += f" MACBOX_SCAN_COMPUTING_MS={a.scan_ms}"
d = Desk(a.out, [a.disk, a.base], geometry="1152x870x8", kernel=a.kernel, initrd=a.initrd, append=append)
step, note, sh = d.step, d.note, d.sh


def as_mac(cmd, timeout=120):
    return sh("su mac -c " + "'" + cmd.replace("'", "'\\''") + "'", timeout)


def positions():
    """{title: (x, y)} from desk's stats (deskstat -u)"""
    out = sh("deskstat -u", 60)
    return {m.group(2): (int(m.group(3)), int(m.group(4)))
            for m in re.finditer(r'window (\d+) "(.*?)" at (\d+),(\d+)', out)}


def diff_box(p, q, skip):
    """Bounding box of the pixels that differ between two screens, outside
    the menu bar and the rectangles in skip"""
    w, h, a_, b_ = p[0], p[1], p[2], q[2]
    x0 = y0 = 10**9; x1 = y1 = -1
    for y in range(24, h):
        row = y * w * 3
        if a_[row:row + w * 3] == b_[row:row + w * 3]:
            continue
        for x in range(w):
            i = row + x * 3
            if a_[i:i + 3] != b_[i:i + 3] and not any(sx0 <= x < sx1 and sy0 <= y < sy1 for sx0, sy0, sx1, sy1 in skip):
                x0, y0, x1, y1 = min(x0, x), min(y0, y), max(x1, x + 1), max(y1, y + 1)
    return None if x1 < 0 else (x0, y0, x1, y1)


def same_share(p, box, q, dx, dy):
    """Share of the pixels in box on screen p found at box + (dx, dy) on q"""
    w, h = p[0], p[1]
    n = same = 0
    x0, y0, x1, y1 = box
    for y in range(y0, y1):
        for x in range(x0, x1):
            nx, ny = x + dx, y + dy
            if 0 <= nx < w and 0 <= ny < h:
                n += 1
                i, j = (y * w + x) * 3, (ny * w + nx) * 3
                same += p[2][i:i + 3] == q[2][j:j + 3]
    return same / n if n else 0


rc = 1
try:
    t0 = time.time()
    ok = d.wait_for(lambda: "rcS: done" in d.log_text(), 600, 2)
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    if not ok: raise SystemExit(1)
    d.serial().sendall(b"\n"); time.sleep(2)
    note("== setup:\n" + sh(
        "sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText; " +
        ("touch /etc/macbox/no-computing-scan; " if a.switch_file else "") +
        "grep -E '^(disk|extfs|startupapp)' /etc/macbox/apps/SimpleText; ls /etc/macbox/no-computing-scan 2>&1; tr '\\0' '\\n' </proc/1/environ | grep MACBOX_ || true"))

    # 1. the Bluebox follows a drag
    ok = d.wait_for(lambda: d.window("Bluebox"), 300, 5)
    step("the Bluebox's window opens", ok, str(d.windows()))
    if not ok:
        note("== state:\n" + sh("ps w | grep -v ' \\[' ; ls -la /var/log /run/desk; tail -n 30 /var/log/macbox*.log", 60))
        raise SystemExit(1)
    _, x0, y0, w, h, _ = d.window("Bluebox")
    ok = d.wait_for(lambda: finder_in(d.screen(), x0, y0, w), 900, 10)
    step("the Bluebox reaches its Finder", ok, f"{time.time() - t0:.0f} s after power on")
    if not ok: d.screen("fail-bluebox"); raise SystemExit(1)
    time.sleep(5)
    d.ptr_home()
    before = positions().get("Bluebox")
    d.ptr_to(x0 + 150, y0 - 10); d.press(); d.ptr_to(2 + 150, 42 - 10); d.release(); time.sleep(3)
    after = positions().get("Bluebox")
    step("the Bluebox's window follows a drag of its title bar",
         before and after and after != before and abs(after[0] - 2) <= 8 and abs(after[1] - 42) <= 8,
         f"{before} -> {after}")
    bx, by = after or before
    blue = (bx - 4, by - 30, bx + w + 4, by + h + 4)
    d.ptr_to(d.sw - 20, d.sh_ - 20); time.sleep(2)
    shot_a = d.screen("a-before-simpletext")
    nbox = lambda: sh("pgrep -x macbox | wc -l").strip()
    n_before = nbox()

    # 2. SimpleText in a MacBox of its own
    as_mac("DESK_ROUTE=private exec desk-app SimpleText >/tmp/private-launch 2>&1 & true")
    ok = d.wait_for(lambda: d.window("SimpleText"), 300, 5)
    step("SimpleText opens in a MacBox of its own", ok, str(list(d.windows().values())))
    if not ok: raise SystemExit(1)
    log = sh("ls -t /var/log/macbox-app-*SimpleText*.log | head -1").strip()
    ok = d.wait_log(log, "window shape scan every", 120)
    line = sh(f"grep 'window shape scan every' {log}").strip()
    want = 100 if a.switch_file else a.scan_ms if a.scan_ms else 500
    step(f"its log names the scan interval while the Mac computes ({want} ms)",
         ok and f"every {max(100, min(5000, want))} ms" in line, f"{log}: {line!r}")
    # the document window: wait until the screen settles
    box = None
    prev = None
    end = time.time() + 600
    while time.time() < end:
        time.sleep(10)
        cur = d.screen()
        b = diff_box(shot_a, cur, [blue])
        if b and prev and b == prev and b[2] - b[0] >= 100 and b[3] - b[1] >= 60:
            box = b
            break
        prev = b
    shot_b = d.screen("b-simpletext")
    step("SimpleText's document window is drawn", box is not None, f"box {box}")
    if not box: raise SystemExit(1)
    surfaces = lambda: sh("grep -c 'app SimpleText: ' /run/desk/desk.log || true").strip()

    # 3. the document window follows a drag
    s0 = surfaces()
    dx, dy = 160, 120
    tx, ty = box[0] + 60, box[1] + 9
    d.ptr_to(tx, ty); d.press()
    for k in range(1, 5):
        d.ptr_to(tx + dx * k // 4, ty + dy * k // 4)
    time.sleep(1); d.release()
    moved = None
    end = time.time() + 120
    while time.time() < end:
        time.sleep(5)
        shot_c = d.screen()
        share = same_share(shot_b, box, shot_c, dx, dy)
        if share >= 0.9:
            moved = share
            break
    d.screen("c-dragged")
    s1 = surfaces()
    step("the document window follows a drag (its pixels at the new place, a new shape in desk)",
         moved is not None and s1 != s0,
         f"share at +{dx},+{dy}: {moved if moved is not None else share:.3f}; shape messages {s0} -> {s1}")
    d.ptr_to(d.sw - 20, d.sh_ - 20); time.sleep(3)

    # 4. Command-Q: the Mac shuts down cleanly
    d.ptr_to(box[0] + dx + 60, box[1] + dy + 40); d.click(box[0] + dx + 60, box[1] + dy + 40)
    tq = time.time()
    d.key("meta_l-q", 1)
    gone = d.wait_for(lambda: not d.window("SimpleText"), 300, 2)
    t_gone = time.time() - tq
    left = d.wait_for(lambda: nbox() == n_before, 120, 2)
    tail = sh(f"tail -25 {log}")
    last = sh(f"grep 'window shape scan: .* long waits while' {log}").strip()
    stretches = sh(f"grep 'window shape scan: busy' {log} || true").strip()
    bad = sh(f"grep -E \"not responding|no progress|crash|exception vector\" {log} | grep -v 'not a crash' || true").strip()
    step("Command-Q quits SimpleText: its window goes, macbox exits, the input thread ends normally",
         gone and left and "long waits while the Mac computed" in last and not bad,
         f"window gone {t_gone:.0f} s after Command-Q (QEMU); macbox processes {n_before} -> {nbox()}; {last!r}; bad lines {bad!r}")
    note("== busy stretches (one line each, a second or more):\n" + (stretches or "(none)"))
    note("== app Mac log (tail):\n" + tail)
    rc = 0 if all(ok for _, ok in d.results) else 1
finally:
    d.finish()
sys.exit(rc)
