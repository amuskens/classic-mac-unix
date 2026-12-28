#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""A panic while the desktop holds the console shows on the screen
(patches/kernel/0201), in QEMU q800.

  python3 tools/oops-screen-test/qemu-test.py [--kernel K] [--off] [--out DIR]

Boots "desktop rootshell", waits for desk to own the screen (KD_GRAPHICS),
takes a screenshot, panics the kernel with "echo c > /proc/sysrq-trigger"
from the root shell on the serial port and takes another. With 0201 the
second shows the console text ending in the panic; --off boots with
vt.oops_to_text=0 and the second screenshot must still be the desktop.
Checks the serial log for the panic, the build ID in the rcS banner and
the oops line, and how much of the screen changed. Look at the PNGs too.
"""
import argparse, os, re, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--off", action="store_true", help="boot with vt.oops_to_text=0")
ap.add_argument("--out", default="out/oops-screen-test")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, "tools/appmacs")
from qemulib import Qemu, ppm

append = "desktop" + (" vt.oops_to_text=0" if a.off else "")
q = Qemu(a.out, [], ram=128, append=append, kernel=a.kernel, initrd=a.initrd)
ok = True

def check(name, cond, detail=""):
    global ok
    ok &= bool(cond)
    q.note(f"{'PASS' if cond else 'FAIL'}: {name} {detail}")

check("boot reaches rcS", q.pump(b"Copland OS - booted", 600))
banner = q.buf.decode(errors="replace")
q.pump(None, 5)
deadline = time.time() + 300
desk = ""
while time.time() < deadline:
    desk = q.sh("pidof desk; cat /sys/class/graphics/fb0/name 2>/dev/null", 30) or ""
    if re.search(r"^\d+", desk.strip(), re.M):
        break
    time.sleep(5)
check("desk is running", re.search(r"^\d+", desk.strip(), re.M), desk.strip().replace("\n", " "))
time.sleep(30)            # let desk paint its screen
before = ppm(q.shot("before"))[2]
uts = (q.sh("uname -v", 30) or "").strip()
q.note(f"uname -v: {uts}")
q.p.stdin.write(b"echo c > /proc/sysrq-trigger\n")
panicked = q.pump(b"Kernel panic - not syncing", 120)
check("kernel panicked", panicked)
q.pump(None, 10)
after = ppm(q.shot("after"))[2]
changed = sum(1 for i in range(0, min(len(before), len(after)), 3) if before[i:i + 3] != after[i:i + 3])
frac = changed / (len(after) // 3)
log = open(f"{q.out}/serial.log", "rb").read().decode(errors="replace")
bid = re.search(r"#(\S+)", uts)
if bid:
    check("build ID in the panic report", ("Kernel 6.18.68 #" + bid.group(1)) in log, bid.group(1))
    check("build ID in the rcS banner", ("kernel 6.18.68 #" + bid.group(1)) in log)
if a.off:
    check("screen still shows the desktop", frac < 0.02, f"{frac:.1%} of pixels changed")
else:
    check("screen changed to the console", frac > 0.10, f"{frac:.1%} of pixels changed")
q.quit()
q.note("RESULT: " + ("PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
