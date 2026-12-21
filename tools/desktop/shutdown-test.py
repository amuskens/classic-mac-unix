"""Test Special > Shut Down in a disposable Quadra VM.

Run after scripts/build.sh with python3 tools/desktop/shutdown-test.py.
For the manual-switch case, also run
KERNEL_EXTRA=tools/desktop/manual-power scripts/build.sh
python3 tools/desktop/shutdown-test.py --manual
"""
import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser()
parser.add_argument("--manual", action="store_true")
manual = parser.parse_args().manual
kernel = "out/vmlinux-test" if manual else "out/vmlinux"
d = Desk("out/shutdown-" + ("manual" if manual else "auto"), [], ram=96,
         geometry="800x600x8", kernel=kernel, append="desktop rootshell nodhcp")


def check_screen(name):
    w, h, pixels = d.screen(name)
    # The desktop and console must be gone. Only the emblem and central
    # status line (later the double-framed power-off card) should remain.
    row = w * 3
    white = b"\xff" * row
    for y in range(h):
        line = pixels[y*row:(y+1)*row]
        if 188 <= y < 253:
            assert line[:366*3] == white[:366*3] and line[434*3:] == white[434*3:]
        elif 272 <= y < 328:
            assert line[:220*3] == white[:220*3] and line[580*3:] == white[580*3:]
        else:
            assert line == white, (name, y)
    assert pixels[200*row:240*row] != white * 40
    assert pixels[296*row:304*row] != white * 8
    frame = pixels[272*row+220*3:272*row+580*3]
    assert frame == (b"\x00" if name == "safe" else b"\xff") * (360*3)


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, .25)
    time.sleep(3)
    d.ptr_home()
    d.ptr_to(266, 10)
    d.press()
    # Finder's Special menu (desktop/src/wm.c): Shut Down is item 10 of 11,
    # each item ITEM_H = 16 high below the 20-pixel menu bar.
    d.ptr_to(266, 20 + 10 * 16 + 8)
    d.release()
    assert d.wait_for(lambda: "Sent SIGTERM" in d.log_text(), 20, .05)
    check_screen("waiting")
    if manual:
        assert d.wait_for(lambda: "It is now safe" in d.log_text(), 12, .1)
        check_screen("safe")
    else:
        assert d.qemu.wait(12) == 0
        assert "Power down" in d.log_text()
    print("PASS", d.out)
finally:
    if d.qemu.poll() is None:
        d.qemu.terminate()
        d.qemu.wait(10)
    d.cleanup()
