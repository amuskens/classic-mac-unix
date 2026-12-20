#!/usr/bin/env python3
"""Check arrow alignment at Photoshop restore, across surfaces and under motion.

Use --aligned to pace the guest clock for approximate host-time comparisons.
Default fast mode is for checking positions, not hardware latency.
"""
import argparse
from pathlib import Path
import re
import socket
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

TOOLS = (18, 132)
WALLPAPER = (276, 155)


def check(d, label, ok):
    d.step(label, ok)
    if not ok:
        raise AssertionError(label)


def arrows(pixels):
    # The native and Mac arrows start with four black runs of length 1–4
    # bordered by white. At row 8 the native arrow is wider. Scan the entire
    # frame so a second arrow frozen elsewhere also fails the test.
    white, black = b"\xff"*3, b"\0"*3
    spots = []
    pos = -1
    while True:
        pos = pixels.find(white + black + white, pos + 1)
        if pos < 0:
            return spots
        if pos % 3 or not all(pixels.startswith(white + black*(r+1) + white, pos + 1920*r)
                              for r in (1, 2, 3)):
            continue
        for width, source in ((5, "guest"), (9, "native")):
            if pixels.startswith(white + black*width + white, pos + 1920*8):
                spots.append((source, pos//3 % 640 + 1, pos//1920))


def sweep(d):
    # Five passes along the same tool strip keep the pointer entirely
    # on Photoshop. Use one monitor connection and sample after the last move.
    with socket.socket(socket.AF_UNIX) as monitor:
        monitor.settimeout(3)
        monitor.connect(d.mon)
        due = time.monotonic()
        for turn in range(5):
            for _ in range(40):
                last = time.monotonic()
                monitor.sendall(b"mouse_move 0 -3\n" if turn % 2 else b"mouse_move 0 3\n")
                monitor.recv(16384)
                due += 1/60
                time.sleep(max(0, due - time.monotonic()))
        d.ptr[:] = [18, 252]
        ppm = Path(d.out) / "sample.ppm"
        for delay in (20, 50, 100, 200, 400, 800, 1600, 2500):
            time.sleep(max(0, last + delay/1000 - time.monotonic()))
            monitor.sendall(f'screendump "{ppm}"\ninfo status\n'.encode())
            reply = b""
            while b"VM status: running" not in reply:
                chunk = monitor.recv(16384)
                if not chunk:
                    raise EOFError("QEMU monitor closed")
                reply = reply[-32:] + chunk
            elapsed = (time.monotonic() - last)*1000
            raw = ppm.read_bytes()
            ppm.unlink()
            header = re.match(rb"P6\s+640\s+480\s+255\s", raw)
            if not header or len(raw) != header.end() + 640*480*3:
                raise RuntimeError("Incomplete 640x480 QEMU sample")
            d.note(f"Expected (18,252) at +{elapsed:.0f} host ms, found {arrows(raw[header.end():])}")


def document(d):
    # This patch of wallpaper lies under the document title and frame,
    # clear of the File menu and the cursor. Don't check cursor ownership
    # on Cmd-W until the original desktop pixels are actually back.
    def title(frame):
        return b"".join(frame[3*(640*y+300):3*(640*y+400)] for y in range(24, 39))

    wallpaper = title(d.screen()[2])
    d.key("meta_l-n", 1)
    d.screen("new")
    d.key("ret", 1)

    def canvas(pixels):
        return b"".join(pixels[3*(640*y+90):3*(640*y+400)] for y in range(60, 300))

    # Photoshop clears the window to white *before* showing the
    # checkerboard and composing the RGB image. The pointer is still on
    # File. Wait for the busy watch to turn back into the guest arrow
    # before starting the motion checks, especially with paced QEMU.
    def ready():
        frame = d.screen()[2]
        return (title(frame) != wallpaper and canvas(frame) == b"\xff"*(310*240*3)
                and arrows(frame) == [("guest", 48, 10)])

    check(d, "Blank document ready", d.wait_for(ready, 45, 0.5))
    for label, x, y in (("canvas", 180, 130), ("canvas2", 240, 160), ("canvas3", 180, 130)):
        d.ptr_to(x, y)
        frame = d.screen(label)[2]
        # A 15x15 black crosshair centered on the marquee tool's hotspot.
        points = {(x+i, y) for i in range(-7, 8)} | {(x, y+i) for i in range(-7, 8)}
        expected = bytearray(b"\xff"*(310*240*3))
        for px, py in points:
            offset = 3*((py-60)*310+px-90)
            expected[offset:offset+3] = b"\0"*3
        d.step(f"{label} crosshair at {x},{y}", canvas(frame) == expected and not arrows(frame))
    d.key("meta_l-w", 1)
    check(d, "Document closed", d.wait_for(
        lambda: title(d.screen()[2]) == wallpaper, 20, 0.5))
    d.step("Native arrow replaces crosshair after close",
           arrows(d.screen("closed")[2]) == [("native", 180, 130)])


def run(d, start, canvas):
    def observe(label, expected, source):
        pixels = d.screen(label)[2]
        spots = arrows(pixels)
        d.step(label, spots == [(source, *expected)], f"expected {source} {expected}, found {spots}")
        return pixels

    def layer_edge(pixels):
        return b"".join(pixels[3*(640*y+430):3*(640*y+446)] for y in range(387, 408))

    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 120, 1))
    d.ptr_home()
    d.ptr_to(*start)
    observe("finder", start, "native")
    d.sh("desk-app Photoshop >/tmp/applog 2>&1 & true")
    log = "/var/log/macbox-app-mac-Photoshop-1.log"
    check(d, "Photoshop restored", d.wait_log(log, "restore: first idle", 120, 1))
    check(d, "Photoshop visible", d.wait_log("/run/desk/desk.log", "app Photoshop: 4 surfaces", 30, 1))
    source = "native" if start == WALLPAPER else "guest"
    observe("startup", start, source)
    time.sleep(1)
    observe("settled", start, source)
    for label, point in (("native", WALLPAPER), ("tools", (18, 174)), ("tools2", TOOLS)):
        d.ptr_to(*point)
        observe(label, point, "native" if point == WALLPAPER else "guest")
    sweep(d)
    clean = layer_edge(observe("after-motion", tuple(d.ptr), "guest"))
    # Exit the Layers palette by just one pixel, then move farther into
    # Finder. A clipped arrow at the palette edge can evade arrows().
    for label, point, owner in (("right", (532, 390), "guest"), ("edge", (429, 390), "native"),
                                ("native2", WALLPAPER, "native"), ("menu", (48, 10), "guest")):
        d.ptr_to(*point)
        pixels = observe(label, point, owner)
        if label == "native2":
            d.step("No cursor fragments remain over Layers", layer_edge(pixels) == clean)
    d.press()
    try:
        observe("file", (48, 10), "guest")
        log = d.desk_log()
        d.step("File press at 48,10 opened Photoshop's menu",
               "button 0 down at 48,10" in log and "app Photoshop: 5 surfaces" in log)
    finally:
        d.release()
    if canvas:
        document(d)
    d.key("meta_l-q", 1)
    check(d, "Photoshop quit normally", d.wait_log("/run/desk/desk.log", r"client Photoshop .*gone, 0 events dropped", 60, 1))
    failed = [label for label, passed in d.results if not passed]
    if failed:
        raise AssertionError(f"Pointer mismatches: {failed}")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out", default="out/photoshop-pointer/test")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--wallpaper", action="store_true", help="park pointer off Photoshop at launch")
    parser.add_argument("--aligned", action="store_true", help="pace QEMU for approximate motion timings")
    parser.add_argument("--document", action="store_true", help="also move over an unsaved blank document")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    desk = Desk(args.out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="none",
                icount="shift=8,align=on,sleep=on" if args.aligned else "shift=8,sleep=off")
    try:
        run(desk, WALLPAPER if args.wallpaper else TOOLS, args.document)
    finally:
        desk.finish()
