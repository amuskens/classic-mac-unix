#!/usr/bin/env python3
"""Snapshot/restore test on QEMU q800 (docs/snapshots.md).

One boot. On the serial shell (macbox is NOT started by S50macbox):
  1. cold boot macbox to the Finder; it takes a snapshot 5 s after the
     Finder first goes idle and exits (passthrough: writes the disk until then)
  2. clone A from the snapshot on the frame buffer (delta a.delta)
  3. screenshot, mouse clicks through the QEMU monitor, screenshots
  4. clone B from a separate headless snapshot (delta b.delta)
  5. memory accounting (/proc/PID/smaps), delta contents, base disk unchanged
     (MD5 of the whole base disk, also timed: what a full-hash identity
     check would cost)
  6. trust checks (docs/snapshots.md section 10): file modes, refused
     control FIFOs, snapshot directories and snapshots, control command
     targets, a writable floppy; the snapshot file is copied back to the host
     (OUT/finder.msnap, the seed for tools/snapshot/fuzz)
  7. a cold boot without snapshot options for the boot-time comparison

  tools/snapshot/snaptest.py --out out/snap1 [--icount 6] [--ram 128]
The disk is a qcow2 overlay of the clean system disk or legacy fixture.
"""
import argparse, os, re, socket, subprocess, sys, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/snaptest")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--icount", type=int)
ap.add_argument("--disk", default=system_disk("system", "images/system753.dsk"))
ap.add_argument("--append", default="rootshell")
ap.add_argument("--clicks", default="apple", help="apple: open About This Macintosh from the Apple menu; none")
ap.add_argument("--skip-cold", action="store_true", help="skip the final plain cold boot")
ap.add_argument("--hold", type=float, default=0, help="keep QEMU running this many seconds at the end")
ap.add_argument("--user", default="mac", help="run every macbox with --user USER (root drops privileges before the ROM, as macbox-start does); "
                "the files then live in /home/USER/s, owned by USER")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(__file__), "../.."))
os.makedirs(a.out, exist_ok=True)
S = f"/home/{a.user}/s" if a.user else "/root/s"	# snapshot directory: snapshots, FIFOs, screenshots
# The clones' deltas: a folder of their own. A Mac that takes snapshots or
# screenshots can add files to its snapshot directory, so macbox refuses a
# delta there (docs/snapshots.md section 10, sandbox review 3)
D = f"/home/{a.user}/d" if a.user else "/root/d"
OUT = os.path.abspath(a.out)
mon = f"{OUT}/monitor.sock"
if os.path.exists(mon): os.unlink(mon)
ovl = f"{OUT}/disk-overlay.qcow2"
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
cmd = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", "out/vmlinux", "-initrd", "out/initramfs.cpio.gz",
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
    if a.user:	# accounts run: the user's own directories instead of /root/s and /root/d
        c = (c.replace("/root/s", S).replace("/root/d/", D + "/").replace("/root/d ", D + " ").replace("/root/w", "/tmp/w")
              .replace("/root/evil2", f"/home/{a.user}/evil2")
              .replace("chown 0 ", f"chown {a.user} "))
    tag = f"@@done{int(time.time()*1000) % 100000}@@"
    qemu.stdin.write((c + f"; echo {tag[:6]}''{tag[6:]}\n").encode())
    ok = pump(tag.encode(), timeout)
    if not ok: note(f"TIMEOUT: {c}")
    return ok

MON = [None]

def monitor(c):
    """One QEMU monitor command on a persistent connection; returns its output."""
    def until_prompt():
        out = b""
        end = time.time() + 10
        while not out.endswith(b"(qemu) ") and time.time() < end:
            try: d = MON[0].recv(65536)
            except socket.timeout: break
            if not d: break
            out += d
        return out.decode(errors="replace")
    if MON[0] is None:
        MON[0] = socket.socket(socket.AF_UNIX); MON[0].connect(mon); MON[0].settimeout(10)
        until_prompt()
    MON[0].sendall(c.encode() + b"\n")
    return until_prompt()

def shot(name):
    p = f"{OUT}/{name}"
    monitor(f"screendump {p}.ppm")
    time.sleep(1)
    subprocess.run(["sips", "-s", "format", "png", f"{p}.ppm", "--out", f"{p}.png"], capture_output=True)
    note(f"screenshot {p}.png")

def wait_log(path, pattern, timeout, pidfile=None):
    """Wait in the guest until pattern appears in a log file (or the process in pidfile died)."""
    alive = f" && kill -0 $(cat {pidfile}) 2>/dev/null" if pidfile else ""
    return sh(f"n=0; while ! grep -q '{pattern}' {path}{alive} && [ $n -lt {int(timeout)} ]; do sleep 1; n=$((n+1)); done; echo waited $n s; "
              f"grep -E 'macbox: (restore|Finder|snapshot|overlay|kernel|headless|control)|rror|in the way' {path}", timeout + 120)

def clone(name, extra, seed="finder"):
    """Start a restored clone in the background; its PID goes to /root/s/NAME.pid."""
    sh(f"({MB} --restore /root/s/{seed}.msnap --overlay /root/d/{name}.delta --snapshot-ctl /root/s/{name}.ctl {extra} > /root/s/{name}.log 2>&1 & echo $! > /root/s/{name}.pid); sleep 1")
    ok = wait_log(f"/root/s/{name}.log", "first idle point", 600, f"/root/s/{name}.pid")
    # Never open the control FIFO if its reader has already exited.
    sh(f"grep -v '^  [ad][0-7] ' /root/s/{name}.log | tail -25; "
       f"kill -0 $(cat /root/s/{name}.pid) && grep -q 'first idle point' /root/s/{name}.log "
       f"&& echo CLONE-{name}-ALIVE")
    with open(f"{OUT}/serial.log", "rb") as serial:
        if not ok or f"CLONE-{name}-ALIVE".encode() not in serial.read().splitlines():
            monitor("quit")
            sys.exit(f"Clone {name} did not reach idle")


SMAPS = ("for p in $(cat /root/s/*.pid); do kill -0 $p 2>/dev/null || continue; echo == PID $p $(tr '\\0' ' ' < /proc/$p/cmdline | grep -o 'overlay [^ ]*'); "
         "grep -A20 '^00000000' /proc/$p/smaps | grep -E '^(0000|Size|Rss|Pss|Shared|Private|Anon)'; grep -E 'VmRSS|RssFile|RssAnon|RssShmem' /proc/$p/status; done; free")

SCALE = [1.0, 1.0]	# screen pixels per mouse_move unit (calibrated)

def ppm(path):
    d = open(path, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def home():
    # Pin the pointer to the top-left corner (Mac pointer moves ~0.4 px per unit)
    for _ in range(24): monitor("mouse_move -120 -120"); time.sleep(0.05)
    time.sleep(0.5)

def move(x, y):
    # small steps: small ADB deltas are not accelerated by Mac OS
    while x > 0 or y > 0:
        dx, dy = min(x, 4), min(y, 4)
        monitor(f"mouse_move {dx} {dy}"); x -= dx; y -= dy
        time.sleep(0.08)
    time.sleep(0.7)

def calibrate():
    """Measure how far the Mac pointer moves per mouse_move unit."""
    home(); shot("cal0")
    move(400, 300); shot("cal1")
    w, h, a = ppm(f"{OUT}/cal0.ppm"); _, _, b = ppm(f"{OUT}/cal1.ppm")
    pts = [(i % w, i // w) for i in range(0, w * h) if a[i*3:i*3+3] != b[i*3:i*3+3] and i // w > 24]	# below the menu bar (its clock changes)
    if not pts:
        note("calibration: pointer did not move"); return False
    tx, ty = min(p[0] for p in pts), min(p[1] for p in pts)
    SCALE[0], SCALE[1] = max(tx, 1) / 400, max(ty, 1) / 300
    note(f"calibration: pointer tip at ({tx},{ty}) after (400,300): scale {SCALE[0]:.3f} x {SCALE[1]:.3f}")
    return True

def click(x, y, double=False, hold=False):
    home()
    move(int(round(x / SCALE[0])), int(round(y / SCALE[1])))
    if hold:
        monitor("mouse_button 1"); time.sleep(0.6); return
    for _ in range(2 if double else 1):
        monitor("mouse_button 1"); time.sleep(0.15); monitor("mouse_button 0"); time.sleep(0.25)

def shutdown_a():
    # Special > Shut Down (last item): the Mac flushes its disk cache to
    # a.delta and macbox exits (EMUL_OP_SHUTDOWN)
    click(232, 9, hold=True); time.sleep(1.5); shot("a-special-menu")
    w, h, px = ppm(f"{OUT}/a-special-menu.ppm")
    # the menu's bottom border is the first solid black row below the menu
    # bar (its separators are dotted grey)
    rows = [y for y in range(22, 400) if all(px[(y*w+x)*3] < 60 for x in range(225, 300))]
    if rows:
        bottom = rows[0]
        note(f"Special menu bottom border at y={bottom}")
        move(0, int(round((bottom - 5 - 9) / SCALE[1]))); time.sleep(1); shot("a-shutdown-item")
    monitor("mouse_button 0")
    sh("n=0; while kill -0 $(cat /root/s/a.pid) 2>/dev/null && [ $n -lt 120 ]; do sleep 1; n=$((n+1)); done; echo A gone after $n s; tail -3 /root/s/a.log", 300)
    shot("a-after-shutdown")

if not pump(b"# ", 600):
    note("no shell prompt"); sys.exit(1)
note("shell prompt")
P = "/etc/macbox/prefs"
MB = "ulimit -s 512; mkdir -p /home/mac; mkdir -p -m 700 /root/s /root/d; cd /root; macbox --config " + P
NEG = "cd /root; timeout -s KILL 60 macbox --config " + P	# a refusal ends macbox at once
if a.user:
    MB = (f"ulimit -s 512; mkdir -p -m 700 {S} {D}; chown {a.user} {S} {D}; cd {S}; macbox --config {P} --user {a.user}")
    NEG = f"cd {S}; timeout -s KILL 60 macbox --config {P} --user {a.user}"
sh("uname -a; cat /proc/cmdline; free; grep -c . /proc/cpuinfo >/dev/null; head -3 /proc/cpuinfo")
def timed_md5(out):
    """MD5 of the whole base disk, timed (guest time from /proc/uptime)."""
    sh(f"t0=$(cut -d' ' -f1 /proc/uptime); md5sum /dev/sda | cut -c1-32 > {out}; t1=$(cut -d' ' -f1 /proc/uptime); "
       f"echo FULLHASH $(cat {out}) $(blockdev --getsize64 /dev/sda 2>/dev/null) bytes in $(echo \"$t0 $t1\" | awk '{{printf \"%.1f\", $2-$1}}') s", 1800)
# (the base is hashed after the origin's snapshot, when it is frozen)

# 1. cold boot + snapshot at the Finder, then exit. The test image was not
# shut down cleanly, so the Finder starts with an alert; the driver
# dismisses it with Return, waits until the screen shows the desktop, and
# then asks for the snapshot through the control FIFO (robust against a
# slow host, unlike a fixed delay)
note("origin: cold boot to the Finder, snapshot, exit")
sh(f"({MB} --snapshot-ctl /root/s/origin.ctl --snapshot-when ctl > /root/s/origin.log 2>&1 & echo $! > /root/s/origin.pid; wait $!; echo origin exit $? >> /root/s/origin.log) & sleep 1")
wait_log("/root/s/origin.log", "Finder idle", 400, "/root/s/origin.pid")
def alert_up(path):
    w, h, px = ppm(path)
    return all(px[(120*w+x)*3] > 200 for x in range(210, 590, 7))	# the alert's white box
def desktop_up(path):
    w, h, px = ppm(path)
    return all(px[(10*w+x)*3] > 200 for x in range(300, 500, 5))	# the white menu bar
for i in range(40):
    shot("origin-finder")
    if alert_up(f"{OUT}/origin-finder.ppm"):
        monitor("sendkey ret"); time.sleep(2); note("origin: alert dismissed")
    elif desktop_up(f"{OUT}/origin-finder.ppm"):
        note("origin: desktop up"); break
    time.sleep(2)
else:
    note("origin: desktop not seen")
time.sleep(10)
sh("echo snapshot-exit finder.msnap > /root/s/origin.ctl")
wait_log("/root/s/origin.log", "origin exit", 400)
sh("grep -E 'macbox: (Finder|snapshot|kernel|overlay)|postponed|ERROR|SIG|exit' /root/s/origin.log | tail -30; ls -ls /root/s; du -k /root/s")
if not os.path.exists(OUT) or b"written to" not in open(f"{OUT}/serial.log", "rb").read():
    shot("origin-failed")
    sh("kill -USR2 $(pidof macbox); sleep 2; grep -v '^  [ad][0-7] ' /root/s/origin.log | tail -60; kill $(pidof macbox)")
    monitor("quit"); sys.exit(1)
timed_md5("/tmp/s1.md5")
sh("macbox --overlay-info /root/s/finder.msnap.origin.delta 2>&1 | tail -1; free")

# 2. clone A on the frame buffer
note("clone A: restore on the frame buffer")
clone("a", "")
time.sleep(5)
shot("a-restored")
if a.clicks == "apple":
    calibrate()
    # Apple menu: press on the apple, drag to "About This Macintosh...", release
    click(20, 9, hold=True); time.sleep(1.5); shot("a-menu-open")
    move(0, int(round(20 / SCALE[1]))); time.sleep(1); shot("a-menu-about")
    monitor("mouse_button 0")
    time.sleep(5); shot("a-about")
    # Keyboard: Cmd-W closes the About window
    monitor("sendkey meta_l-w"); time.sleep(4); shot("a-closed")
    # Double-click the "Unix" volume icon (ExtFS) to open its window
    click(760, 104, double=True); time.sleep(6); shot("a-unix-window")
    # Cmd-N: the Finder makes a new folder (writes the disk)
    monitor("sendkey meta_l-n"); time.sleep(6); monitor("sendkey ret"); time.sleep(4); shot("a-newfolder")
sh(SMAPS)

# Display type participates in snapshot identity. Boot headless on its
# own overlay to keep the frozen base identical for both origins.
note("clone B: prepare and restore a headless snapshot")
sh(f"{MB} --headless --overlay /root/d/headless.delta --snapshot-save /root/s/headless.msnap "
   "--snapshot-when finder:2 --snapshot-exit > /root/s/headless.log 2>&1; tail -10 /root/s/headless.log")
clone("b", "--headless", "headless")
time.sleep(20)
sh("echo screenshot /root/s/b.ppm > /root/s/b.ctl; sleep 5; ls -l /root/s/b.ppm")
sh(SMAPS)
# B's screen back to the host (gzip + base64 over the serial console)
sh("gzip -c /root/s/b.ppm | base64 > /root/s/b.b64; echo B64BEGIN; cat /root/s/b.b64; echo B64END", 900)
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

# 3b. trust checks (docs/snapshots.md section 10)
note("trust: file modes")
sh("ls -la /root/s | grep -v '^total'")
sh("for f in /root/s/finder.msnap /root/d/a.delta /root/d/a.delta.xpram /root/d/b.delta /root/s/b.ppm /root/s/a.ctl; do "
   "m=$(stat -c '%a %u:%g' $f); echo MODE $f $m; done")
note("trust: control command targets (clone B)")
sh("md5sum /etc/passwd > /tmp/passwd.md5; ln -sf /etc/passwd /root/s/evil.ppm; "
   "echo screenshot /etc/evil.ppm > /root/s/b.ctl; echo screenshot ../evil2.ppm > /root/s/b.ctl; "
   "echo screenshot evil.ppm > /root/s/b.ctl; echo snapshot /tmp/x.msnap > /root/s/b.ctl; sleep 8; "
   "grep 'control:' /root/s/b.log | tail -5; ls -l /etc/evil.ppm /root/evil2.ppm /tmp/x.msnap 2>&1; "
   "[ -L /root/s/evil.ppm ] && echo EVIL-STILL-SYMLINK || echo EVIL-REPLACED-BY-FILE $(stat -c %a /root/s/evil.ppm); "
   "md5sum -c /tmp/passwd.md5 && echo PASSWD-UNCHANGED", 120)
note("trust: refused control FIFOs")
for setup, what in [("mkfifo -m 666 /root/s/n1.ctl", "FIFO mode 0666"),
                    ("mkfifo -m 600 /root/s/n1.ctl; chown 65534 /root/s/n1.ctl", "FIFO of another user"),
                    ("touch /root/s/n1.ctl; chmod 600 /root/s/n1.ctl", "regular file"),
                    ("mkfifo -m 600 /root/s/real.ctl; ln -s /root/s/real.ctl /root/s/n1.ctl", "symlink to a FIFO")]:
    sh(f"rm -f /root/s/n1.ctl /root/s/real.ctl; {setup}; {NEG} --snapshot-ctl /root/s/n1.ctl --headless > /tmp/neg.log 2>&1; "
       f"echo NEG-CTL '{what}' rc=$?; grep -E 'refusing|cannot|control FIFO' /tmp/neg.log | head -3", 120)
sh(f"rm -f /root/s/n1.ctl /root/s/real.ctl; mkdir -p -m 777 /root/w; {NEG} --snapshot-ctl /root/w/c.ctl --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-CTL 'world-writable directory' rc=$?; grep -E 'refusing|directory|FIFO' /tmp/neg.log | head -3; "
   f"{NEG} --snapshot-save /root/w/x.msnap --headless > /tmp/neg.log 2>&1; echo NEG-SAVE 'world-writable directory' rc=$?; "
   f"grep -E 'directory' /tmp/neg.log | head -3; ls -la /root/w", 120)
note("trust: refused snapshots")
for setup, undo, what in [("chmod 666 /root/s/headless.msnap", "chmod 600 /root/s/headless.msnap", "mode 0666"),
                          ("chown 65534 /root/s/headless.msnap", "chown 0 /root/s/headless.msnap", "owned by another user"),
                          ("ln /root/s/headless.msnap /root/s/hard.msnap", "rm -f /root/s/hard.msnap", "a second hard link"),
                          ("chmod 777 /root/s", "chmod 700 /root/s", "directory mode 0777")]:
    sh(f"{setup}; {NEG} --restore /root/s/headless.msnap --overlay /root/d/neg.delta --headless > /tmp/neg.log 2>&1; "
       f"echo NEG-RESTORE '{what}' rc=$?; {undo}; grep -E 'refusing|restore:' /tmp/neg.log | head -3", 120)
sh(f"ln -sf /root/s/headless.msnap /root/s/link.msnap; {NEG} --restore /root/s/link.msnap --overlay /root/d/neg.delta --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-RESTORE 'symbolic link' rc=$?; grep -E 'refusing|restore:' /tmp/neg.log | head -3; rm -f /root/s/link.msnap", 120)
sh(f"dd if=/root/s/headless.msnap of=/root/s/trunc.msnap bs=4096 count=200 2>/dev/null; chmod 600 /root/s/trunc.msnap; "
   f"{NEG} --restore /root/s/trunc.msnap --overlay /root/d/neg.delta --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-RESTORE 'truncated file' rc=$?; grep -E 'refusing|restore:' /tmp/neg.log | head -3; rm -f /root/s/trunc.msnap", 120)
sh(f"{NEG} --restore /root/s/headless.msnap --overlay /root/d/b.delta --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-DELTA-IN-USE rc=$?; grep -E 'overlay|in use' /tmp/neg.log | head -3", 300)
sh("ls -la /root/s /root/d | grep neg; rm -f /root/d/neg.delta*")
# sandbox review 3: a delta is never where a Mac can add files: not in a
# snapshot directory (it has .macbox-staging-* folders), not in the share
sh(f"{NEG} --restore /root/s/headless.msnap --overlay /root/s/neg.delta --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-DELTA-IN-SNAPDIR rc=$?; grep -E 'delta|REFUS' /tmp/neg.log | head -3; ls /root/s/neg.delta 2>&1", 120)
sh(f"mkdir -p /home/mac/Mac; {NEG} --restore /root/s/headless.msnap --overlay /home/mac/Mac/neg.delta --headless > /tmp/neg.log 2>&1; "
   f"echo NEG-DELTA-IN-SHARE rc=$?; grep -E 'REFUS' /tmp/neg.log | head -3; rm -f /home/mac/Mac/neg.delta*", 120)

if a.clicks == "apple":
    note("clone A: Special > Shut Down")
    shutdown_a()

# 4. deltas and the frozen base
sh("for d in /root/d/a.delta /root/d/b.delta; do macbox --overlay-info $d 2>&1 | tail -1; done; ls -ls /root/s /root/d; du -k /root/s/* /root/d/*")
# A's delta holds blocks that differ from the base; B's delta is separate
sh("for d in a b; do f=/root/d/$d.delta; info=$(macbox --overlay-info $f 2>&1 | tail -1); "
   "first=$(echo \"$info\" | sed -n 's/.*first \\([0-9-]*\\) last \\([0-9-]*\\).*/\\1/p'); "
   "last=$(echo \"$info\" | sed -n 's/.*first \\([0-9-]*\\) last \\([0-9-]*\\).*/\\2/p'); "
   "doff=$(( ($(stat -c %s $f) - 234881024) / 512 )); "
   "if [ \"$first\" -ge 0 ] 2>/dev/null; then echo $d.delta blocks $first..$last: untitled-folder hits $(dd if=$f bs=512 skip=$((doff+first)) count=$((last-first+1)) 2>/dev/null | grep -c 'untitled folder'); "
   "for b in $(seq $first $last | head -4); do echo block $b: $d.delta $(dd if=$f bs=512 skip=$((doff+b)) count=1 2>/dev/null | md5sum | cut -c1-12) base $(dd if=/dev/sda bs=512 skip=$b count=1 2>/dev/null | md5sum | cut -c1-12); done; "
   "else echo $d.delta empty; fi; done", 900)

timed_md5("/tmp/s2.md5")
sh("cat /tmp/s1.md5 /tmp/s2.md5; cmp /tmp/s1.md5 /tmp/s2.md5 && echo BASE-UNCHANGED-WHOLE-DISK")
sh("for c in a b; do kill -0 $(cat /root/s/$c.pid) 2>/dev/null && echo quit > /root/s/$c.ctl; done; sleep 5; pidof macbox; tail -3 /root/s/a.log /root/s/b.log")

# 6. a writable floppy: the snapshot must wait (refuse), not freeze it.
# A blank image makes the Finder ask to initialize it; Return answers the
# dialogs (initialize, name, erase), the Mac formats the floppy, and from the
# next idle point on the snapshot is postponed because the floppy is
# writable. macbox is ended by its PID (a FIFO write blocks without a reader).
note("trust: writable floppy")
sh("dd if=/dev/zero of=/root/s/f.img bs=1k count=1440 2>/dev/null; chmod 600 /root/s/f.img; rm -f /root/s/fl.ctl"
   + (f"; chown {a.user} /root/s/f.img" if a.user else ""))
sh(f"({MB} --floppy /root/s/f.img --snapshot-save /root/s/fl.msnap --snapshot-when idle:2 > /root/s/fl.log 2>&1 & echo $! > /root/s/fl.pid); sleep 1")
for i in range(8):
    time.sleep(15); shot(f"floppy-{i}")
    monitor("sendkey ret")
wait_log("/root/s/fl.log", "postponed", 300, "/root/s/fl.pid")
shot("floppy-end")
sh("kill $(cat /root/s/fl.pid); sleep 3; grep -E 'postponed|written|floppy|Finder' /root/s/fl.log | head; ls -l /root/s/fl.msnap 2>&1; true", 120)

# the snapshot back to the host: the fuzzer's seed (tools/snapshot/fuzz)
note("copy the snapshot to the host")
sh("gzip -c /root/s/finder.msnap | base64 > /tmp/snap.b64; echo SNAPBEGIN; cat /tmp/snap.b64; echo SNAPEND", 3600)
try:
    raw = open(f"{OUT}/serial.log", "rb").read()
    m = re.findall(rb"SNAPBEGIN\r?\n(.*?)SNAPEND", raw, re.S)
    if m:
        import base64, gzip
        data = gzip.decompress(base64.b64decode(re.sub(rb"[^A-Za-z0-9+/=]", b"", m[-1])))
        open(f"{OUT}/finder.msnap", "wb").write(data)
        note(f"snapshot copied: {OUT}/finder.msnap ({len(data)} bytes)")
except Exception as e:
    note(f"snapshot copy failed: {e}")

# 7. plain cold boot (no snapshot options) for the comparison
if not a.skip_cold:
    note("plain cold boot to the Finder")
    sh(f"({MB} > /root/s/cold.log 2>&1 &); sleep 1")
    wait_log("/root/s/cold.log", "Finder idle", 900)
    time.sleep(3); shot("cold-finder")
    sh("kill $(pidof macbox); sleep 3")
sh("echo ==logs; for f in /root/s/*.log; do echo == $f; grep -v '^  [ad][0-7] ' $f | head -60; done", 300)
if a.hold: pump(None, a.hold)
try: monitor("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
note(f"log: {OUT}/serial.log")
