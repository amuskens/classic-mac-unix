#!/usr/bin/env python3
"""Headless boot test on QEMU q800.

Boots out/vmlinux + out/initramfs.cpio.gz, waits for a shell prompt on the
serial console, runs commands, saves the serial log and a framebuffer
screenshot, then powers off.

  scripts/qemu-test.py                        # default commands
  scripts/qemu-test.py --ram 8 -c 'free' -c 'trapbench 5000'
"""
import argparse, os, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--ram", type=int, default=32)
ap.add_argument("-c", "--cmd", action="append")
ap.add_argument("--timeout", type=float, default=240)
ap.add_argument("--out", default="out/test")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--append", default="", help="extra kernel command line")
a = ap.parse_args()
cmds = a.cmd or ["uname -a", "cat /proc/hardware", "free", "cat /proc/meminfo | head -5",
                 "ifconfig eth0", "ls /dev/fb* /dev/input", "trapbench 20000"]
os.chdir(os.path.join(os.path.dirname(__file__), ".."))
os.makedirs(a.out, exist_ok=True)
mon = os.path.abspath(f"{a.out}/monitor.sock")
if os.path.exists(mon): os.unlink(mon)

qemu = subprocess.Popen(
    ["qemu-system-m68k", "-M", "q800", "-m", str(a.ram),
     "-kernel", a.kernel, "-initrd", "out/initramfs.cpio.gz",
     "-append", ("console=tty0 console=ttyS0 " + a.append).strip(),
     "-display", "none", "-serial", "stdio", "-g", "800x600x8",
     "-monitor", f"unix:{mon},server,nowait",
     "-nic", "user,model=dp83932"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(qemu.stdout.fileno(), False)
log = open(f"{a.out}/serial.log", "wb")
buf = b""
t_start = time.time()

def read_until(marker, timeout):
    global buf
    end = time.time() + timeout
    while time.time() < end:
        try: chunk = qemu.stdout.read(4096)
        except BlockingIOError: chunk = None
        if chunk:
            log.write(chunk); log.flush(); sys.stdout.buffer.write(chunk); sys.stdout.flush()
            buf += chunk
            i = buf.find(marker)
            if i >= 0:
                buf = buf[i + len(marker):]; return True
        elif qemu.poll() is not None: return False
        else: time.sleep(0.05)
    return False

def monitor(cmd):
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(cmd.encode() + b"\n")
    time.sleep(1); s.close()

ok = read_until(b"# ", a.timeout)
boot_s = time.time() - t_start
rc = 0
if not ok:
    print(f"\n*** no shell prompt after {a.timeout}s"); rc = 1
else:
    print(f"\n*** shell prompt after {boot_s:.1f}s wall clock")
    for c in cmds:
        qemu.stdin.write(c.encode() + b"\n")
        if not read_until(b"# ", 300): print(f"\n*** timeout on: {c}"); rc = 1; break
    monitor(f"screendump {os.path.abspath(a.out)}/screen.ppm")
    subprocess.run(["sips", "-s", "format", "png", f"{a.out}/screen.ppm", "--out", f"{a.out}/screen.png"],
                   capture_output=True)
try: monitor("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
print(f"\n*** log: {a.out}/serial.log  screenshot: {a.out}/screen.png")
sys.exit(rc)
