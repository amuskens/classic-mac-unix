"""Test a disk-backed 20 MB desktop with a current Linux Toolbox console disk."""
import argparse
import time
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("console")
parser.add_argument("base")
parser.add_argument("root", help="ext2 root with SimpleText profile disk /dev/sdb")
parser.add_argument("--private", action="store_true", help="use minimal SimpleText profile")
parser.add_argument("--out", default="out/low-test")
args = parser.parse_args()
d = Desk(args.out, [args.console, args.base, args.root], ram=20, initrd=None,
         geometry="640x480x8", append="root=/dev/sdc ro init=/init desktop macbox rootshell")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1)
    d.serial().sendall(b"\n")
    time.sleep(2)
    sh = d.sh
    assert sh("desk box-resolve 501 p-SimpleText 0").strip() == ("2 8" if args.private else "4 8")
    assert not d.windows()
    d.note(sh("free"))
    if args.private:
        log = "/var/log/macbox-app-mac-SimpleText-1.log"
        sh("su mac -c 'desk-app SimpleText' >/tmp/launch 2>&1 & true")
        assert d.wait_log(log, "startup application SimpleText running", 150, count=2)
        assert "from the snapshot" in sh(f"tail -80 {log}")
        assert "SimpleText-desk-8-ram2-set-minimal/" in sh("ps -o args | grep '[/]usr/bin/macbox '")
        d.type("Testing 2 MB")
        time.sleep(2)
        d.screen("private")
    else:
        d.ptr_home()
        sh("su mac -c 'desk box-settings p-SimpleText SimpleText 0 yes'")
        d.click(314, 106)
        d.screen("settings")
        d.click(456, 302)
        assert sh("cat /var/lib/macbox-settings/501-p-SimpleText").strip() == "0 0 1"
        log = "/var/log/macbox.log"
        sh("su mac -c 'desk-app SimpleText' >/tmp/launch 2>&1 & true")
        assert d.wait_log(log, "Launch event sent to Finder", 100)
        time.sleep(6)
        d.screen("shared")
        assert [w[0] for w in d.windows().values()] == ["Bluebox"]
        d.key("meta_l-q")
        time.sleep(3)
        sh("""su mac -c 'desk-app --open SimpleText "/home/mac/Mac/Read Me.txt" 0' >/tmp/doc 2>&1 & true""")
        assert d.wait_log(log, "Launch event sent to Finder", 30, count=2)
        time.sleep(6)
        d.screen("document")
        assert sh(f"grep -c 'Launch event sent to Finder' {log}").strip() == "2"
    d.note(sh("free; ps -o args | grep '[/]usr/bin/macbox '"))
finally:
    d.finish()
