"""Simulate DaynaPort SG_IO in a disposable QEMU guest with a real TAP."""
from pathlib import Path
import argparse
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser(description=__doc__)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--out", type=Path, default=Path("out/bluescsi-test"))
a = ap.parse_args()
out = a.out
out.mkdir(parents=True, exist_ok=True)
mock = out / "wifi-mock"
subprocess.run(["docker", "run", "--rm", "-v", f"{Path.cwd()}:/src:ro", "-v", f"{out.resolve()}:/out", "-w", "/src",
                "apple-linux-build", "m68k-linux-gnu-gcc", "-m68030", "-Os", "-static", "-Wall",
                "tools/nettest/bluescsi-mock.c", "-o", "/out/wifi-mock"], check=True)
disk = a.disk
d = Desk(str(out), [disk, disk], hfs=disk, geometry="800x600x24",
         downloads=[mock], append="desktop rootshell", kernel=a.kernel, initrd=a.initrd)


def check(msg, ok):
    d.step(msg, ok)
    if not ok:
        d.screen("failed")
        raise SystemExit(1)


def join(key, save=False):
    d.click(273, 151)
    d.type(key)
    if save:
        d.click(216, 384)
    d.screen("masked")
    d.click(513, 349)
    time.sleep(2)
    return d.sh("bluescsi-wifi status")


def password_field(frame):
    w, _, pix = frame
    return b"".join(pix[3*(y*w+297):3*(y*w+390)] for y in range(284, 298))


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 300, 1))
    d.serial().sendall(b"\n")
    check("Shell ready", d.wait_for(lambda: "root@copland" in d.log_text(), 45, 0.3))
    check("Ignore SCSI disks", "absent" in d.sh("test ! -S /run/bluescsi-wifi.sock && echo absent"))
    d.sh("cd /root && tar xf /dev/sdd && chmod 700 wifi-mock; "
         "/root/wifi-mock run >/tmp/mocklog 2>&1 & true")
    check("DaynaPort TAP", d.wait_log("/tmp/mocklog", "bswifi0 ready", 20))
    check("Prefer firmware-connected second adapter before scan or join",
          "Guest" in d.sh("bluescsi-wifi status") and "using /dev/sg1" in d.sh("cat /tmp/mocklog"))
    check("No duplicate MAC worker", "skipping duplicate MAC" in d.sh("cat /tmp/mocklog")
          and "bswifi2" not in d.sh("ifconfig -a"))
    check("Independent SCSI targets", "SCSI 4" in d.sh("bluescsi-wifi status") and
          "SCSI 2" in d.sh("bluescsi-wifi -i bswifi1 status") and
          "Not associated" in d.sh("bluescsi-wifi -i bswifi1 status"))
    check("Independent scan", "Adapter declined" in d.sh("bluescsi-wifi -i bswifi1 scan 2>&1"))
    check("No imported credentials", "absent" in d.sh("test ! -d /etc/bluescsi-wifi && echo absent"))
    check("Set test address", "192.0.2.2" in d.sh("ifconfig bswifi0 192.0.2.2 netmask 255.255.255.0 up; "
                                                 "ifconfig bswifi0"))
    check("Non-root denied", "unavailable" in d.sh("su mac -c 'bluescsi-wifi scan' 2>&1"))
    check("Rejected start ignores stale results", "Adapter declined" in d.sh("bluescsi-wifi scan 2>&1"))
    scan = d.sh("bluescsi-wifi scan")
    check("Active scan recovers from poll and read errors", "Orchard Lab" in scan)
    check("Persistent truncation", "Invalid scan results" in d.sh("bluescsi-wifi scan 2>&1"))
    scan = d.sh("bluescsi-wifi scan")
    check("CLI scan", "secured  Orchard Lab" in scan and "open     Guest" in scan)
    d.ptr_home()
    d.point_to_panel("Network")
    d.release()
    time.sleep(1)
    d.screen("ethernet")
    check("Two extra adapters", "eth2" in d.sh("ifconfig -a"))
    d.click(590, 89)
    d.ptr_to(604, 370)
    first = d.screen("eth1")
    d.click(489, 89)
    d.ptr_to(604, 370)
    second = d.screen("eth2")
    def hardware_address(frame):
        w, _, pix = frame
        return b"".join(pix[3*(y*w+380):3*(y*w+580)] for y in range(237, 255))
    check("Distinct card addresses", hardware_address(first) != hardware_address(second))
    d.click(209, 89)
    d.click(485, 89)  # Wi-Fi
    d.click(385, 350)  # Scan
    time.sleep(2)
    d.screen("scan")
    d.click(273, 151)
    d.type("erase123")
    field = password_field(d.screen("before-switch"))
    check("Password field populated before switching tabs", field.count(0) > 3*14 and 255 in field)
    d.click(265, 89)
    d.click(485, 89)
    time.sleep(1)
    # Blank password field after changing tabs. No text or caret.
    check("Clear password on tab switch", password_field(d.screen("returned")) == b"\xff" * len(field))
    check("Bad key rejected", "Join failed" in join("badpass1"))
    d.screen("rejected")
    check("Panel join", "Orchard Lab" in join("test1234", save=True))
    check("One private profile", "-rw-------" in d.sh("ls -l /etc/bluescsi-wifi/0-0-4-0") and
          "absent" in d.sh("test ! -e /etc/bluescsi-wifi/0-0-2-0 && echo absent"))
    d.screen("joined")
    d.note(d.sh("ifconfig bswifi0; cat /tmp/mocklog"))
    check("Receive batch and transmit ARP reply", d.wait_log("/tmp/mocklog", "ARP round trip passed", 10))
    # The quiet ramp (macbox/bluescsi_poll.h), off by default: desk's two
    # hint files made by hand, one frame sent (a single ARP request), and
    # bswifi0's reads counted for 5 s after it, with the A/B switch
    # /etc/bluescsi-wifi-quiet-ramp at 150, at 0 (linear) and at "200 any"
    # without the busy file. The mock answers at once, so the counts are
    # higher than on a board; only their ratio matters.
    def reads_after_frame(switch):
        d.sh(f"echo '{switch}' > /etc/bluescsi-wifi-quiet-ramp; sleep 4")  # looked at every 3 s
        before = int(d.sh("cat /run/mock-reads").split()[-1])
        d.sh("arping -c 1 -w 1 -I bswifi0 192.0.2.9 >/dev/null 2>&1; sleep 4")
        return int(d.sh("cat /run/mock-reads").split()[-1]) - before
    check("Quiet ramp off by default", d.wait_log("/tmp/mocklog", "bswifi0 quiet ramp off", 2))
    d.sh("touch /run/desk/quiet /run/desk/busy")
    ramped = reads_after_frame("150")
    check("Switch read, with read counts",
          d.wait_log("/tmp/mocklog", "quiet ramp x1.50 while busy ./etc/bluescsi-wifi-quiet-ramp.; reads [0-9]", 10))
    check("Quiet ramp on while the Mac is busy", d.wait_log("/tmp/mocklog", "quiet ramp on .the Mac is busy.", 10))
    linear = reads_after_frame("0")
    check("Linear switch read", d.wait_log("/tmp/mocklog", "quiet ramp x0.00 off ./etc/bluescsi-wifi-quiet-ramp.", 10))
    d.sh("rm -f /run/desk/busy")
    any2 = reads_after_frame("200 any")
    check("Any switch read", d.wait_log("/tmp/mocklog", "quiet ramp x2.00 any ./etc/bluescsi-wifi-quiet-ramp.", 10))
    d.sh("rm -f /etc/bluescsi-wifi-quiet-ramp; sleep 4")
    d.note(d.sh("grep 'quiet ramp' /tmp/mocklog"))
    d.note(f"reads of bswifi0 in 5 s after a frame sent, quiet: ramp x1.5 busy {ramped}, linear {linear}, x2 any {any2}")
    check(f"Fewer reads with the ramp ({ramped} against {linear})", 0 < ramped < linear * 3 // 4)
    check(f"Fewest with x2 any ({any2})", 0 < any2 <= ramped)
    d.sh("rm -f /run/desk/quiet")
    d.click(248, 168)
    d.click(513, 349)
    time.sleep(2)
    check("Open network", "Guest" in d.sh("bluescsi-wifi status"))
    d.click(399, 383)
    time.sleep(2)
    check("Saved password recall", "Orchard Lab" in d.sh("bluescsi-wifi status"))
    d.click(533, 383)
    time.sleep(1)
    check("Forget password", "absent" in d.sh("test ! -e /etc/bluescsi-wifi/0-0-4-0 && echo absent"))
    check("Ethernet preserved", "10.0.2.15" in d.sh("ifconfig eth0"))
    check("No passphrase in logs", "test1234" not in d.sh("cat /tmp/mocklog /run/desk/desk.log"))
    d.sh("ifconfig eth0 0.0.0.0; ifconfig bswifi0 0.0.0.0")
    check("DHCP over zero-BSSID target after Ethernet goes away",
          d.wait_log("/tmp/mocklog", "DHCP request over SCSI", 45))
finally:
    d.finish()
