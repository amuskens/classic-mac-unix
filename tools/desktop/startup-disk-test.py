#!/usr/bin/env python3
"""Exercise Startup Disk with a Copland HDA at ID 3 and another boot disk at 0.

Each image is behind a disposable overlay. A bare HFS volume at ID 1
has no SCSI driver and must not be offered as a startup disk.
"""
import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

LOG = "/run/desk/desk.log"


def run(d, original):
    def check(message, ok):
        d.step(message, ok)
        if not ok:
            d.screen("failure")
            raise RuntimeError(message)

    def saved(expected):
        return d.wait_for(lambda: Path(d.pram).read_bytes() == expected, 12, 0.25)

    check("Login", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    check("Finder running", d.wait_log(LOG, "client Finder: window", 30, 1))
    check("SCSI ID 3 is the third Linux disk", d.sh("cat /etc/macbox/bootvol").strip() == "/dev/sdc3")
    d.ptr_home()
    d.ptr_to(13, 10)
    d.press()
    d.ptr_to(70, 60)
    d.ptr_to(205, 60)
    d.ptr_to(245, 204)
    d.screen("menu")
    d.release()
    check("Native Startup Disk window", d.wait_log(LOG, "client Startup Disk: window", 15, 1))
    time.sleep(2)
    d.screen("before")
    d.click(190, 147)       # SCSI ID 0
    d.click(462, 337)
    d.screen("confirm")
    d.key("ret")            # Cancel is the safe default
    d.screen("cancel")
    check("Cancel preserved all 256 bytes", Path(d.pram).read_bytes() == original)
    d.click(462, 337)
    d.click(330, 337)
    alternate = original[:123] + b"\xdf" + original[124:]
    check("Saved ID 0, all other PRAM unchanged", saved(alternate))
    d.screen("alternate")
    d.key("esc")
    d.sh("desk startup-disk >/dev/null 2>&1 & true")
    check("Reopened panel", d.wait_log(LOG, "client Startup Disk: window", 15, 1, count=2))
    time.sleep(2)
    d.screen("reopened")
    # The saved ID 0 should be selected. One step down skips the raw
    # volume at ID 1 and the gap at ID 2, reaching Copland at ID 3.
    d.key("down")
    d.key("ret")
    d.key("tab")
    d.key("ret")
    check("Restored ID 3 by keyboard and verified all PRAM bytes", saved(original))
    d.click(158, 337)
    time.sleep(2)
    d.screen("restored")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("copland", type=Path, help="HDA with adjacent build.log")
    parser.add_argument("alternate", type=Path, help="A different SCSI disk with a bootable HFS partition")
    parser.add_argument("bare", type=Path, help="Bare HFS image without an Apple driver")
    parser.add_argument("--out", type=Path, default=Path("out/startup-disk-test"))
    parser.add_argument("--kernel", default="out/vmlinux")
    args = parser.parse_args()
    build = args.copland.with_name("build.log").read_text(errors="replace")
    cmd = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    data = bytearray(range(256))
    data[12:16] = b"NuMc"
    data[120:124] = bytes.fromhex("ffffffdc")
    data[138] = 0x45
    desk = Desk(args.out, [args.alternate, args.bare, None, args.copland],
                geometry="640x480x8", ram=48, kernel=args.kernel, initrd=None,
                append=cmd, ethernet="none", icount="shift=8,sleep=off", pram=bytes(data))
    try:
        run(desk, bytes(data))
    finally:
        desk.finish()
