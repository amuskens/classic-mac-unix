#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot a q800 under the wakepath plugin and run wakecnt (README.md).

  run.py OUT VMLINUX INITRD PLUGIN [WAKECNT ARGS...]

INITRD must hold /wakecnt. Writes OUT/wake.dump (the plugin's windows),
OUT/wakecnt.out and OUT/serial.log. -icount shift=6,sleep=off.
"""
import os, subprocess, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
import qemulib  # noqa: E402

out, vmlinux, initrd, plugin = (os.path.abspath(p) for p in sys.argv[1:5])
args = " ".join(sys.argv[5:]) or "-n 300 -t 20 -r 2"
os.makedirs(out, exist_ok=True)
real = subprocess.Popen


def popen(cmd, *a, **k):
    if cmd and cmd[0] == "qemu-system-m68k":
        cmd = cmd + ["-plugin", f"{plugin},out={out}/wake" + (("," + os.environ["PLUGIN_ARGS"]) if os.environ.get("PLUGIN_ARGS") else "")]
    return real(cmd, *a, **k)


qemulib.subprocess.Popen = popen
q = qemulib.Qemu(out, [], ram=int(os.environ.get("RAM", "64")), kernel=vmlinux, initrd=initrd,
                 icount="6,sleep=off", append=os.environ.get("APPEND", ""))
try:
    assert q.pump(b"Copland OS - booted", 900), "no boot"
    time.sleep(10)
    q.pump(None, 1)
    r = q.sh("uname -v; cat /proc/interrupts; /wakecnt " + args + "; echo rc=$?; cat /proc/interrupts", 7200)
    open(os.path.join(out, "wakecnt.out"), "w").write(r or "")
    print(r)
finally:
    q.quit()
