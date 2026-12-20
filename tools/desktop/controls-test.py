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


def macbox_panel():
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 60)
    d.ptr_to(200, 60)
    d.ptr_to(235, 92)
    d.release()


def bitmap(frame, x, y):
    """Pack a native 16x16 monochrome control for comparison with its source."""
    w, _, pixels = frame
    result = bytearray()
    for j in range(y, y + 16):
        row = 0
        for i in range(x, x + 16):
            row = (row << 1) | (pixels[3*(j*w+i)] < 128)
        result.extend(row.to_bytes(2, "big"))
    return bytes(result)


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1))
    d.serial().sendall(b"\n")
    check("Shell", d.wait_for(lambda: "root@copland:" in d.log_text(), 90, 1))
    d.ptr_home()
    d.sh("su mac -c 'desk box-settings p-SimpleText SimpleText 0 yes'")
    time.sleep(1)
    frame = d.screen("box")
    art = Path("out/rom-check/widgets.bin")
    rom = Path("images/quadra.rom")
    up = None
    if rom.is_file():
        with rom.open("rb") as f:
            if f.read(4) == bytes.fromhex("f1acad13"):
                f.seek(0x79458)
                up = f.read(32)
    widgets = art.read_bytes() if up and art.exists() else None
    if widgets:
        check("Toolbox radio button", bitmap(frame, 136, 98) == widgets[100:132])
        d.ptr_to(180, 106)  # Hold the label so the pointer stays outside the artwork.
        d.press()
        check("Toolbox pressed radio button", bitmap(d.screen("radio-down"), 136, 98) == widgets[228:260])
        d.release()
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
    d.click(270, 202)
    d.key("ret")
    check("Shared Mac disables private depth and priority", d.sh("cat " + path).strip() == "12 8 1")

    defaults = "/var/lib/macbox-settings/defaults"
    macbox_panel()
    d.click(270, 202)
    d.key("home")
    d.key("down")
    d.key("ret")
    d.screen("balanced")
    d.click(450, 296)
    check("System priority saves independently", d.sh("cat " + defaults).strip() == "0 0 0 1")
    macbox_panel()
    d.click(175, 296)
    d.click(450, 296)
    check("Reset restores automatic priority", d.sh("cat " + defaults).strip() == "0 0 0")
    check("System reset preserves private settings", d.sh("cat " + path).strip() == "12 8 1")

    d.sh("cd /etc/macbox/apps && for i in 1 2 3 4 5 6 7 8 9; do cp SimpleText Test$i; done")
    d.sh("su mac -c 'desk snapshots' >/tmp/snaplog 2>&1 & true")
    check("List window", d.wait_log("/run/desk/desk.log", "client Snapshots", 45, 1))
    time.sleep(1)
    d.screen("list")
    d.key("end")
    d.key("tab")
    d.key("spc")
    time.sleep(1)
    frame = d.screen("checked")
    if widgets:
        check("Toolbox checked box", bitmap(frame, 126, 254) == widgets[36:68])
        d.ptr_to(222, 262)
        d.press()
        check("Toolbox pressed checkbox", bitmap(d.screen("check-down"), 126, 254) == widgets[164:196])
        d.ptr_to(222, 284)  # Release outside the box to cancel.
        d.release()
    if up:
        check("ROM scrollbar arrow", bitmap(frame, 497, 143) == up)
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
