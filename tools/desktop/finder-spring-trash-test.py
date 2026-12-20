"""Hold a file over both Trash icons on a disposable QEMU desktop."""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/finder-spring-trash", [], geometry="800x600x8", append="desktop rootshell")


def check(command):
    assert d.sh("cd /home/mac && " + command + " && echo confirmed").strip() == "confirmed", command


def hover(x, y, name):
    opened = d.desk_log().count('window ')
    d.ptr_to(88, 118)
    d.press()
    if name == "dock":
        d.ptr_to(x, d.sh_ - 1)
    d.ptr_to(x, y)
    time.sleep(1)
    d.screen(name)
    log = d.desk_log()
    assert log.count('window ') > opened and '"Trash"' in log
    check("test -f Documents/sample && test ! -e .Trash/sample")


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    check("su mac -c 'echo original > Documents/sample'")
    d.ptr_home()
    d.key("meta_l-shift-o", .8)
    hover(750, 550, "desktop")
    d.key("esc")
    d.release()
    time.sleep(.6)
    check("test -f Documents/sample && test ! -e .Trash/sample")
    hover(750, 550, "desktop-again")
    d.release()
    time.sleep(.8)
    check("test ! -e Documents/sample && grep -q original .Trash/sample")
    # Restore the file through Finder, then try the Dock on the same drag source.
    d.key("right")  # Select the only item regardless of the sprung window's position.
    d.key("meta_l-y", .8)
    check("test -f Documents/sample && test ! -e .Trash/sample")
    d.key("meta_l-w", .6)
    hover(478, 575, "dock")
    d.release()
    time.sleep(.8)
    d.screen("dropped")
    check("test ! -e Documents/sample && grep -q original .Trash/sample && test -f .Trash/.origins/sample")
finally:
    d.finish()
