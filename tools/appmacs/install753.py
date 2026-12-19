#!/usr/bin/env python3
"""Run the interactive Apple Installer or first boot in disposable QEMU."""
import argparse
from pathlib import Path
import subprocess
import time

from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("source", help="staging disk for installation, installed disk for first boot")
parser.add_argument("output", type=Path, help="new raw disk to export after clean shutdown")
parser.add_argument("--target", help="blank target for installation")
args = parser.parse_args()
work = Path(str(args.output) + ".qemu")
if args.output.exists() or work.exists():
    parser.error("Choose a fresh output name")
work.mkdir(parents=True)
disks = [args.source] + ([args.target] if args.target else [])
guest = Desk(str(work), disks, geometry="800x600x8", append="rootshell", interactive=True)
try:
    if not guest.wait_for(lambda: "rcS: done" in guest.log_text(), 90, 1):
        raise SystemExit("Linux failed to boot")
    guest.serial().sendall(b"\n")
    time.sleep(1)
    if args.target:
        guest.sh("sed -i '/^disk /a disk /dev/sdb' /etc/macbox/prefs")
    print("Use Special > Shut Down in the Mac Finder when finished.")
    result = guest.sh("ulimit -s 512; macbox --config /etc/macbox/prefs --user mac "
                      ">/tmp/mac.log 2>&1; rc=$?; sync; echo exit-$rc", timeout=7200)
    if "exit-80" not in result.splitlines():
        raise SystemExit("Expected Mac shutdown. Preserved QEMU overlays in " + str(work))
finally:
    guest.finish()
subprocess.run(["qemu-img", "convert", "-O", "raw", guest.ovls[-1], args.output], check=True)
