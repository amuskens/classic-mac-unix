"""Simulate DaynaPort SG_IO in a disposable QEMU guest with a real TAP."""
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/bluescsi-test")
out.mkdir(parents=True, exist_ok=True)
mock = out / "wifi-mock"
subprocess.run(["docker", "run", "--rm", "-v", f"{Path.cwd()}:/src", "-w", "/src",
                "apple-linux-build", "m68k-linux-gnu-gcc", "-m68030", "-Os", "-static", "-Wall",
                "tools/nettest/bluescsi-mock.c", "-o", str(mock)], check=True)
disk = "images/system753.dsk"
d = Desk(str(out), [disk, disk], hfs=disk, geometry="800x600x24",
         downloads=[mock], append="desktop rootshell")


def check(msg, ok):
    d.step(msg, ok)
    if not ok:
        d.screen("failed")
        raise SystemExit(1)


def join(key):
    d.click(273, 151)
    d.type(key)
    d.screen("masked")
    d.click(513, 349)
    time.sleep(2)
    return d.sh("bluescsi-wifi status")


try:
    check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
    d.serial().sendall(b"\n")
    check("Shell ready", d.wait_for(lambda: "root@copland:" in d.log_text(), 45, 0.3))
    check("Ignore SCSI disks", "absent" in d.sh("test ! -S /run/bluescsi-wifi.sock && echo absent"))
    d.sh("cd /root && tar xf /dev/sdd && chmod 700 wifi-mock; "
         "/root/wifi-mock run --no-dhcp >/tmp/mocklog 2>&1 & true")
    check("DaynaPort TAP", d.wait_log("/tmp/mocklog", "bswifi0 ready", 20))
    check("Prefer firmware-connected second adapter before scan or join",
          "Guest" in d.sh("bluescsi-wifi status") and "using /dev/sg1" in d.sh("cat /tmp/mocklog"))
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
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 59)
    d.ptr_to(200, 59)
    d.ptr_to(235, 59)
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
    d.click(265, 89)
    d.click(485, 89)
    time.sleep(1)
    w, h, pix = d.screen("returned")
    # Blank password field after changing tabs. No text or caret.
    check("Clear password on tab switch", len(set(b"".join(
        pix[3*(y*w+297):3*(y*w+390)] for y in range(284, 298)))) == 1)
    check("Bad key rejected", "Join failed" in join("badpass1"))
    d.screen("rejected")
    check("Panel join", "Orchard Lab" in join("test1234"))
    d.screen("joined")
    d.note(d.sh("ifconfig bswifi0; cat /tmp/mocklog"))
    check("Receive batch and transmit ARP reply", d.wait_log("/tmp/mocklog", "ARP round trip passed", 10))
    d.click(248, 168)
    d.click(513, 349)
    time.sleep(2)
    check("Open network", "Guest" in d.sh("bluescsi-wifi status"))
    check("Ethernet preserved", "10.0.2.15" in d.sh("ifconfig eth0"))
    check("No passphrase in logs", "test1234" not in d.sh("cat /tmp/mocklog /run/desk/desk.log"))
finally:
    d.finish()
