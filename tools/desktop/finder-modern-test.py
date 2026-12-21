"""Modern Finder (docs/finder-spec.md section 3) in disposable QEMU at 640x480:
toolbar, list column titles, disclosure, selection rectangle, type-to-select,
Quick Look, status bar, sidebar, Preferences, shortcut list, conflict dialog,
Undo and Back.

  python3 tools/desktop/finder-modern-test.py [OUT]
"""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = sys.argv[1] if len(sys.argv) > 1 else "out/finder-modern"
d = Desk(out, ["out/appbase.dsk"], geometry="640x480x8", append="desktop rootshell")
key = d.key


def snap(name):
    time.sleep(.8)
    d.screen(name)


def mac(cmd):
    return d.sh(f"su mac -c '{cmd}'")


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1)
    d.serial().sendall(b"\n")
    time.sleep(3)
    mac("cd ~/Documents && mkdir -p Folder/Inner && echo hello > Folder/Readme.txt && "
        "printf \"Line one\\nLine two\\n\" > Readme.txt && echo a > \"Track 10\" && echo b > \"Track 9\" && "
        "printf \"P6\\n4 2\\n255\\n\" > tiny.ppm && head -c 24 /dev/urandom >> tiny.ppm")
    d.ptr_home()
    snap("00-desktop")
    key("meta_l-shift-o")
    snap("01-documents-toolbar")
    key("meta_l-2")
    snap("02-list-columns")
    # Window content starts at (32, 72) for the first Finder window.
    wx, wy = 32, 72
    head = 28 + 26 + 16
    # Rows are 20 px; Folder sorts first by name.
    d.click(wx + 6, wy + head + 8)
    snap("03-disclosure")
    # Selection rectangle from empty space at the bottom right of the list.
    d.ptr_to(wx + 400, wy + 260)
    d.press()
    d.ptr_to(wx + 300, wy + head + 30)
    snap("04-marquee")
    d.release()
    d.type("re")
    snap("05-type-select")
    key("spc")
    snap("06-quick-look")
    key("down")
    snap("07-quick-look-next")
    key("spc")
    key("meta_l-slash")
    key("meta_l-alt-s")
    snap("08-status-sidebar")
    key("meta_l-comma")
    snap("09-preferences")
    key("esc")
    key("meta_l-shift-slash")
    snap("10-shortcuts")
    key("esc")
    # Close Folder's rows, then copy Readme.txt into Folder, which holds one.
    d.click(wx + 6 + 118, wy + head + 8)
    d.type("readme")
    key("meta_l-c")
    d.type("folder")
    key("meta_l-o")
    snap("11-in-folder")
    key("meta_l-v")
    snap("12-conflict")
    key("ret")
    snap("13-keep-both")
    listing = mac("ls ~/Documents/Folder")
    d.note(listing)
    assert "Readme copy.txt" in listing, listing
    key("meta_l-z")
    time.sleep(1)
    listing = mac("ls ~/Documents/Folder")
    d.note(listing)
    assert "Readme copy.txt" not in listing, listing
    # A copy pasted beside its original is named "copy" without asking.
    d.type("readme")
    key("meta_l-c")
    key("meta_l-v")
    time.sleep(1)
    assert "Readme copy.txt" in mac("ls ~/Documents/Folder")
    key("meta_l-bracket_left")
    snap("14-back")
    key("meta_l-shift-n")
    key("ret")
    snap("15-new-folder")
    assert "untitled folder" in mac("ls ~/Documents")
    # A large copy runs in the background with a progress window.
    mac("head -c 12000000 /dev/zero > ~/Documents/big.bin")
    key("meta_l-bracket_left")
    time.sleep(2)
    d.type("big")
    key("meta_l-c")
    d.type("folder")
    key("meta_l-o")
    key("meta_l-v", 0.1)
    snap("16-progress")
    assert d.wait_for(lambda: "big.bin" in mac("ls ~/Documents/Folder"), 60, 2)
    # Find by name below Documents: results are aliases.
    key("meta_l-bracket_left")
    time.sleep(1)
    key("meta_l-f")
    d.type("track")
    key("ret")
    time.sleep(3)
    snap("17-search")
    assert "Track 10" in mac("ls ~/.search/track")
    # Recents remembers opened documents.
    key("meta_l-shift-o")
    time.sleep(1)
    d.type("readme")
    key("meta_l-o")
    time.sleep(2)
    key("meta_l-w")
    key("meta_l-shift-f")
    snap("18-recents")
    assert "Readme.txt" in mac("ls ~/.recent")
    log = d.desk_log()
    assert '"Copy"' in log, "progress window"
    for title in ("Documents", "Quick Look", "Finder Preferences", "Finder Keyboard Shortcuts"):
        assert f'"{title}"' in log, title
    d.note("PASS")
finally:
    d.finish()
