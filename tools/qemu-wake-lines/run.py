#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Boot a q800 under m68kwake with a root shell, run a command (the wake
probe), and keep the trace of the timed wakes it makes. Counts only.

  run.py OUT VMLINUX INITRD PLUGIN WAKE_HEX 'COMMAND'

INITRD must already hold the program COMMAND runs. Writes OUT/serial.log
and OUT/wake.trace. QEMU is quit at the end (and on any error).
"""
import os, subprocess, sys, time
out, vml, initrd, plugin, wake, command = sys.argv[1:7]
os.makedirs(out, exist_ok=True)
trace = os.path.join(out, "wake.trace")
arm = trace + ".arm"
if os.path.exists(arm):
    os.unlink(arm)
cmd = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", "128", "-kernel", vml, "-initrd", initrd,
       "-append", "console=tty0 console=ttyS0 rootshell", "-display", "none", "-serial", "stdio",
       "-g", "800x600x8", "-nic", "user,model=dp83932",
       "-plugin", f"{plugin},out={trace},wake={wake},nwin={os.environ.get('NWIN','300')},nbase={os.environ.get('NBASE','600')}"]
p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(p.stdout.fileno(), False)
log = open(os.path.join(out, "serial.log"), "wb")
buf = b""


def pump(marker, timeout):
    global buf
    end = time.time() + timeout
    while time.time() < end:
        try:
            c = p.stdout.read(65536)
        except BlockingIOError:
            c = None
        if c:
            log.write(c); log.flush(); buf += c
            i = buf.find(marker)
            if i >= 0:
                buf = buf[i + len(marker):]
                return True
            continue
        if p.poll() is not None:
            return False
        time.sleep(0.05)
    return False


try:
    assert pump(b"Copland OS - booted", 1800), "no boot"
    time.sleep(10)
    pump(b"\x00\x00\x00", 1)
    p.stdin.write(b"echo READY''X\n"); assert pump(b"READYX", 120)
    open(arm, "w").close()
    p.stdin.write((command + "; echo DONE''X\n").encode())
    ok = pump(b"DONEX", 3600)
    os.unlink(arm)
    print("command finished" if ok else "command timed out")
finally:
    try:
        p.stdin.write(b"poweroff -f\n")
    except OSError:
        pass
    try:
        p.wait(20)
    except subprocess.TimeoutExpired:
        p.terminate()
        try:
            p.wait(20)
        except subprocess.TimeoutExpired:
            p.kill(); p.wait()
    log.close()
