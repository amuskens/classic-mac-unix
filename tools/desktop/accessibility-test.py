"""Finder text size and screen magnification on a disposable QEMU desktop."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/accessibility-test", [], geometry="640x480x8", append="desktop rootshell")


def size():
    return d.sh("cat /home/mac/.finder-text-size").strip()


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, .5)
    d.serial().sendall(b"\n")
    time.sleep(2)
    d.ptr_home()
    d.ptr_to(13, 10)
    d.press()
    for x, y in [(70, 60), (205, 60), (245, 156)]:
        d.ptr_to(x, y)
    d.release()
    time.sleep(.6)
    assert '"Accessibility" 388x228' in d.desk_log()
    d.click(315, 185)
    assert size() == '3'
    d.screen("medium")
    d.key("left")
    assert size() == '2'
    d.key("right")
    assert size() == '3'
    d.click(450, 185)
    assert size() == '4'
    width, _, pixels = d.screen("large")
    # A pixel-doubled bitmap has all vertical edges on the same x parity.
    # Inspect only the sample label inside the preview frame.
    edges = set()
    for y in range(215, 254):
        row = pixels[3*y*width:3*(y+1)*width:3]
        edges.update(x % 2 for x in range(200, 440) if row[x] != row[x-1])
    assert edges == {0, 1}, "missing or pixel-doubled 200% preview"
    d.key("esc")
    # Double-click the disk at its new position.
    d.click(544, 48, True)
    assert '"Everything" 470x292' in d.desk_log()
    d.screen("icons")
    d.key("meta_l-2", .5)
    d.screen("list")
    d.key("meta_l-minus", .5)
    assert size() == '3'
    d.key("meta_l-0", .5)
    assert size() == '2'
    d.ptr_to(185, 180)
    before = d.screen("before")[2]
    d.key("ctrl-alt-z", .6)
    enlarged = d.screen("magnified")[2]
    assert enlarged != before
    d.key("esc", .6)
    # Ignore the menu clock, which can tick between screenshots.
    assert d.screen("after")[2][640*20*3:] == before[640*20*3:]
finally:
    d.finish()
