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
ap.add_argument("--initrd", default="out/initramfs.cpio.gz", help="'none': boot without one (root= on --disk)")
ap.add_argument("--append", default="", help="extra kernel command line")
ap.add_argument("--disk", help="SCSI disk image (attached through a qcow2 overlay, never modified)")
ap.add_argument("--shots", default="", help="comma list of seconds after the prompt at which to take screenshots")
ap.add_argument("--mon", action="append", default=[], help="SECS:monitor command, run SECS after the prompt (e.g. 30:sendkey ret)")
ap.add_argument("--at", action="append", default=[], help="SECS:shell command typed on the serial console SECS after the prompt")
ap.add_argument("--wait-for", help="after the timed events, wait up to --wait-secs for this text on the serial console")
ap.add_argument("--wait-secs", type=float, default=600)
ap.add_argument("--qemu-arg", action="append", default=[], help="extra QEMU argument, repeatable (e.g. --qemu-arg=-icount --qemu-arg=shift=8)")
ap.add_argument("--icount", type=int, help="QEMU -icount shift=N: guest time = instructions x 2^N ns, "
                "so guest-side timings no longer depend on host load (8 = ~3.9 MIPS, 68030 class)")
a = ap.parse_args()
cmds = a.cmd or ["uname -a", "cat /proc/hardware", "free", "cat /proc/meminfo | head -5",
                 "ifconfig eth0", "ls /dev/fb* /dev/input", "trapbench 20000"]
os.chdir(os.path.join(os.path.dirname(__file__), ".."))
os.makedirs(a.out, exist_ok=True)
mon = os.path.abspath(f"{a.out}/monitor.sock")
if os.path.exists(mon): os.unlink(mon)

disk_args = []
if a.disk:
    ovl = os.path.abspath(f"{a.out}/disk-overlay.qcow2")
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
    disk_args = ["-drive", f"file={ovl},format=qcow2,if=none,id=macdisk", "-device", "scsi-hd,drive=macdisk,scsi-id=0"]
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram),
     "-kernel", a.kernel] + ([] if a.initrd == "none" else ["-initrd", a.initrd]) + [
     "-append", ("console=tty0 console=ttyS0 " + a.append).strip(),
     "-display", "none", "-serial", "stdio", "-g", "800x600x8",
     "-monitor", f"unix:{mon},server,nowait",
     "-nic", "user,model=dp83932"] + disk_args
    + (["-icount", f"shift={a.icount}"] if a.icount is not None else []) + a.qemu_arg,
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
            hits = [(buf.find(m), m) for m in (marker if isinstance(marker, tuple) else (marker,))]
            hits = [h for h in hits if h[0] >= 0]
            if hits:
                i, m = min(hits)
                buf = buf[i + len(m):]; return True
        elif qemu.poll() is not None: return False
        else: time.sleep(0.05)
    return False

def monitor(cmd):
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(cmd.encode() + b"\n")
    time.sleep(1)
    s.settimeout(0.5)
    out = b""
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except OSError:
        pass
    s.close()
    return out.decode(errors="replace")

# Shell prompt: "$ " for the autologin user (mac), "# " for root ("rootshell")
PROMPT = (b"# ", b"$ ")
ok = read_until(PROMPT, a.timeout)
boot_s = time.time() - t_start
rc = 0
if not ok:
    print(f"\n*** no shell prompt after {a.timeout}s"); rc = 1
    for i in range(3):
        regs = monitor("info registers")
        open(f"{a.out}/registers-{i}.txt", "w").write(regs)
        pc = [l for l in regs.splitlines() if "PC=" in l]
        print("*** stalled CPU state:", pc[:1])
    monitor(f"screendump {os.path.abspath(a.out)}/screen.ppm")
    subprocess.run(["sips", "-s", "format", "png", f"{a.out}/screen.ppm", "--out", f"{a.out}/screen.png"],
                   capture_output=True)
else:
    print(f"\n*** shell prompt after {boot_s:.1f}s wall clock")
    for c in cmds:
        qemu.stdin.write(c.encode() + b"\n")
        if not read_until(PROMPT, 300): print(f"\n*** timeout on: {c}"); rc = 1; break
    t0 = time.time()
    events = [(float(x), "shot", None) for x in a.shots.split(",") if x]
    events += [(float(m.split(":", 1)[0]), "mon", m.split(":", 1)[1]) for m in a.mon]
    events += [(float(m.split(":", 1)[0]), "sh", m.split(":", 1)[1]) for m in a.at]
    for sec, kind, arg in sorted(events, key=lambda e: e[0]):
        read_until(b"\x00never", max(0, sec - (time.time() - t0)))
        if kind == "sh":
            qemu.stdin.write(arg.encode() + b"\n")
            print(f"\n*** {sec:.0f}s shell: {arg}")
            continue
        if kind == "mon":
            monitor(arg)
            print(f"\n*** {sec:.0f}s monitor: {arg}")
            continue
        name = f"{a.out}/shot-{int(sec)}s"
        monitor(f"screendump {os.path.abspath(name)}.ppm")
        subprocess.run(["sips", "-s", "format", "png", f"{name}.ppm", "--out", f"{name}.png"], capture_output=True)
        print(f"\n*** screenshot {name}.png")
    if a.wait_for and not read_until(a.wait_for.encode(), a.wait_secs):
        print(f"\n*** {a.wait_for!r} not seen"); rc = 1
    monitor(f"screendump {os.path.abspath(a.out)}/screen.ppm")
    subprocess.run(["sips", "-s", "format", "png", f"{a.out}/screen.ppm", "--out", f"{a.out}/screen.png"],
                   capture_output=True)
try: monitor("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
print(f"\n*** log: {a.out}/serial.log  screenshot: {a.out}/screen.png")
sys.exit(rc)
