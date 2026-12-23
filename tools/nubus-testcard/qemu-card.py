#!/usr/bin/env python3
"""QEMU q800 with the passthrough test card (a nubus-macfb carrying
out/nubus-testcard.rom) in NuBus slot C, for docs/nubus-passthrough.md.

Two modes:
  --rom-boot          the real Quadra ROM boots directly (no Linux): the
                      reference for what Mac OS does with the card natively.
  (default)           Linux (out/vmlinux + out/initramfs.cpio.gz); commands
                      are typed on the serial console after the shell prompt.

  tools/nubus-testcard/qemu-card.py --rom-boot --shots 30,60 --out out/pt-native
  tools/nubus-testcard/qemu-card.py --out out/pt-linux -c 'nubuspt-probe c' \
      --at 20:'macbox ...' --shots 120,240
  tools/nubus-testcard/qemu-card.py --card2 d --append nubus_pt=c,d \
      -c 'nubuspt-probe c hold 6 & sleep 1; nubuspt-probe d vbl 120; wait'

Screenshots are taken of both displays: shot-Ns-main.png (slot 9, the q800's
built-in DAFB, Linux's fb0) and shot-Ns-card.png (the test card in slot C).
Disk images are attached through a qcow2 overlay in --out (never modified).
Run it through the shared heavy-job semaphore when other jobs share the host.
"""
import argparse, os, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--rom-boot", action="store_true")
ap.add_argument("--rom", default="images/quadra.rom")
ap.add_argument("--card-rom", default="out/nubus-testcard.rom")
ap.add_argument("--slot", type=lambda s: int(s, 16), default=0xc)
ap.add_argument("--no-card", action="store_true")
ap.add_argument("--card2", type=lambda s: int(s, 16),
                help="a second test card in this slot (e.g. d): another slot interrupt source")
ap.add_argument("--ram", type=int, default=64)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--append", default="")
ap.add_argument("--disk")
ap.add_argument("--out", default="out/pt-test")
ap.add_argument("-c", "--cmd", action="append", default=[])
ap.add_argument("--at", action="append", default=[], help="SECS:shell command, SECS after the prompt")
ap.add_argument("--shots", default="")
ap.add_argument("--mon", action="append", default=[], help="SECS:QEMU monitor command (output printed)")
ap.add_argument("--py", action="append", default=[], help="SECS:python file run with monitor() and xp() (debugging)")
ap.add_argument("--total", type=float, default=0, help="keep running until SECS after the prompt (or start)")
ap.add_argument("--timeout", type=float, default=600)
ap.add_argument("--icount", type=int)
ap.add_argument("--qemu-arg", action="append", default=[], help="extra QEMU argument (repeatable)")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
os.makedirs(a.out, exist_ok=True)
mon = os.path.abspath(f"{a.out}/monitor.sock")
if os.path.exists(mon):
    os.unlink(mon)

args = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-display", "none",
        "-serial", "stdio", "-g", "800x600x8", "-monitor", f"unix:{mon},server,nowait",
        "-nic", "user,model=dp83932"]
if not a.no_card:
    args += ["-device", f"nubus-macfb,id=card,slot={a.slot},romfile={a.card_rom}"]
if a.card2 is not None:
    args += ["-device", f"nubus-macfb,id=card2,slot={a.card2},romfile={a.card_rom}"]
if a.rom_boot:
    args += ["-bios", a.rom]
else:
    args += ["-kernel", a.kernel, "-initrd", a.initrd,
             "-append", ("console=ttyS0 " + a.append).strip()]
if a.disk:
    ovl = os.path.abspath(f"{a.out}/disk-overlay.qcow2")
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b",
                    os.path.abspath(a.disk), ovl], check=True)
    args += ["-drive", f"file={ovl},format=qcow2,if=none,id=hd0", "-device", "scsi-hd,drive=hd0,scsi-id=0"]
if a.icount is not None:
    args += ["-icount", f"shift={a.icount}"]
args += a.qemu_arg
print(" ".join(args), flush=True)
qemu = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(qemu.stdout.fileno(), False)
log = open(f"{a.out}/serial.log", "wb")
buf = b""


def pump(until=None, timeout=0.0):
    """Copy serial output to the log; return True once `until` is seen."""
    global buf
    end = time.time() + timeout
    while True:
        try:
            chunk = qemu.stdout.read(4096)
        except BlockingIOError:
            chunk = None
        if chunk:
            log.write(chunk); log.flush(); sys.stdout.buffer.write(chunk); sys.stdout.flush()
            buf += chunk
            if until is not None:
                i = buf.find(until)
                if i >= 0:
                    buf = buf[i + len(until):]
                    return True
        elif qemu.poll() is not None:
            return False
        else:
            if time.time() >= end:
                return False
            time.sleep(0.05)


def monitor(cmd):
    if qemu.poll() is not None:
        return ""
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(cmd.encode() + b"\n")
    time.sleep(0.7); s.settimeout(0.5); out = b""
    try:
        while True:
            d = s.recv(65536)
            if not d:
                break
            out += d
    except OSError:
        pass
    s.close()
    return out.decode(errors="replace")


def xp(addr, n=1, size="w"):
    """Read n units (w = 32-bit, h = 16-bit, b = 8-bit) of guest physical memory."""
    out = monitor(f"xp /{n}{size}x {addr:#x}")
    vals = []
    for line in out.splitlines():
        if ":" in line and not line.startswith("(qemu)"):
            head, _, rest = line.partition(":")
            try:
                int(head.strip(), 16)
            except ValueError:
                continue
            vals += [int(v, 16) for v in rest.split()]
    return vals[:n]


def shot(name):
    for dev, tag in ((None, "main"), ("card", "card")):
        if dev and a.no_card:
            continue
        p = os.path.abspath(f"{a.out}/{name}-{tag}")
        monitor(f"screendump {p}.ppm" + (f" {dev}" if dev else ""))
        subprocess.run(["sips", "-s", "format", "png", f"{p}.ppm", "--out", f"{p}.png"], capture_output=True)
        try:
            os.unlink(f"{p}.ppm")
        except OSError:
            pass
    print(f"\n*** screenshots {a.out}/{name}-*.png", flush=True)


rc = 0
t0 = time.time()
while not os.path.exists(mon) and time.time() - t0 < 10:
    time.sleep(0.1)
if not a.rom_boot:
    if not pump(b"# ", a.timeout):
        print(f"\n*** no shell prompt after {a.timeout}s"); rc = 1
    else:
        print(f"\n*** shell prompt after {time.time() - t0:.0f}s", flush=True)
        for c in a.cmd:
            qemu.stdin.write(c.encode() + b"\n")
            if not pump(b"# ", 600):
                print(f"\n*** timeout on: {c}"); rc = 1
                break
t1 = time.time()
events = [(float(x), "shot", None) for x in a.shots.split(",") if x]
events += [(float(m.split(":", 1)[0]), "sh", m.split(":", 1)[1]) for m in a.at]
events += [(float(m.split(":", 1)[0]), "mon", m.split(":", 1)[1]) for m in a.mon]
events += [(float(m.split(":", 1)[0]), "py", m.split(":", 1)[1]) for m in a.py]
if a.total:
    events.append((a.total, "end", None))
for sec, kind, arg in sorted(events, key=lambda e: e[0]):
    pump(None, max(0.0, sec - (time.time() - t1)))
    if kind == "sh":
        print(f"\n*** {sec:.0f}s shell: {arg}", flush=True)
        qemu.stdin.write(arg.encode() + b"\n")
    elif kind == "mon":
        print(f"\n*** {sec:.0f}s monitor: {arg}\n{monitor(arg)}", flush=True)
    elif kind == "py":
        print(f"\n*** {sec:.0f}s python: {arg}", flush=True)
        try:
            exec(open(arg).read(), {"monitor": monitor, "xp": xp, "print": print})
        except Exception as e:
            print("python hook failed:", repr(e))
    elif kind == "shot":
        shot(f"shot-{int(sec)}s")
shot("final")
try:
    monitor("quit")
except OSError:
    pass
try:
    qemu.wait(10)
except subprocess.TimeoutExpired:
    qemu.kill()
print(f"\n*** log: {a.out}/serial.log")
sys.exit(rc)
