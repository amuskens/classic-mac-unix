"""Verify hidden preparation and first visible launch across two disk boots."""
import subprocess
import sys
import tempfile
import time

from deskqemu import Desk


def boot(number, disk):
    return Desk(f"out/snapshot-boot{number}", [disk], ram=20, initrd=None,
                geometry="640x480x8", append="root=/dev/sda5 ro init=/init desktop macbox rootshell")


def ready(d):
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 100, .5)
    d.serial().sendall(b"\n")
    time.sleep(2)
    assert "trusted" in d.sh("test ! -e /run/cmdline-untrusted && echo trusted")


def checksums(d):
    result = d.sh("cksum /var/lib/macbox/apps/mac/snap/SimpleText-*/SimpleText.msnap*")
    assert len(result.splitlines()) >= 2 and result[0].isdigit(), result
    return result


d = boot(1, sys.argv[1])
try:
    ready(d)
    assert d.wait_log("/run/macbox/prepare-501", "SimpleText .*Ready", 150, 2)
    assert "app SimpleText:" not in d.desk_log()
    saved = checksums(d)
    print(saved)
    d.sh("su mac -c 'desk snapshots' >/tmp/snaplog 2>&1 & true")
    assert d.wait_log("/run/desk/desk.log", "client Snapshots", 15, 1)
    d.screen("prepared")
    d.sh("su mac -c 'doas -n /usr/sbin/macbox-app SimpleText --prepare'")
    assert "Cached" in d.sh("cat /run/macbox/prepare-501")
    d.serial().sendall(b"poweroff\n")
    d.qemu.wait(timeout=60)
finally:
    d.finish()

with tempfile.TemporaryDirectory() as tmp:
    disk = tmp + "/cache.hda"
    subprocess.run(["qemu-img", "convert", "-O", "raw", d.ovls[0], disk], check=True)
    d = boot(2, disk)
    try:
        ready(d)
        assert checksums(d) == saved
        d.sh("su mac -c 'desk-app SimpleText' >/tmp/openlog 2>&1 & true")
        log = "/var/log/macbox-app-mac-SimpleText-1.log"
        assert d.wait_log(log, "resuming from the snapshot", 60, 1)
        assert not d.sh(f"grep 'cold boot' {log}").strip()
        assert d.wait_log("/run/desk/desk.log", "app SimpleText:.*surfaces", 30, 1)
        d.screen("restored")
        assert checksums(d) == saved
        print("PASS: prepared invisibly, persisted and restored on first open")
    finally:
        d.finish()
