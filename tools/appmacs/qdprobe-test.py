#!/usr/bin/env python3
"""Exercise opt-in Toolbox counters in a disposable System 7 app clone."""
import argparse
import re
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--kernel", default="out/vmlinux")
parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
parser.add_argument("--disk", default="out/appbase.dsk", help="private app base, including Photoshop when requested")
parser.add_argument("--photoshop", action="store_true", help="exercise Photoshop 3 instead of SimpleText")
parser.add_argument("--out", default="out/qdprobe-test")
args = parser.parse_args()
app = "Photoshop" if args.photoshop else "SimpleText"
log = f"/var/log/macbox-app-mac-{app}-1.log"
pid = f"/run/macbox/app501-{app}-1.pid"
# An initramfs needs more RAM for the temporary Photoshop snapshot than
# the disk-backed Quadra. These checks cover correctness, not performance.
d = Desk(args.out, [args.disk, args.disk], initrd=args.initrd, kernel=args.kernel,
         geometry="640x480x8", ram=80 if args.photoshop else 48,
         append="desktop rootshell MACBOX_QD_PROBE=1",
         ethernet="none")


def sample():
    text = d.sh(f"kill -USR2 $(cat {pid}); sleep 1; "
                f"grep -E 'kernel personality \\(flags|^  qdprobe:' {log} | tail -2")
    d.note(text.strip())
    assert re.search(r"kernel personality \(flags [0-9a-f]+\): aline [1-9]", text)
    counters = {k: int(v) for k, v in re.findall(r"(\w+)=(\d+)", text)}
    assert {"CopyBits", "MenuSelect", "GetMouse", "WaitNextEvent"} <= counters.keys()
    return counters


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 240, 1)
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "root@copland:" in d.log_text(), 45, 1)
    d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText")
    if args.photoshop:
        d.sh("sed -e 's/^startupapp .*/startupapp Photoshop/' -e 's/^ramsize .*/ramsize 18/' "
             "-e 's/^#@nap SimpleText$/#@nap Photoshop/' -e 's/^#@creator .*/#@creator 8BIM/' "
             "/etc/macbox/apps/SimpleText > /etc/macbox/apps/Photoshop; "
             "mkdir -p /var/lib/macbox-settings; echo '18 0 0' >/var/lib/macbox-settings/501-p-Photoshop")
    d.sh(f"su mac -c 'desk-app {app}' >/tmp/openlog 2>&1 & true")
    assert d.wait_log(log, "qdprobe: installed", 300, 2), d.sh(f"tail -40 {log}; cat /tmp/openlog")
    lines = d.sh(f"grep -E 'resuming from the snapshot|qdprobe: installed' {log}")
    assert lines.count("qdprobe: installed") == 1
    assert lines.index("resuming from the snapshot") < lines.index("qdprobe: installed")
    assert d.wait_log(log, "sent first active window layout", 45, 1)
    before = sample()
    if args.photoshop:
        d.key("meta_l-n", 1)
        d.key("ret", 2)
        d.screen("new")
    else:
        d.type("QuickDraw")
        d.key("meta_l-a")
        d.key("meta_l-c", 1)
        assert "QuickDraw" in d.sh("macpaste --desk")
    d.ptr_home()
    d.ptr_to(48, 10)
    d.press()
    try:
        d.screen("menu")
    finally:
        d.release()
    after = sample()
    assert after["CopyBits"] > before["CopyBits"]
    assert after["MenuSelect"] > before["MenuSelect"]
    assert after["WaitNextEvent"] > before["WaitNextEvent"]
    assert not d.sh(f"grep -E 'SIGSEGV|cache range flush failed|not responding' {log}").strip()
    d.note(f"PASS: {app} hooked once after restore, CopyBits, menu and event counts increased")
finally:
    d.finish()
