#!/usr/bin/env python3
"""Snapshot/restore test on QEMU q800 (docs/snapshots.md).

One boot. On the serial shell (macbox is NOT started by S50macbox):
  1. cold boot macbox to the Finder; it takes a snapshot 5 s after the
     Finder first goes idle and exits (passthrough: writes the disk until then)
  2. clone A from the snapshot on the frame buffer (delta a.delta)
  3. screenshot, mouse clicks through the QEMU monitor, screenshots
  4. clone B from the same snapshot, headless (delta b.delta)
  5. page sharing (/proc/PID/smaps), delta contents, base disk unchanged
  6. a cold boot without snapshot options for the boot-time comparison

  tools/snapshot/snaptest.py --out out/snap1 [--icount 6] [--ram 128]
The disk is a qcow2 overlay of images/system753.dsk (never modified).
"""
import argparse, os, re, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/snaptest")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--icount", type=int)
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--append", default="")
ap.add_argument("--clicks", default="apple", help="apple: open About This Macintosh from the Apple menu; none")
ap.add_argument("--skip-cold", action="store_true", help="skip the final plain cold boot")
ap.add_argument("--hold", type=float, default=0, help="keep QEMU running this many seconds at the end")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(__file__), "../.."))
os.makedirs(a.out, exist_ok=True)
OUT = os.path.abspath(a.out)
mon = f"{OUT}/monitor.sock"
if os.path.exists(mon): os.unlink(mon)
ovl = f"{OUT}/disk-overlay.qcow2"
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
cmd = ["qemu-system-m68k", "-M", "q800", "-m", str(a.ram), "-kernel", "out/vmlinux", "-initrd", "out/initramfs.cpio.gz",
       "-append", ("console=tty0 console=ttyS0 " + a.append).strip(),
       "-display", "none", "-serial", "stdio", "-g", "800x600x8",
       "-monitor", f"unix:{mon},server,nowait", "-nic", "user,model=dp83932",
       "-drive", f"file={ovl},format=qcow2,if=none,id=macdisk", "-device", "scsi-hd,drive=macdisk,scsi-id=0"]
if a.icount is not None: cmd += ["-icount", f"shift={a.icount}"]
qemu = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(qemu.stdout.fileno(), False)
log = open(f"{OUT}/serial.log", "wb")
buf = b""
T0 = time.time()

def note(s):
    line = f"\n*** [{time.time() - T0:7.1f}s] {s}\n"
    sys.stdout.write(line); sys.stdout.flush(); log.write(line.encode()); log.flush()

def pump(marker=None, timeout=0.0):
    global buf
    end = time.time() + timeout
    while True:
        try: chunk = qemu.stdout.read(65536)
        except BlockingIOError: chunk = None
        if chunk:
            log.write(chunk); log.flush(); sys.stdout.buffer.write(chunk); sys.stdout.flush()
            buf += chunk
            if marker is not None:
                i = buf.find(marker)
                if i >= 0:
                    buf = buf[i + len(marker):]; return True
            continue
        if qemu.poll() is not None: return False
        if time.time() >= end: return marker is None
        time.sleep(0.05)

def sh(c, timeout=600, marker=None):
    """Type a command; wait for the marker (default: an echoed end tag)."""
    tag = f"@@done{int(time.time()*1000) % 100000}@@"
    qemu.stdin.write((c + f"; echo {tag[:6]}''{tag[6:]}\n").encode())
    ok = pump(tag.encode(), timeout)
    if not ok: note(f"TIMEOUT: {c}")
    return ok

def monitor(c):
    s = socket.socket(socket.AF_UNIX); s.connect(mon); s.sendall(c.encode() + b"\n")
    time.sleep(0.5); s.settimeout(0.5); out = b""
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except OSError: pass
    s.close()
    return out.decode(errors="replace")

def shot(name):
    p = f"{OUT}/{name}"
    monitor(f"screendump {p}.ppm")
    time.sleep(1)
    subprocess.run(["sips", "-s", "format", "png", f"{p}.ppm", "--out", f"{p}.png"], capture_output=True)
    note(f"screenshot {p}.png")

def wait_log(path, pattern, timeout):
    """Wait in the guest until pattern appears in a log file."""
    return sh(f"n=0; while ! grep -q '{pattern}' {path} && [ $n -lt {int(timeout)} ]; do sleep 1; n=$((n+1)); done; grep -E 'macbox: (restore|Finder|snapshot|overlay|kernel|headless|control)' {path}", timeout + 120)

def click(x, y, double=False):
    # Pin the pointer to the top-left corner, then move in small steps
    # (small ADB deltas are not accelerated by Mac OS).
    for _ in range(6): monitor("mouse_move -120 -120"); time.sleep(0.15)
    time.sleep(0.5)
    while x > 0 or y > 0:
        dx, dy = min(x, 4), min(y, 4)
        monitor(f"mouse_move {dx} {dy}"); x -= dx; y -= dy
        time.sleep(0.08)
    time.sleep(0.7)
    for _ in range(2 if double else 1):
        monitor("mouse_button 1"); time.sleep(0.15); monitor("mouse_button 0"); time.sleep(0.25)

if not pump(b"# ", 600):
    note("no shell prompt"); sys.exit(1)
note("shell prompt")
P = "/etc/macbox/prefs"
MB = "ulimit -s 512; mkdir -p /home/mac /tmp/s; cd /root; macbox --config " + P
sh("uname -a; cat /proc/cmdline; free; grep -c . /proc/cpuinfo >/dev/null; head -3 /proc/cpuinfo")
sh("dd if=/dev/sda bs=1M count=16 2>/dev/null | md5sum > /tmp/s0.md5; cat /tmp/s0.md5", 600)

# 1. cold boot + snapshot at the Finder, then exit
note("origin: cold boot to the Finder, snapshot, exit")
sh(f"({MB} --snapshot-save /tmp/s/finder.msnap --snapshot-when finder:5 --snapshot-exit > /tmp/s/origin.log 2>&1; echo origin exit $? >> /tmp/s/origin.log) & sleep 1")
wait_log("/tmp/s/origin.log", "origin exit", 400)
sh("grep -E 'macbox: (Finder|snapshot|kernel|overlay)|postponed|ERROR|SIG|exit' /tmp/s/origin.log | tail -30; ls -ls /tmp/s; du -k /tmp/s")
if not os.path.exists(OUT) or b"written to" not in open(f"{OUT}/serial.log", "rb").read():
    shot("origin-failed")
    sh("kill -USR2 $(pidof macbox); sleep 2; grep -v '^  [ad][0-7] ' /tmp/s/origin.log | tail -60; kill $(pidof macbox)")
    monitor("quit"); sys.exit(1)
sh("dd if=/dev/sda bs=1M count=16 2>/dev/null | md5sum > /tmp/s1.md5; cat /tmp/s1.md5")
sh("macbox --overlay-info /tmp/s/finder.msnap.origin.delta 2>&1 | tail -1; free")

# 2. clone A on the frame buffer
note("clone A: restore on the frame buffer")
sh(f"({MB} --restore /tmp/s/finder.msnap --overlay /tmp/s/a.delta --snapshot-ctl /tmp/s/a.ctl > /tmp/s/a.log 2>&1 &); sleep 1")
wait_log("/tmp/s/a.log", "first idle point", 600)
time.sleep(5)
shot("a-restored")
if a.clicks == "apple":
    # Apple menu (top left), then "About This Macintosh..." (first item)
    click(14, 8)
    time.sleep(2); shot("a-applemenu")
    click(14, 8); time.sleep(0.5)
    # hold the button down and drag to the first item, release there
    monitor("mouse_button 1"); time.sleep(0.6)
    for _ in range(6): monitor("mouse_move 1 4"); time.sleep(0.1)
    time.sleep(0.6); shot("a-menu-open"); monitor("mouse_button 0")
    time.sleep(4); shot("a-about")
    # File menu > New Folder (Cmd-N) in the Finder, to make the clone write its disk
    monitor("sendkey meta_l-n"); time.sleep(6); shot("a-newfolder")
sh("PA=$(pidof macbox); echo PID $PA; grep -A16 '^00000000' /proc/$PA/smaps | grep -E '^(0000|Rss|Pss|Shared|Private|Anon)'")

# 3. clone B headless from the same snapshot
note("clone B: headless restore")
sh(f"({MB} --restore /tmp/s/finder.msnap --overlay /tmp/s/b.delta --headless --snapshot-ctl /tmp/s/b.ctl > /tmp/s/b.log 2>&1 &); sleep 1")
wait_log("/tmp/s/b.log", "first idle point", 600)
time.sleep(20)
sh("echo screenshot /tmp/s/b.ppm > /tmp/s/b.ctl; sleep 5; ls -l /tmp/s/b.ppm")
sh("for p in $(pidof macbox); do echo == PID $p $(tr '\\0' ' ' < /proc/$p/cmdline | grep -o 'overlay [^ ]*'); "
   "grep -A16 '^00000000' /proc/$p/smaps | grep -E '^(0000|Rss|Pss|Shared|Private|Anon)'; grep -E 'VmRSS|RssFile|RssAnon' /proc/$p/status; done; free")
# B's screen back to the host (gzip + base64 over the serial console)
sh("gzip -c /tmp/s/b.ppm | base64 > /tmp/s/b.b64; echo B64BEGIN; cat /tmp/s/b.b64; echo B64END", 900)
try:
    raw = open(f"{OUT}/serial.log", "rb").read()
    m = re.findall(rb"B64BEGIN\r?\n(.*?)B64END", raw, re.S)
    if m:
        import base64, gzip
        data = gzip.decompress(base64.b64decode(re.sub(rb"[^A-Za-z0-9+/=]", b"", m[-1])))
        open(f"{OUT}/b-headless.ppm", "wb").write(data)
        subprocess.run(["sips", "-s", "format", "png", f"{OUT}/b-headless.ppm", "--out", f"{OUT}/b-headless.png"], capture_output=True)
        note(f"headless clone screen: {OUT}/b-headless.png")
except Exception as e:
    note(f"b.ppm decode failed: {e}")

# 4. deltas and the frozen base
sh("for d in /tmp/s/a.delta /tmp/s/b.delta /tmp/s/finder.msnap.origin.delta; do macbox --overlay-info $d 2>&1 | tail -1; done")
sh("dd if=/dev/sda bs=1M count=16 2>/dev/null | md5sum > /tmp/s2.md5; cat /tmp/s1.md5 /tmp/s2.md5; cmp /tmp/s1.md5 /tmp/s2.md5 && echo BASE-UNCHANGED")
sh("echo quit > /tmp/s/a.ctl; echo quit > /tmp/s/b.ctl; sleep 5; pidof macbox; tail -3 /tmp/s/a.log /tmp/s/b.log")

# 5. plain cold boot (no snapshot options) for the comparison
if not a.skip_cold:
    note("plain cold boot to the Finder")
    sh(f"({MB} > /tmp/s/cold.log 2>&1 &); sleep 1")
    wait_log("/tmp/s/cold.log", "Finder idle", 900)
    time.sleep(3); shot("cold-finder")
    sh("kill $(pidof macbox); sleep 3")
sh("echo ==logs; for f in /tmp/s/*.log; do echo == $f; grep -v '^  [ad][0-7] ' $f | head -60; done", 300)
if a.hold: pump(None, a.hold)
try: monitor("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
note(f"log: {OUT}/serial.log")
