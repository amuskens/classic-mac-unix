"""Drive the native File and Edit menus in a 640 × 480 QEMU disk overlay."""
import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("folder", type=Path, help="directory with HD30_512.hda and build.log")
p.add_argument("--out", default="out/native-menus")
p.add_argument("--ram", type=int, default=48)
args = p.parse_args()
cmdline = next(s[9:] for s in (args.folder / "build.log").read_text(errors="replace").splitlines()
               if s.startswith("cmdline: "))
d = Desk(args.out, [str(args.folder / "HD30_512.hda")], geometry="640x480x8", ram=args.ram,
         initrd=None, append=cmdline, ethernet="user,restrict=on,model=dp83932")
log = "/run/desk/desk.log"


def check(label, ok):
    d.step(label, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(label)


def menu(title, row, shot=None):
    x = 45 if title == "File" else 85
    d.ptr_to(x, 9)
    d.press()
    d.ptr_to(x+18, 28 + row*16)
    if shot:
        d.screen(shot)
    d.release()
    time.sleep(.6)


def field(name):
    w, _, rgb = d.screen(name)
    return b"".join(rgb[3*(w*y+367):3*(w*y+407)] for y in range(132,148))


try:
    check("Desktop started", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 300, 1))
    d.sh("printf 'MenuTest' >/tmp/sample; desktext -t Viewer /tmp/sample >/tmp/textlog 2>&1 & true")
    check("Text window opened", d.wait_log(log, "client Viewer: window", 40, 1))
    d.ptr_home()
    d.ptr_to(56, 90)
    d.press()
    d.ptr_to(142, 90)
    d.release()
    d.key("meta_l-c", .6)
    check("Viewer drag selection copied", d.sh("macpaste --desk").strip() == "MenuTest")
    d.click(154, 90)
    d.sh("printf other | maccopy --desk")
    menu("Edit", 6, "select-all")
    menu("Edit", 3, "copy")
    check("Viewer selected and copied text", d.sh("macpaste --desk").strip() == "MenuTest")
    d.key("meta_l-x")
    check("Cut ignored in read-only viewer", d.sh("macpaste --desk").strip() == "MenuTest")
    menu("File", 2, "quit")
    check("File Quit closed the viewer", d.wait_log(log, "client Viewer .*gone", 30, 1))
    d.sh("deskterm >/tmp/termlog 2>&1 & true")
    check("Terminal opened", d.wait_log(log, "client Terminal: window", 30, 1))
    time.sleep(1)
    menu("Edit", 4, "paste")
    d.key("meta_l-a")
    d.key("meta_l-c", .7)
    d.screen("terminal")
    text = d.sh("macpaste --desk")
    check("Terminal pasted and copied the viewport", "MenuTest" in text and "not found" not in text and len(text.strip()) > 8)
    d.key("meta_l-w")
    check("Command-W closed Terminal", d.wait_log(log, "client Terminal .*gone", 30, 1))
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 60)
    d.ptr_to(200, 60)
    d.ptr_to(235, 92)
    d.release()
    time.sleep(.7)
    d.click(375, 140)
    d.ptr_to(540, 190)
    d.key("meta_l-a")
    d.type("12")
    typed = field("typed")
    d.key("meta_l-a")
    menu("Edit", 2, "cut")
    check("Cut copied the selected memory value", d.sh("macpaste --desk").strip() == "12")
    empty = field("empty")
    check("Cut removed the selection", empty != typed)
    d.key("meta_l-v")
    check("Paste restored the digits", field("pasted") == typed)
    d.key("meta_l-z")
    check("Undo restored the empty field", field("undone") == empty)
    d.key("meta_l-v")
    d.key("meta_l-a")
    menu("Edit", 5)
    check("Clear keeps the clipboard", field("cleared") == empty and d.sh("macpaste --desk").strip() == "12")
    d.key("meta_l-z")
    check("Undo restores cleared digits", field("undo-clear") == typed)
    d.key("meta_l-a")
    d.sh("printf invalid | maccopy --desk")
    d.key("meta_l-v")
    d.key("meta_l-c")
    check("Invalid paste preserves selection and value", d.sh("macpaste --desk").strip() == "12")
    menu("Edit", 8)
    d.screen("show-clipboard")
    d.key("meta_l-w")
    d.key("meta_l-q")
finally:
    d.finish()
