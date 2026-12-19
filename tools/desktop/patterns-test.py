"""Smoke test the native Desktop Patterns panel on the small screen."""
from pathlib import Path
import struct
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/desktop-patterns", [], geometry="640x480x8", append="desktop rootshell")


def panel():
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(75, 60)
    d.ptr_to(195, 60)
    d.ptr_to(200, 108)
    d.screen("menu")
    d.release()
    time.sleep(.8)


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    d.ptr_home()
    panel()
    d.screen("panel")
    assert '"Desktop Patterns"' in d.desk_log()
    d.click(219, 107)
    d.click(224, 200)
    d.screen("preview")
    d.click(466, 290)
    d.screen("saved")
    prefs = "cat /home/mac/.desktop-patterns"
    assert d.sh(prefs).strip() == "2 3"
    panel()
    d.click(146, 108)
    d.click(382, 290)
    d.screen("cancel")
    assert d.sh(prefs).strip() == "2 3"
    # Tiny uncompressed blue BMP in the user's Pictures directory.
    bmp = struct.pack("<2sIHHIIiiHHIIiiII", b"BM", 58, 0, 0, 54, 40, 1, 1, 1, 24, 0, 4, 0, 0, 0, 0)
    encoded = "".join(rf"\x{b:02x}" for b in bmp + bytes((255, 0, 0, 0)))
    d.sh(f"printf '{encoded}' >/home/mac/Pictures/Blue.bmp")
    panel()
    d.click(181, 244)
    d.click(466, 290)
    width, _, pixels = d.screen("picture")
    assert "Blue.bmp" in d.sh(prefs)
    sample = (width * 150 + 15) * 3
    assert pixels[sample:sample + 3] == bytes((0, 0, 255))
    # Force paging. Escape dismisses the menu without closing the panel.
    d.sh("cd /home/mac/Pictures && for i in 1 2 3 4 5 6 7 8 9; do cp Blue.bmp Image$i.bmp; done")
    panel()
    d.click(331, 244)
    d.key("pgdn")
    d.key("esc")
    d.click(466, 290)
    assert "Blue.bmp" in d.sh(prefs)
    panel()
    d.click(331, 244)
    d.key("end")
    d.screen("paged-pictures")
    d.key("ret")
    d.click(466, 290)
    assert "Image9.bmp" in d.sh(prefs)
finally:
    d.finish()
