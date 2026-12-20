"""Run an opt-in SimpleText Mac in a disposable 48 MB QEMU guest."""
import argparse
import re
import time

from deskqemu import Desk

p = argparse.ArgumentParser(description=__doc__)
p.add_argument("--kernel", default="out/vmlinux")
p.add_argument("--initrd", default="out/initramfs.cpio.gz")
p.add_argument("--disk", default="out/appbase.dsk")
args = p.parse_args()
d = Desk("out/nap-test", [args.disk, args.disk], initrd=args.initrd, kernel=args.kernel,
         geometry="640x480x8", ram=48, append="desktop rootshell")
log = "/var/log/macbox-app-mac-SimpleText-1.log"
pid = "/run/macbox/app501-SimpleText-1.pid"


def sample():
    text = d.sh(f"kill -USR2 $(cat {pid}); sleep 1; grep 'background idle pauses' {log} | tail -1")
    return int(re.search(r"pauses (\d+)", text).group(1))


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
    assert sample() == 0
    d.sh("su mac -c 'desk snapshots' >/tmp/snaplog 2>&1 & true")
    assert d.wait_log("/run/desk/desk.log", "client Snapshots", 45, 1)
    d.screen("behind")
    first = d.wait_for(sample, 25, 1)
    if not first:
        d.note(d.sh(f"tail -32 {log}"))
        raise AssertionError("No cooperative pauses after deactivation")
    assert sample() > first
    d.key("esc", 1)
    d.screen("resumed")
    wake = sample()
    d.type("Wakeup")
    d.key("meta_l-a")
    d.key("meta_l-c", 1)
    d.screen("active")
    assert sample() == wake
    assert "Wakeup" in d.sh("macpaste --desk")
    assert not d.sh(f"grep -E 'SIGSEGV|cache range flush failed|not responding' {log}")
    d.note(f"PASS: restored, paused {wake} times, resumed, copied text")
finally:
    d.finish()
