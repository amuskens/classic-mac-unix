"""Launch a 68k application outside ~/Mac and verify its File Manager reads.

Run from the repo root after building the QEMU kernel, initramfs and System
7.5.3 disks. Set RETRO68 to the toolchain directory if it is elsewhere.
Use --hfs or --cdrom to exercise Finder and its Applications alias on
read-only HFS media. The default tests desk-import from ~/Downloads.
"""
import argparse
import os
from pathlib import Path
import runpy
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--console", default="out/system753/console.dsk")
parser.add_argument("--base", default="out/system753/finder.dsk")
parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
source = parser.add_mutually_exclusive_group()
source.add_argument("--shared", action="store_true", help="control run inside ~/Mac, bypassing staging")
source.add_argument("--hfs", action="store_true", help="launch from read-only HFS, then via its alias")
source.add_argument("--cdrom", action="store_true", help="repeat the HFS test on an emulated SCSI CD")
parser.add_argument("--out", type=Path, help="directory for the test application, overlays and logs")
args = parser.parse_args()
suffix = "-cdrom" if args.cdrom else "-hfs" if args.hfs else "-shared" if args.shared else ""
out = args.out or Path("out/finder-relative-files" + suffix)
out.mkdir(parents=True, exist_ok=True)
retro = Path(os.environ.get("RETRO68", Path.home() / "repo/toolchain/Retro68-build/toolchain"))
code = out / "RelativeFiles.code.bin"
app = out / "RelativeFiles.bin"
subprocess.run([retro / "bin/m68k-apple-macos-gcc", "-O2", "-Wall", "-o", code,
                Path(__file__).with_name("relative-files.c")], check=True)
subprocess.run([retro / "bin/Rez", retro / "RIncludes/Retro68APPL.r", "-I", retro / "RIncludes",
                "--copy", code, "-o", app, "-t", "APPL", "-c", "RFlT"], check=True)


def hfs_disk():
    macbinary = runpy.run_path("scripts/penguin-setup.py")["macbinary"]
    disk = out / "external.dsk"
    with tempfile.TemporaryDirectory(dir=out) as tmp:
        # hfsutils keeps the current volume in HOME. Never touch the user's
        # hmount session, even if construction fails halfway through.
        def run(*cmd):
            subprocess.run(cmd, check=True, env=dict(os.environ, HOME=str(Path(tmp).resolve())))

        with disk.open("wb") as stream:
            stream.truncate(4 << 20)
        run("hformat", "-l", "External", disk)
        try:
            run("hmkdir", ":Game")
            run("hmkdir", ":Game:Assets")
            run("hcopy", "-m", app, ":Game:RelativeFiles")
            for name, data, fork, path in [(b"Game Data", b"GAME", b"", ":Game:"),
                                            (b"Map", b"LAND", b"FORK", ":Game:Assets:")]:
                item = Path(tmp) / "asset.bin"
                item.write_bytes(macbinary(name, b"DATA", b"RFlT", 0, data, fork))
                run("hcopy", "-m", item, path)
        finally:
            run("humount")
    return disk


def local_launch():
    d.import_files()
    folder = "Mac/Game" if args.shared else "Downloads/Game"
    setup = d.sh("su mac -c 'cd ~ && "
                 f"macexpand Mac/Downloads/RelativeFiles.bin {folder} && "
                 f"cd {folder} && test -s .rsrc/RelativeFiles && mkdir -p Assets/.rsrc && "
                 "printf GAME > \"Game Data\" && printf LAND > Assets/Map && "
                 "printf FORK > Assets/.rsrc/Map' && echo ready")
    if "ready" not in setup:
        raise RuntimeError(setup)
    d.sh(f"su mac -c 'desk-import app /home/mac/{folder}/RelativeFiles' "
         ">/tmp/relative.log 2>&1 & true")


def guest_reads(label):
    report = "/home/mac/Mac/RelativeResults"
    if not d.wait_log(report, ".", 100, 1):
        d.note(d.sh("cat /tmp/relative.log; tail -30 /var/log/macbox-box*.log; ls -l /home/mac/Mac"))
        raise RuntimeError("No report from the guest application")
    result = d.sh("cat " + report).strip()
    ok = result == "sibling=0 nested=0 resource=0 parent=0"
    d.step(label, ok, result)
    if not ok:
        raise SystemExit(1)


def clear_report():
    if "ready" not in d.sh("su mac -c ': > ~/Mac/RelativeResults' && echo ready"):
        raise RuntimeError("Cannot create report on Unix share")


def hfs_launch():
    volume = "/Volumes/Macintosh HD"
    device = "/dev/sdc"
    if args.cdrom:
        # QEMU's finder-hfs boot skips S48volumes. Use its read-only loop
        # arrangement to give HFS 512-byte reads from a 2048-byte CD drive.
        volume = "/Volumes/SCSI/sr0/External"
        device = "/dev/loop"
        result = d.sh(f"mkdir -p {volume} && loop=$(losetup -f) && losetup -r $loop /dev/sr0 && "
                      f"mount -t hfs -o ro,nodev,nosuid,noexec,uid=501,gid=20 $loop {volume} && "
                      "chgrp admin $loop && chmod 0440 $loop && echo mounted")
        if "mounted" not in result:
            raise RuntimeError(result)
    if "type hfs (ro," not in d.sh(f"mount | grep {device}"):
        raise RuntimeError("No read-only HFS disk")
    folder = volume + "/Game"
    d.ptr_home()
    d.click(632, 500)
    d.key("meta_l-shift-g", .6)
    if not d.wait_log("/run/desk/desk.log", 'client Finder: window .*"Go to Folder"', 8, 1):
        raise RuntimeError("Cannot open Go to Folder")
    d.type(folder)
    d.key("ret", .8)
    if not d.wait_log("/run/desk/desk.log", 'client Finder: window .*"Game"', 8, 1):
        raise RuntimeError("Cannot navigate to the HFS application folder")
    d.key("meta_l-f")
    d.type("relative")
    d.key("ret")
    d.key("meta_l-o")
    guest_reads("HFS application")

    alias = "/home/mac/Mac/Applications/RelativeFiles"
    target = d.sh("readlink " + alias).strip()
    ok = target == folder + "/RelativeFiles"
    d.step("Applications alias retains HFS target", ok, target)
    if not ok:
        raise RuntimeError("Missing or incorrect Applications alias")
    # Finder Quick Search indexes Applications. Require a second run of
    # the 68k executable, not just another launch request.
    clear_report()
    d.key("meta_l-spc", .6)
    if not d.wait_log("/run/desk/desk.log", 'client Finder: window .*"Quick Search"', 8, 1):
        raise RuntimeError("Cannot open Quick Search")
    d.type("relative")
    d.key("ret")
    guest_reads("Applications alias")


d = Desk(str(out), [args.console, args.base], geometry="800x600x24", initrd=args.initrd,
         hfs=hfs_disk() if args.hfs else args.console, cdrom=hfs_disk() if args.cdrom else None,
         downloads=[] if args.hfs or args.cdrom else [app])
try:
    boot = d.wait_for(lambda: d.qemu.poll() is not None or "rcS: done" in d.log_text(), 90, 1)
    if not boot or d.qemu.poll() is not None:
        raise RuntimeError("QEMU boot failed, see qemu.out and serial.log")
    d.serial().sendall(b"\n")
    time.sleep(1)
    clear_report()
    if args.hfs or args.cdrom:
        hfs_launch()
    else:
        local_launch()
        guest_reads("Guest File Manager reads")
except Exception:
    if d.qemu.poll() is None:
        d.screen("failure")
    raise
finally:
    d.finish()
