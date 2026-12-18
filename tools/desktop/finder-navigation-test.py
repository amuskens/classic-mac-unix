"""Finder shortcuts, clipboard, Terminal and hardware inventory in disposable QEMU."""
import sys
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

d = Desk("out/finder-navigation", ["out/appbase.dsk"], geometry="800x600x8", append="desktop rootshell")
key = d.key


def snap(name):
    time.sleep(.5)
    d.screen(name)


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    report = d.sh("su mac -c 'system-profiler --text'")
    d.note(report)
    for field in ("Installed RAM", "/dev/sda", "Floppy drives", "NuBus", "PCI", "ADB mouse"):
        assert field in report, field
    adb = report.split("Apple Desktop Bus (ADB)")[1].split("Other input devices")[0]
    assert "ADB keyboard" in adb and "ADB mouse" in adb
    d.ptr_home()
    snap("desktop")
    d.click(750, 49, True)
    snap("hd")
    d.ptr_to(220, 10)
    d.press()
    d.ptr_to(240, 76)
    snap("go-menu")
    d.release()
    time.sleep(.5)
    assert '"Home" 470x292' in d.desk_log()
    key("meta_l-shift-h")
    snap("home")
    key("meta_l-j")
    snap("options")
    key("esc")
    key("meta_l-alt-p")
    key("meta_l-2")
    snap("list")
    key("meta_l-shift-g")
    d.type("/")
    snap("go")
    key("ret")
    snap("root")
    key("meta_l-shift-o")
    key("alt-meta_l-c")
    key("meta_l-shift-t")
    time.sleep(2)
    d.type("pwd")
    key("ret")
    d.type("echo ")
    key("meta_l-v")
    snap("terminal")
    key("meta_l-spc")
    d.type("prof")
    snap("search")
    key("ret")
    time.sleep(2)
    snap("profiler")
    key("spc")
    snap("profiler2")
    d.ptr_to(45, 10)
    d.press()
    d.ptr_to(48, 28)
    snap("profiler-quit")
    d.release()
    snap("after-quit")
    log = d.desk_log()
    for title in ("Macintosh HD", "Home", "Go to Folder", "/", "Documents", "Terminal", "Quick Search", "System Profiler"):
        assert f'"{title}"' in log, title
    assert "set by Finder" in log
    assert any("client System Profiler" in line and "gone" in line for line in log.splitlines()), log
finally:
    d.finish()
