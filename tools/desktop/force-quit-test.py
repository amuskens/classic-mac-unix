"""Exercise global Force Quit on a stopped native client and a private MacBox.

Run from the repo root with the desktop initramfs and System 7 test disks.
All process inspection and signals are inside the disposable QEMU guest.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
parser.add_argument("--console", default="out/across-console.dsk")
parser.add_argument("--base", default="out/appbase.dsk")
parser.add_argument("--out", default="out/force-quit")
args = parser.parse_args()
d = Desk(args.out, [args.console, args.base], initrd=args.initrd,
         geometry="640x480x8", ram=48, append="desktop rootshell nodhcp",
         ethernet="user,restrict=on,model=dp83932")
log = "/run/desk/desk.log"
shortcut = "alt-meta_l-esc"


def check(label, passed):
    d.step(label, passed)
    if not passed:
        raise AssertionError(label)


def client_pid(name):
    # SimpleText connects twice on a cold boot, first to build its snapshot.
    matches = re.findall(rf"client {name} \(pid (\d+)\) connected", d.desk_log())
    if not matches or int(matches[-1]) <= 1:
        raise RuntimeError(f"No guest PID for {name}")
    return int(matches[-1])


def state(pid):
    return d.sh(f"awk '{{print $3}}' /proc/{pid}/stat 2>/dev/null").strip()


def center(shot):
    # Exclude the clock, menu bar and Dock from comparisons.
    w, h, pixels = d.screen(shot)
    return b"".join(pixels[3*(w*y+120):3*(w*y+w-120)] for y in range(120, h-90))


def cancel_tests(clock):
    before = center("stopped")
    d.key(shortcut, .8)
    chooser = center("chooser")
    check("Chooser appears over stopped Clock", chooser != before)
    d.key("esc", .7)
    check("Escape dismisses chooser", center("dismissed") == before and state(clock) == "T")
    d.key(shortcut, .7)
    d.key("ret", .7)
    confirm = center("confirmation")
    check("Return asks for confirmation", confirm not in (before, chooser) and state(clock) == "T")
    d.key("esc", .7)
    check("Escape returns to the chooser", center("cancelled") == chooser)
    d.key("esc", .7)
    check("Cancelled confirmation leaves Clock stopped",
          center("restored") == before and state(clock) == "T" and "force quit:" not in d.desk_log())


def force_quit(name, pid):
    d.key(shortcut, .8)
    d.key("ret", .8)
    check(f"{name} still alive before confirmation", state(pid) in ("S", "R", "T", "D"))
    d.key("ret", .8)
    check(f"Force Quit targets {name} PID {pid}",
          d.wait_log(log, f"force quit: .*pid {pid}([^0-9]|$)", 20, 1))
    check(f"{name} disconnected", d.wait_log(log, f"client {name} [(]pid {pid}[)] gone", 30, 1))
    check(f"{name} exited", d.wait_for(lambda: "gone" in d.sh(f"test ! -d /proc/{pid} && echo gone"), 20, 1))


def verify_viewer(pid):
    check("Original Viewer still running", state(pid) in ("S", "R") and client_pid("Viewer") == pid)
    d.sh("su mac -c 'printf reset | maccopy --desk'")
    d.key("meta_l-a", .5)
    d.key("meta_l-c", .6)
    check("Viewer can still select and copy", d.sh("su mac -c 'macpaste --desk'").strip() == "StillHere")


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 150, 1))
    d.serial().sendall(b"\n")
    check("Serial shell", d.wait_for(lambda: "root@copland:" in d.log_text(), 40, 1))
    d.sh("su mac -c 'printf StillHere >/tmp/viewer; exec desktext -t Viewer /tmp/viewer' "
         ">/tmp/viewer.log 2>&1 & true")
    check("Viewer opened", d.wait_log(log, "client Viewer: window", 20, 1))
    viewer = client_pid("Viewer")
    d.sh("su mac -c 'exec deskclock' >/tmp/clock.log 2>&1 & true")
    check("Clock opened", d.wait_log(log, "client Clock: window", 20, 1))
    clock = client_pid("Clock")
    d.sh(f"grep -qx deskclock /proc/{clock}/comm && kill -STOP {clock}")
    check("Clock unresponsive", state(clock) == "T")
    cancel_tests(clock)
    force_quit("Clock", clock)
    verify_viewer(viewer)

    d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText; "
         "su mac -c 'desk-app SimpleText' >/tmp/simpletext.log 2>&1 & true")
    boxlog = "/var/log/macbox-app-mac-SimpleText-1.log"
    check("Private SimpleText restored", d.wait_log(boxlog, "restore: first idle", 240, 2))
    check("SimpleText running", d.wait_log(boxlog, "startup application SimpleText running", 60, 1, count=2))
    box = client_pid("SimpleText")
    # The outer PID may differ from the desktop's sandboxed peer PID.
    claim = "/run/macbox/app501-SimpleText-1.claim"
    check("Private MacBox launch claimed", "active" in d.sh(f"test -d {claim} && echo active"))
    force_quit("SimpleText", box)
    check("Launcher recognized Force Quit", d.wait_log(boxlog, "stopped [(]Force Quit[)]", 10, 1))
    check("Private MacBox launch released",
          d.wait_for(lambda: "free" in d.sh(f"test ! -e {claim} && echo free"), 30, 1))
    verify_viewer(viewer)
    d.screen("survivor")
    d.sh("su mac -c 'desk-app SimpleText' >/tmp/reopen.log 2>&1 & true")
    check("SimpleText reconnected after Force Quit",
          d.wait_for(lambda: client_pid("SimpleText") != box, 60, 2))
    check("Reopened SimpleText is in front", d.wait_for(lambda: d.front() == "SimpleText", 30, 2))
    d.screen("reopened")
except Exception:
    if d.qemu.poll() is None:
        d.screen("failure")
    raise
finally:
    d.finish()
