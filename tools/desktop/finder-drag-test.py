"""Grow, move and spring-load Finder windows on a disposable QEMU desktop."""
import re
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/finder-drag", [], geometry="800x600x8", append="desktop rootshell")


def drag(x, y, end_x, end_y, hold=False):
    d.ptr_to(x, y)
    d.press()
    d.ptr_to(end_x, end_y)
    if not hold:
        d.release()


def check(command):
    assert "confirmed" in d.sh("cd /home/mac && " + command + " && echo confirmed"), command


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    check("su mac -c 'mkdir Downloads/Target && echo sample > Documents/alpha && touch Documents/beta'")
    d.ptr_home()
    d.key("alt-meta_l-l", .7)
    drag(200, 62, 496, 62)
    d.key("meta_l-shift-o", .7)
    drag(527, 393, 317, 325)
    d.screen("resized")
    drag(125, 154, 384, 118, True)
    time.sleep(.8)
    d.screen("spring")
    assert '"Target"' in d.desk_log()
    check("test -f Documents/alpha")
    d.key("esc")
    d.release()
    time.sleep(.5)
    check("test -f Documents/alpha && test ! -e Downloads/Target/alpha")
    drag(125, 154, 384, 118, True)
    time.sleep(.8)
    d.release()
    time.sleep(.6)
    d.screen("dropped")
    check("test ! -e Documents/alpha && grep -q sample Downloads/Target/alpha")
    d.key("meta_l-shift-t", 2)
    term = re.search(r'window [0-9]+ "Terminal" (\d+)x(\d+) at (\d+),(\d+)', d.desk_log())
    assert term
    w, h, x, y = map(int, term.groups())
    drag(x+w-7, y+h-7, x+w-87, y+h-63)
    time.sleep(.5)
    d.screen("terminal")
    size = d.sh("stty size < /dev/pts/0").strip()
    assert size == "20 70", size
finally:
    d.finish()
