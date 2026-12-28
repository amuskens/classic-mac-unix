#!/usr/bin/env python3
"""QEMU q800 test of the first-boot ROM import (docs/universal-image.md,
"Beta images without a ROM").

  KERNEL=out/vmlinux INITRD=out/initramfs.cpio.gz \\
    python3 macbox/romimport/qemu-test.py --rom ROM [--rom-d ROM] [--out DIR]

INITRD must come from NO_ROM=1 scripts/build.sh. ROM is a class A ROM file
the owner already has (images/quadra.rom); --rom-d a class D one (a IIcx
ROM). Each is copied only into a throwaway HFS volume under OUT, which the
test deletes at the end; nothing of it is kept or committed.

One boot with "desktop macbox rootshell", sda a qcow2 overlay of the System
7.5.3 disk (MacBox's Mac disk), sdb an HFS volume with ":Mac ROM" (class
A), sdc one with ":Desktop Folder:Mac ROM" (class D). An initramfs boot
has no /etc/macbox/bootvol, so S04macrom first finds nothing; the test
then names sdc and sdb as the startup volume in turn and runs S04macrom
again, as a disk boot would at startup. Checks:

  1. the image has no ROM and no widgets.bin; the desktop starts anyway;
     /run/copland/rom says absent; no macbox runs
  2. class D on the volume: refused, state=unusable, no ROM
  3. class A: installed root's, 0444, one link, the same bytes
  4. MacBox starts with it (macbox-start for the desktop's user) and
     jumps into the ROM; a screenshot of the desktop with Mac OS
"""
import argparse, os, re, shutil, subprocess, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "tools", "appmacs"))
from qemulib import Qemu

ap = argparse.ArgumentParser()
ap.add_argument("--rom", required=True)
ap.add_argument("--rom-d")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--out", default="out/romimport-qemu")
a = ap.parse_args()
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
results = []
report = open(f"{OUT}/report.txt", "w")


def note(t):
    print(t, flush=True)
    report.write(t + "\n"); report.flush()


def step(name, ok, detail=""):
    results.append(bool(ok))
    note(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail.strip()) if detail else ''}")


def hfs(img, path, src, folder=None):
    home = f"{OUT}/hfshome"
    os.makedirs(home, exist_ok=True)
    env = dict(os.environ, HOME=home)
    with open(img, "wb") as f:
        f.truncate(4 << 20)
    run = lambda *c: subprocess.run(c, env=env, check=True, capture_output=True)
    run("hformat", "-l", "MacOS", img)
    run("hmount", img)
    if folder:
        run("hmkdir", ":" + folder)
    run("hcopy", "-r", src, path)
    run("humount")


vols = [f"{OUT}/vol-a.hfs", f"{OUT}/vol-d.hfs"]
hfs(vols[0], ":Mac ROM", a.rom)
if a.rom_d:
    hfs(vols[1], ":Desktop Folder:Mac ROM", a.rom_d, "Desktop Folder")
else:
    hfs(vols[1], ":Read Me", __file__)
rom_sum = subprocess.run(["cksum", a.rom], capture_output=True, text=True).stdout.split()[:2]

ovl = f"{OUT}/disk0.qcow2"
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
q = Qemu(OUT, [(ovl, "qcow2"), (vols[0], "raw"), (vols[1], "raw")], ram=128,
         append="desktop macbox", kernel=os.environ.get("KERNEL", "out/vmlinux"),
         initrd=os.environ.get("INITRD", "out/initramfs.cpio.gz"))
try:
    ok = q.pump(b"rcS: done", 900)
    step("boots to the end of rcS", ok)
    q.pump(b"# ", 30)
    sh = q.sh
    out = sh("ls /etc/macbox/ROM /usr/share/desktop/widgets.bin 2>&1; ls -l /usr/sbin/macrom-import")
    step("no ROM and no widgets.bin in the image", out and out.count("No such file") == 2 and "macrom-import" in out, out)
    out = sh("for i in $(seq 60); do [ -S /run/desk/socket ] && break; sleep 1; done; ls -l /run/desk/socket; pidof desk")
    step("the desktop starts without a ROM", out and re.search(r"^srw.* /run/desk/socket", out, re.M), out)
    out = sh("cat /run/copland/rom; echo macbox-pids=[$(pidof macbox)]")
    step("S04macrom at boot: absent, no Mac", out and "state=absent" in out and "macbox-pids=[]" in out, out)
    out = sh("stat -c '%n %u:%g %a' /dev/sdb /dev/sdc")
    step("the volumes' devices are root's: no user can put a ROM on them from Linux",
         out and all(l.split()[1] == "0:0" and int(l.split()[2], 8) & 0o022 == 0
                     for l in out.strip().splitlines() if l.startswith("/dev/")), out)
    q.pump(None, 5)
    q.shot("desktop-no-rom")
    if a.rom_d:
        out = sh("echo /dev/sdc > /etc/macbox/bootvol; /etc/init.d/S04macrom; cat /run/copland/rom; ls /etc/macbox/ROM 2>&1")
        step("class D on the startup volume: refused, desktop only",
             out and "state=unusable" in out and "No such file" in out and "work without it" in out, out)
    out = sh("echo /dev/sdb > /etc/macbox/bootvol; /etc/init.d/S04macrom; cat /run/copland/rom; "
             "stat -c '%u:%g:%a:%h' /etc/macbox/ROM; cksum /etc/macbox/ROM", 300)
    step("class A on the startup volume: installed root's, 0444, one link",
         out and "state=installed" in out and "0:0:444:1" in out and " ".join(rom_sum) in out, out)
    out = sh("/etc/init.d/S04macrom; echo s04-rc=$?")
    step("S04macrom again: nothing to do", out is not None and out.strip().endswith("s04-rc=0") and "Mac ROM" not in out, out)
    sh("rm /etc/macbox/bootvol; (macbox-start mac > /tmp/mb.log 2>&1 &)")
    # macbox-supervise sends macbox's output to /var/log/macbox.log. The
    # patterns are written so that the echoed command line cannot match
    # them (a long echoed line wraps and is not always cut off).
    found = None
    end = time.time() + 240
    while time.time() < end and not found:
        out = sh("grep -m1 'jumping[ ]into ROM' /var/log/macbox.log")
        found = re.search(r"macbox: jumping into ROM at 0x[0-9a-f]+", out or "")
        q.pump(None, 3)
    step("MacBox starts with the imported ROM", found,
         found.group(0) if found else sh("tail -20 /tmp/mb.log /var/log/macbox.log"))
    q.pump(None, 60)
    out = sh("echo macbox-pids=$(pidof macbox); tail -5 /var/log/macbox.log")
    step("MacBox still runs after 60 s", re.search(r"macbox-pids=\d", out or ""), out)
    q.shot("desktop-macos")
finally:
    q.quit()
    for v in vols:
        if os.path.exists(v):
            os.unlink(v)
    shutil.rmtree(f"{OUT}/hfshome", ignore_errors=True)
    if os.path.exists(ovl):
        os.unlink(ovl)
note(f"{sum(results)}/{len(results)} passed")
sys.exit(0 if results and all(results) else 1)
