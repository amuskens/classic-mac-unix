#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot with an SCC that never drains (patches/kernel/0200), in QEMU q800.

  python3 tools/scc-dead-test/qemu-test.py --kernel K [--dead] [--out DIR]

Build the test kernel with
  KERNEL_EXTRA=tools/scc-dead-test/kernel scripts/build.sh   (out/vmlinux-test)
Its head.S serial_putc polls a zeroed word instead of the SCC, and its
pmz_console_putchar() never sees the transmit buffer empty. The tty path
of ttyS0 is untouched, so rcS and a root shell still reach the serial
port. Checks: the boot reaches the shell; with --dead, no kernel line
reaches the serial port and the kernel log has the "does not drain"
notice; without --dead, the head.S letters and the kernel log are on the
serial port. QEMU time is not a real Mac's.
"""
import argparse, os, re, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--kernel", required=True)
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--dead", action="store_true", help="kernel built with the test patch")
ap.add_argument("--out", default="out/scc-dead-test")
ap.add_argument("--ram", type=int, default=128)
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, "tools/appmacs")
from qemulib import Qemu

q = Qemu(a.out, [], ram=a.ram, kernel=a.kernel, initrd=a.initrd)
ok = True

def check(name, cond, detail=""):
    global ok
    ok &= bool(cond)
    q.note(f"{'PASS' if cond else 'FAIL'}: {name} {detail}")

t0 = time.time()
up = q.pump(b"Copland OS - booted", 600)
check("boot reaches rcS", up, f"after {time.time() - t0:.0f} s of host time")
time.sleep(20)
q.pump(None, 1)
early = open(f"{q.out}/serial.log", "rb").read().decode(errors="replace")
early = early[:early.find("Copland OS - booted")] if "Copland OS - booted" in early else early
out = q.sh("cat /proc/uptime; dmesg | grep -c .; dmesg | grep pmac_zilog; dmesg | grep -c 'Run /init'", 120) or ""
q.note("guest: " + out.replace("\n", " | "))
check("root shell answers", "Run /init" in early or out.strip().endswith("1"), "")
if a.dead:
    check("no kernel log line on the serial port", not re.search(r"^\[ *\d+\.\d+\]", early, re.M))
    check("no head.S letters on the serial port", "ABCFGHIJK" not in early)
    check("the kernel log names the dead port", "does not drain" in out)
else:
    check("head.S letters on the serial port", "ABCFGHIJK" in early)
    check("kernel log on the serial port", "Linux version" in early and "Run /init" in early)
    check("no drain notice", "does not drain" not in out)
q.shot("screen")
q.quit()
q.note("RESULT: " + ("PASS" if ok else "FAIL"))
sys.exit(0 if ok else 1)
