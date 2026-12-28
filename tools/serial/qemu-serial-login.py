#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The serial login on ttyS0 runs at the console's speed, in QEMU q800.

  python3 tools/serial/qemu-serial-login.py [--out out/serial-login]
      [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]
      [--expect 38400] [--file /etc/inittab=path ...]

Boots the default consoles ("console=tty0 console=ttyS0", no speed, as
make-hda.sh writes them) without rootshell, so the getty from
/etc/inittab logs the autologin user in on ttyS0. Then asks that shell for
the port's speed (stty) and checks that /proc/cmdline names ttyS0 with no
speed or with the same one, so the kernel console keeps pmac_zilog's
default of 38400. QEMU does not emulate the baud rate, so this shows what
getty sets, not whether a real terminal can read it. --file appends a small
cpio archive with replacement files (for example main's inittab, to see the
old 9600).
"""
import argparse, gzip, os, re, socket, stat, subprocess, sys, threading, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/serial-login")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--expect", default="38400")
ap.add_argument("--file", action="append", default=[], help="DEST=SRC")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)

def newc(entries):
    out = bytearray()
    def rec(name, mode, data, ino):
        nb = name.encode() + b"\0"
        out.extend(("070701" + "".join(f"{v:08X}" for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0))).encode() + nb)
        out.extend(b"\0" * (-len(out) % 4)); out.extend(data); out.extend(b"\0" * (-len(out) % 4))
    for i, (path, mode, data) in enumerate(entries, 1):
        rec(path.lstrip("/"), mode, data, 0x7100 + i)
    rec("TRAILER!!!", 0, b"", 0)
    return bytes(out)

initrd = a.initrd
if a.file:
    entries = []
    for f in a.file:
        dest, src = f.split("=", 1)
        entries.append((dest, stat.S_IFREG | (os.stat(src).st_mode & 0o7777), open(src, "rb").read()))
    initrd = f"{OUT}/initramfs-files.cpio.gz"
    with open(initrd, "wb") as w:
        w.write(open(a.initrd, "rb").read()); w.write(gzip.compress(newc(entries)))

ser, log = f"{OUT}/ser.sock", f"{OUT}/serial.log"
for p in (ser, log):
    if os.path.exists(p): os.unlink(p)
q = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", "64", "-kernel", a.kernel, "-initrd", initrd,
     "-append", "console=tty0 console=ttyS0", "-display", "none", "-g", "640x480x8",
     "-chardev", f"socket,id=s0,path={ser},server=on,wait=off,logfile={log}",
     "-serial", "chardev:s0", "-monitor", "none", "-nic", "none"],
    stdin=subprocess.DEVNULL, stdout=open(f"{OUT}/qemu.out", "wb"), stderr=subprocess.STDOUT,
    env=dict(os.environ, SDL_AUDIODRIVER="dummy"))
sk = None
for _ in range(100):
    try:
        sk = socket.socket(socket.AF_UNIX); sk.connect(ser); break
    except OSError: sk = None; time.sleep(0.2)
if sk is None:
    q.kill(); sys.exit("no QEMU serial socket")
threading.Thread(target=lambda: [None for _ in iter(lambda: sk.recv(65536), b"")], daemon=True).start()
def text(start=0):
    with open(log, "rb") as f:
        f.seek(start); return f.read().decode(errors="replace").replace("\r", "")
def wait(pattern, secs):
    end = time.time() + secs
    while time.time() < end:
        if os.path.exists(log) and re.search(pattern, text()): return True
        time.sleep(0.5)
    return False
def sh(cmd, secs=30):
    t = f"@@{time.time_ns() % 10**9}"
    start = os.path.getsize(log)
    sk.sendall(f"echo {t}B; {cmd}; echo {t}E\n".encode())
    end = time.time() + secs
    while time.time() < end:
        m = re.search(re.escape(t) + r"B\n(.*?)" + re.escape(t) + "E", text(start), re.S)
        if m: return m.group(1)
        time.sleep(0.5)
    return ""

results = []
def step(name, ok, detail=""):
    results.append(bool(ok))
    print(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}", flush=True)
try:
    step("kernel console on ttyS0 (pmac_zilog)", wait(r"ttyS0 at MMIO", 120))
    login = wait(r"\n\S+@\S+:\S*\$ ", 300)
    step("autologin shell on ttyS0", login)
    if login:
        out = sh("stty speed; tty; ps -o args | grep '[g]etty'")
        speed = out.strip().split("\n")[0] if out.strip() else ""
        step(f"ttyS0 login at {a.expect} baud", speed == a.expect, out.strip().replace("\n", " | "))
        cmdline = sh("cat /proc/cmdline").strip()
        cons = re.findall(r"(?:^|\s)console=ttyS0(?:,(\d+))?", cmdline)
        step(f"kernel console=ttyS0 at {a.expect} baud",
             cons and all(c in ("", a.expect) for c in cons), cmdline)
finally:
    q.kill(); q.wait()
print(f"{sum(results)}/{len(results)} passed", flush=True)
sys.exit(0 if all(results) else 1)
