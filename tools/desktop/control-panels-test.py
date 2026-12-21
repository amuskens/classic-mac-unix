"""The Printers, Sharing, Energy Saver, Region and Apple Menu Options
panels on a disposable QEMU desktop
(docs/control-panels.md). macprintd is not needed: the Print Queue shows
"Print service not running" without it.

    python3 tools/desktop/control-panels-test.py [KERNEL INITRAMFS]
"""
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

kernel, initrd = (sys.argv[1:3] if len(sys.argv) > 2 else ("out/vmlinux", "out/initramfs.cpio.gz"))
d = Desk("out/control-panels-test", [], geometry="640x480x8", ram=48, append="desktop rootshell",
         kernel=kernel, initrd=initrd)
PREFS = "/var/lib/macbox-settings/501-prefs"


def check(msg, ok):
    d.step(msg, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(msg)


def open_panel(name):
    d.ptr_home()
    d.point_to_panel(name)
    d.release()
    time.sleep(1)
    check(name + " opens", d.wait_for(lambda: d.front() == name, 20, 1))


def origin(name):
    """Content origin of a server window, centred as panels_open() does."""
    w, h = (int(v) for v in name.split("x"))
    y = (480 - h) // 2
    return (640 - w) // 2, max(y, 42)


def lum(img, x, y):
    w, _, px = img
    i = 3 * (y * w + x)
    return px[i] + px[i + 1] + px[i + 2]


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1))
    d.serial().sendall(b"\n")
    check("Shell", d.wait_for(lambda: "root@copland:" in d.log_text(), 90, 1))
    time.sleep(3)

    # Sharing: the computer name, as an administrator (mac is in admin).
    open_panel("Sharing")
    x, y = origin("380x262")
    d.screen("sharing")
    d.click(x + 250, y + 24)
    for _ in range(12):
        d.key("backspace", 0.1)
    d.type("quadra-610")
    d.click(x + 380 - 55, y + 262 - 24)
    time.sleep(1)
    check("Computer name set", d.sh("hostname").strip() == "quadra-610")
    check("Computer name kept", d.sh("cat /etc/hostname").strip() == "quadra-610")

    # Printers: add an IPP printer, publish it on AppleTalk, make it the default.
    open_panel("Printers")
    x, y = origin("420x332")
    d.screen("printers")
    d.click(x + 100, y + 240)
    d.type("Laser")
    d.click(x + 200, y + 272)
    d.type("ipp://10.0.2.2/ipp/print")
    d.click(x + 368, y + 240)       # Add
    d.click(x + 100, y + 45 + 20 + 10)  # the second row: Laser
    d.click(x + 16 + 55, y + 154 + 12)  # Make Default
    d.click(x + 250, y + 198)
    d.type("Linux Printer")
    d.screen("printers-edited")
    d.click(x + 420 - 55, y + 332 - 24)
    time.sleep(1)
    conf = d.sh("cat /etc/macprint/printers.conf; stat -c '%U %a' /etc/macprint/printers.conf")
    d.note(conf)
    check("printers.conf written", "Laser" in conf and "ipp://10.0.2.2/ipp/print" in conf and
          "default Laser" in conf and '"Linux Printer"' in conf and "root 644" in conf)

    # PDF Printer page and the queue without macprintd.
    open_panel("Printers")
    d.key("tab")
    d.key("spc")
    d.key("down")
    d.key("ret")
    d.screen("pdf-printer")
    d.click(x + 24, y + 110)        # Show the PDF when done: off
    d.click(x + 420 - 55, y + 332 - 24)
    time.sleep(1)
    user = d.sh("cat /home/mac/.macprint; stat -c '%U %a' /home/mac/.macprint")
    d.note(user)
    check("~/.macprint written by the user", "open_pdf 0" in user and "mac 600" in user)
    open_panel("Printers")
    d.key("tab")
    d.key("spc")
    d.key("down")
    d.key("down")
    d.key("ret")
    d.screen("queue-not-running")
    d.key("esc")

    # Region: 2026-12-21 style dates, 12-hour clock.
    open_panel("Region")
    x, y = origin("360x232")
    d.key("tab")
    d.key("spc")
    d.key("down")
    d.key("down")
    d.key("ret")
    d.click(x + 30, y + 56)
    d.screen("region")
    d.click(x + 360 - 55, y + 232 - 24)
    time.sleep(1)
    prefs = d.sh("cat " + PREFS)
    check("Region saved", "date.format=2" in prefs and "clock24=0" in prefs)

    # Apple Menu Options: open and cancel; the Apple menu shows the Recent rows.
    open_panel("Apple Menu Options")
    d.screen("apple-menu-options")
    d.key("esc")
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 92)
    d.screen("apple-menu")
    d.release()

    # Energy Saver: dim after 2 minutes, off after 5; a key wakes it.
    open_panel("Energy Saver")
    x, y = origin("360x220")
    for _ in range(2):
        d.key("tab")
        d.key("spc")
        d.key("down")
        d.key("ret")
    d.screen("energy-saver")
    d.click(x + 360 - 55, y + 220 - 24)
    time.sleep(1)
    check("Energy Saver saved", "dim=1" in d.sh("cat " + PREFS) and "display.off=1" in d.sh("cat " + PREFS))
    d.ptr_to(320, 300)
    bright = d.screen("before-dim")
    check("Dimmed after 2 minutes",
          d.wait_for(lambda: lum(d.screen(), 5, 470) < lum(bright, 5, 470), 200, 10))
    d.screen("dimmed")
    off = d.wait_for(lambda: max(d.screen()[2]) < 16, 240, 10)
    d.screen("off")
    d.step("Off after 5 minutes (black screendump)", off)
    d.ptr_to(330, 300)
    time.sleep(2)
    on = d.screen("woken")
    check("The pointer wakes it", lum(on, 5, 470) == lum(bright, 5, 470))
finally:
    d.finish()
