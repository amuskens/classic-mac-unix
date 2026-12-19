"""Exercise the native controls with real guest input and disposable preferences."""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/controls-test", [], geometry="640x480x8", ram=48, append="desktop rootshell")


def check(msg, ok):
    d.step(msg, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(msg)


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1))
    d.serial().sendall(b"\n")
    check("Shell", d.wait_for(lambda: "root@copland:" in d.log_text(), 90, 1))
    d.ptr_home()
    d.sh("su mac -c 'desk box-settings p-SimpleText SimpleText 0 yes'")
    time.sleep(1)
    d.screen("box")
    d.click(270, 172)
    d.screen("depth")
    d.key("down")
    d.key("esc")
    d.screen("cancel")
    d.click(270, 172)
    d.key("home")
    d.key("down")
    d.key("ret")
    d.click(375, 140)
    d.type("12")
    d.screen("memory")
    d.key("ret")
    path = "/var/lib/macbox-settings/501-p-SimpleText"
    check("Private RAM and popup choice", d.sh("cat " + path).strip() == "12 8 0")

    d.sh("su mac -c 'desk box-settings p-SimpleText SimpleText 0 yes'")
    time.sleep(1)
    d.key("tab")
    d.key("right")
    d.screen("shared")
    d.click(270, 172)
    d.key("ret")
    check("Radio navigation and disabled depth", d.sh("cat " + path).strip() == "12 8 1")

    d.sh("cd /etc/macbox/apps && for i in 1 2 3 4 5 6 7 8 9; do cp SimpleText Test$i; done")
    d.sh("su mac -c 'desk snapshots' >/tmp/snaplog 2>&1 & true")
    check("List window", d.wait_log("/run/desk/desk.log", "client Snapshots", 45, 1))
    time.sleep(1)
    d.screen("list")
    d.key("end")
    d.key("tab")
    d.key("spc")
    time.sleep(1)
    d.screen("checked")
    check("Scroll to last item and toggle", d.sh("cat /home/mac/.snapshot-preferences/Test9").strip() == "1")
    d.key("shift-tab")
    d.key("pgup")
    d.key("tab")
    d.key("spc")
    check("Page Up changes selection", d.sh("cat /home/mac/.snapshot-preferences/Test5").strip() == "1")
    d.ptr_to(506, 192)
    d.press()
    d.ptr_to(506, 157)
    d.release()
    d.click(155, 175)
    d.click(140, 262)
    d.screen("drag")
    check("Thumb drag and click on second item", d.sh("cat /home/mac/.snapshot-preferences/Test1").strip() == "1")
finally:
    d.finish()
