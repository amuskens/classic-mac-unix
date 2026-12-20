"""Run an opt-in SimpleText Mac in a disposable 48 MB QEMU guest."""
import argparse
from collections import namedtuple
import re

from deskqemu import Desk

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--kernel", default="out/vmlinux")
p.add_argument("--initrd", default="out/initramfs.cpio.gz")
p.add_argument("--disk", default="out/appbase.dsk")
p.add_argument("--out", default="out/nap-test")
args = p.parse_args()
d = Desk(args.out, [args.disk, args.disk], initrd=args.initrd, kernel=args.kernel,
         geometry="640x480x8", ram=48, append="desktop rootshell", ethernet="user,restrict=on,model=dp83932")
log = "/var/log/macbox-app-mac-SimpleText-1.log"
pid = "/run/macbox/app501-SimpleText-1.pid"
Sample = namedtuple("Sample", "pauses waits ticks")


def sample():
    text = d.sh(f"kill -USR2 $(cat {pid}); sleep 1; "
                f"grep -E 'sample pc|background idle pauses' {log} | tail -2")
    ticks = int(re.search(r"ticks (\d+)", text).group(1))
    bg, fg = map(int, re.search(r"pauses (\d+), foreground waits (\d+)", text).groups())
    return Sample(bg, fg, ticks)


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1)
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "root@copland:" in d.log_text(), 45, 1)
    d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText; "
         "su mac -c 'desk-app SimpleText' >/tmp/openlog 2>&1 & true")
    assert d.wait_log(log, "restore: first idle", 300, 3), d.sh(f"tail -25 {log}; cat /tmp/openlog")
    d.note(d.sh(f"grep -E 'startup phases|private ROM|suspension|restore:|snapshot: saved' {log}"))
    assert d.wait_log(log, "private ROM patches over shared file pages", 10)
    assert d.wait_log(log, "background idle suspension enabled", 10)
    assert d.wait_log(log, "startup application SimpleText running", 60, count=2)
    before = sample()
    current = sample()
    assert before.pauses == current.pauses == 0
    assert current.waits > before.waits, "No interruptible foreground waits"
    assert current.ticks > before.ticks, "Mac Ticks stalled during foreground waits"
    d.sh("su mac -c 'desk snapshots' >/tmp/snaplog 2>&1 & true")
    assert d.wait_log("/run/desk/desk.log", "client Snapshots", 45, 1)
    d.screen("behind")
    first = d.wait_for(lambda: sample().pauses, 25, 1)
    if not first:
        d.note(d.sh(f"tail -32 {log}"))
        raise AssertionError("No cooperative pauses after deactivation")
    assert sample().pauses > first
    d.key("esc", 1)
    d.screen("resumed")
    wake = sample().pauses
    d.type("Wakeup")
    d.key("meta_l-a")
    d.key("meta_l-c", 1)
    d.screen("active")
    assert sample().pauses == wake
    assert "Wakeup" in d.sh("macpaste --desk")
    assert not d.sh(f"grep -E 'SIGSEGV|cache range flush failed|not responding' {log}")
    d.note(f"PASS: Mac Ticks advanced through {current.waits - before.waits} foreground waits, "
           f"paused {wake} times in background, resumed, copied text")
finally:
    d.finish()
