"""Check the 640x480 test HDA, including the live tracker toggle and a real Mac app.

The root is a temporary overlay. Use the same kernel that built the image.
"""
import argparse
from pathlib import Path
import re
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("folder", type=Path, help="directory with build.log and the prepared HD30_512.hda")
p.add_argument("--out", default="out/phase2-test")
p.add_argument("--ram", default=48, type=int, help="QEMU guest memory in MiB")
args = p.parse_args()
cmdline = next(s[9:] for s in (args.folder / "build.log").read_text(errors="replace").splitlines()
               if s.startswith("cmdline: "))
d = Desk(args.out, [str(args.folder / "HD30_512.hda")], geometry="640x480x8", ram=args.ram, initrd=None,
         append=cmdline, ethernet="user,restrict=on,model=dp83932")
desklog = "/run/desk/desk.log"
log = "/var/log/macbox-app-mac-SimpleText-1.log"


def check(msg, ok):
    d.step(msg, ok)
    if not ok:
        d.screen("failed")
        raise AssertionError(msg)


def dock(frame):
    w, _, pixels = frame
    return b"".join(pixels[3*(y*w+180):3*(y*w+440)] for y in range(440,475))


try:
    check("Boot", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 300, 1))
    check("Session owner", d.sh("id -un").strip() == "mac")
    check("Read-only ROM", "-r--r--r--" in d.sh("ls -l /etc/macbox/ROM"))
    perf = d.sh("deskperf 4", timeout=180)
    d.note(perf)
    check("PMMU active in three modes", len(re.findall(r"[1-9]\d* page polls", perf)) == 3)
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 60)
    d.ptr_to(200, 60)
    d.ptr_to(235, 76)
    d.release()
    time.sleep(1)
    d.screen("displays")
    d.click(189, 246)
    check("Disable tracking", d.wait_log(desklog, "MacBox page tracking off", 12))
    fallback = d.sh("deskperf 3", timeout=180)
    d.note(fallback)
    check("Row scanner works in three modes", fallback.count("rows copied") == 3
          and not re.search(r"[1-9]\d* page polls", fallback))
    d.click(189, 246)
    check("Enable tracking", d.wait_log(desklog, "MacBox page tracking requested", 12))
    d.click(176, 60)
    d.ptr_to(520, 200)
    d.sh("desk-app SimpleText >/tmp/stlog 2>&1 & true")
    check("Snapshot restore", d.wait_log(log, "restore: first idle", 120, 1))
    check("Desktop app ready", d.wait_log(log, "sent first active window layout", 90, 1))
    time.sleep(2)
    first = d.screen("integrated")
    d.key("f12", 1)
    shown = d.screen("dock")
    check("F12 shows the Dock over SimpleText", dock(shown) != dock(first))
    d.key("ctrl-meta_l-f", 1)
    second = d.screen("full")
    check("Guest takes over the Dock area", dock(shown) != dock(second))
    d.type("Quick")
    d.key("meta_l-a")
    d.key("meta_l-c", 1)
    d.screen("typing")
    check("Mac text reached the clipboard", "Quick" in d.sh("macpaste --desk"))
    d.key("ctrl-meta_l-f", 1)
    check("Dock restored", dock(d.screen("restored")) == dock(shown))
    d.key("ctrl-meta_l-f", 1)
    d.sh("desk snapshots >/tmp/sslog 2>&1 & true")
    check("Focus transfer", d.wait_log(desklog, "client Snapshots", 45, 1))
    time.sleep(1)
    check("Native panel uncovers desktop", dock(d.screen("switched")) != dock(second))
    d.key("esc", 1)
    check("No crash during switching", not d.sh(f"grep -E 'SIGSEGV|SIGBUS|not responding' {log}"))
finally:
    d.finish()
