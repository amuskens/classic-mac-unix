"""From the repo root, after building the initramfs. Add --apps for SimpleText."""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

apps = "--apps" in sys.argv
disks = ["out/across-console.dsk", "out/appbase.dsk"] if apps else []
d = Desk("out/finder-test", disks, append="desktop rootshell")


def check(name, passed):
    d.step(name, passed)
    if not passed:
        d.screen("failed")
        raise SystemExit(1)


def files(expr):
    return d.sh(f"cd /home/mac && {expr} && echo yes").strip() == "yes"


def menu(x, row):
    d.ptr_to(x, 10)
    d.press()
    d.ptr_to(x + 10, 28 + row * 16)
    d.release()


try:
    check("Linux boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
    d.serial().sendall(b"\n")
    time.sleep(1)
    d.key("meta_l-shift-h")
    check("Finder desktop and Home", '"Home" 470x292' in d.desk_log() and files("test -d Desktop"))
    d.ptr_home()
    d.screen("home")
    d.click(200, 220)
    menu(44, 0)
    d.type("Draft")
    d.key("ret")
    check("File > New Folder", files("test -d Draft"))
    d.key("ret")
    d.type("Project")
    d.key("ret")
    d.key("meta_l-d")
    d.key("meta_l-l")
    check("Rename, Duplicate and Make Alias", files(
        "test ! -e Draft && test -d Project && test -d 'Project copy' && test -L 'Project alias'"))
    d.ptr_to(428, 184)
    d.press()
    d.ptr_to(1100, 820)
    d.release()
    check("Drag to Trash", files("test -d .Trash/Project && test ! -e Project"))
    d.click(1100, 820, True)
    d.key("right")
    d.key("meta_l-y")
    check("Put Away", files("test -d Project && test ! -e .Trash/Project"))
    d.key("meta_l-w")
    d.click(428, 184)
    d.key("meta_l-backspace")
    menu(265, 1)
    d.key("esc")
    check("Cancel Empty Trash", files("test -d .Trash/Project"))
    menu(265, 1)
    d.key("ret")
    check("Confirm Empty Trash", files("test ! -e .Trash/Project && test -d 'Project copy'"))
    menu(130, 2)
    d.screen("list")
    d.click(100, 168, True)
    check("Open Mac folder from list view", '"Mac" 470x292' in d.desk_log())
    d.screen("folders")
    if apps:
        d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText")
        d.click(232, 152, True)
        log = "/var/log/macbox-app-mac-SimpleText-1.log"
        pattern = "Unix:Read Me.txt sent to SimpleText .*result 0"
        check("Open shared document", d.wait_log(log, pattern, 120))
        d.screen("simpletext")
        d.click(1090, 300)
        d.key("meta_l-shift-h")
        d.click(100, 168, True)
        d.click(232, 152, True)
        check("Reuse running SimpleText", d.wait_log(log, pattern, 35, count=2))
finally:
    d.finish()
