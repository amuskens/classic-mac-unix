#!/usr/bin/env python3
"""Session clipboard end-to-end test on QEMU q800 (docs/desktop.md, "Clipboard").

Boots `desktop macbox showmac rootshell` with two copies of a System 7.5.3 disk that
has Linux Toolbox and Note Pad in Startup Items (tools/toolbox/make-test-disk.sh):
the console Mac in a desktop window, and a second Mac ("clip2", started by
hand from the serial console with macbox-run and MACBOX_DESKTOP) in another.
Then, driving the pointer and keys through the QEMU monitor:

  1. Mac 1 -> Mac 2: type in Mac 1's Note Pad, Copy; click Mac 2's window;
     Paste into its Note Pad (screenshot), and macpaste --mac on Mac 2;
  2. Mac -> Linux: macpaste --desk;
  3. Linux -> Mac: maccopy --desk while Mac 2 is in front (it gets it at
     once), then click Mac 1 and Paste;
  4. a background Mac is not sent the clipboard (Mac 2's macbox log and
     scrap stay as they were) and cannot set it (maccopy --mac into the
     background Mac: the desktop refuses, the clipboard stays);
  5. size limits: maccopy --desk of 70 KB is refused (exit 65); a Mac copy
     of 100 KB empties the desktop clipboard (nobody pastes stale data);
  6. Edit > Show Clipboard (screenshot).

  tools/clipboard/qemu-test.py --disk out/rtb-test.dsk --out out/clip-qemu

The disk image is never written (qcow2 overlays in --out take the changes).
"""
import argparse, os, re, socket, subprocess, sys, time
# mac gets the test password in a copy of the initramfs: the desktop's
# first-password step is tools/accounts/first-password-test.py's subject
# (docs/accounts.md, "Tests")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import initrd_with_password  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--disk", required=True)
ap.add_argument("--out", default="out/clip-qemu")
ap.add_argument("--ram", type=int, default=256)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--append", default="")
ap.add_argument("--boot-timeout", type=float, default=900)
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(__file__), "..", ".."))
os.makedirs(a.out, exist_ok=True)
OUT = os.path.abspath(a.out)
mon_path = f"{OUT}/monitor.sock"
if os.path.exists(mon_path): os.unlink(mon_path)
ovl = []
for i in (1, 2):
    p = f"{OUT}/disk{i}-overlay.qcow2"
    if os.path.exists(p): os.unlink(p)
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), p], check=True)
    ovl.append(p)

SW, SH = 1152, 870
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram),
     "-kernel", a.kernel, "-initrd", initrd_with_password(a.initrd, OUT),
     "-append", f"console=tty0 console=ttyS0 desktop macbox showmac rootshell {a.append}".strip(),
     "-display", "none", "-serial", "stdio", "-g", f"{SW}x{SH}x8",
     "-monitor", f"unix:{mon_path},server,nowait",
     "-drive", f"file={ovl[0]},format=qcow2,if=none,id=d1", "-device", "scsi-hd,drive=d1,scsi-id=0",
     "-drive", f"file={ovl[1]},format=qcow2,if=none,id=d2", "-device", "scsi-hd,drive=d2,scsi-id=1",
     "-nic", "user,model=dp83932"],
    stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
os.set_blocking(qemu.stdout.fileno(), False)
log = open(f"{OUT}/serial.log", "wb")
buf = b""
results = []
t0 = time.time()

def note(s):
    line = f"[{time.time() - t0:7.1f}s] {s}"
    print(line, flush=True)
    log.write(("\n*** " + line + "\n").encode()); log.flush()

def pump(timeout):
    global buf
    end = time.time() + timeout
    while time.time() < end:
        try: chunk = qemu.stdout.read(4096)
        except BlockingIOError: chunk = None
        if chunk:
            log.write(chunk); log.flush(); buf += chunk
            return True
        if qemu.poll() is not None: raise SystemExit("QEMU exited")
        time.sleep(0.05)
    return False

def read_until(pattern, timeout):
    global buf
    rx = re.compile(pattern)
    end = time.time() + timeout
    while True:
        m = rx.search(buf)
        if m:
            buf = buf[m.end():]
            return m
        if time.time() > end: return None
        pump(min(1.0, max(0.05, end - time.time())))

seq = 0
def sh(cmd, timeout=120):
    """run a shell command on the serial console; returns (rc, output)"""
    global seq, buf
    seq += 1
    tag = f"__RC{seq}__"
    buf = b""
    sep = " " if cmd.rstrip().endswith("&") else "; "
    qemu.stdin.write(f"{cmd}{sep}echo {tag}$?{tag}\n".encode())
    rx = re.compile(rf"{tag}(\d+){tag}".encode())
    end = time.time() + timeout
    while True:
        m = rx.search(buf)
        if m: break
        if time.time() > end:
            note(f"timeout: {cmd}")
            return None, ""
        pump(1.0)
    out = buf[:m.start()]
    buf = buf[m.end():]
    k = out.find(b"$?")
    nl = out.find(b"\n", k if k >= 0 else 0)
    out = out[nl + 1:] if nl >= 0 else b""
    return int(m.group(1)), out.decode("utf-8", "replace").replace("\r", "")

class Monitor:
    def __init__(self, path):
        for _ in range(100):
            try:
                self.s = socket.socket(socket.AF_UNIX); self.s.connect(path); break
            except OSError: time.sleep(0.1)
        self.s.settimeout(5); self.read()
    def read(self):
        out = b""
        try:
            while not out.endswith(b"(qemu) "):
                d = self.s.recv(65536)
                if not d: break
                out += d
        except socket.timeout: pass
        return out.decode(errors="replace")
    def cmd(self, c):
        self.s.sendall(c.encode() + b"\n")
        return self.read()

mon = None

def shot(name):
    p = f"{OUT}/{name}"
    mon.cmd(f"screendump {p}.ppm")
    time.sleep(0.5)
    subprocess.run(["sips", "-s", "format", "png", f"{p}.ppm", "--out", f"{p}.png"], capture_output=True)
    try: os.unlink(f"{p}.ppm")
    except OSError: pass
    note(f"screenshot {p}.png")

def key(k, wait=0.3):
    mon.cmd(f"sendkey {k}")
    time.sleep(wait)

KEYS = {" ": "spc", ".": "dot", ",": "comma", "-": "minus", "'": "apostrophe", "/": "slash", ":": "shift-semicolon"}
def type_text(s):
    for ch in s:
        if ch.isalpha() and ch.isupper(): key(f"shift-{ch.lower()}", 0.2)
        elif ch.isalnum(): key(ch, 0.2)
        else: key(KEYS[ch], 0.2)

def record(name, ok, detail=""):
    results.append((name, ok, detail))
    note(f"{'PASS' if ok else 'FAIL'} {name} {detail}")

def desk_stats():
    """(pointer, [(id, title, x0, y0, w, h, front)]) from desk's SIGUSR1 dump"""
    sh("kill -USR1 $(pidof desk); sleep 0.5")
    rc, out = sh("awk '/stats:/ {n = NR} {l[NR] = $0} END {for (i = n; i <= NR; i++) print l[i]}' /run/desk/desk.log")
    m = re.search(r"pointer (-?\d+),(-?\d+)", out)
    wins = [(int(i), t, int(x), int(y), int(w), int(h), bool(f)) for i, t, x, y, w, h, f in
            re.findall(r'window (\d+) "([^"]*)" at (-?\d+),(-?\d+) (\d+)x(\d+)( front)?', out)]
    return ((int(m.group(1)), int(m.group(2))) if m else None), wins

def pointer_to(x, y):
    """move desk's pointer to (x, y): QEMU's mouse is relative, so steer
    with desk's own idea of the pointer"""
    for it in range(6):
        p, _ = desk_stats()
        if p is None: return False
        dx, dy = x - p[0], y - p[1]
        if abs(dx) <= 1 and abs(dy) <= 1: return True
        while dx or dy:
            sx = max(-8, min(8, dx)); sy = max(-8, min(8, dy))
            mon.cmd(f"mouse_move {sx} {sy}")
            dx -= sx; dy -= sy
            time.sleep(0.02)
        time.sleep(0.5)
    p, _ = desk_stats()
    return p is not None and abs(p[0] - x) <= 2 and abs(p[1] - y) <= 2

def click(x, y, hold=0.2):
    pointer_to(x, y)
    mon.cmd("mouse_button 1"); time.sleep(hold); mon.cmd("mouse_button 0")
    time.sleep(0.5)

def drag(x0, y0, x1, y1):
    pointer_to(x0, y0)
    mon.cmd("mouse_button 1"); time.sleep(0.3)
    dx, dy = x1 - x0, y1 - y0
    while dx or dy:
        sx = max(-8, min(8, dx)); sy = max(-8, min(8, dy))
        mon.cmd(f"mouse_move {sx} {sy}")
        dx -= sx; dy -= sy
        time.sleep(0.03)
    time.sleep(0.5)
    mon.cmd("mouse_button 0"); time.sleep(1)

def mac_windows():
    _, wins = desk_stats()
    return [w for w in wins if w[1] != "" and w[4] >= 300]

def log_count(path, pattern):
    rc, out = sh(f"grep -c '{pattern}' {path} 2>/dev/null || true")
    v = out.strip().splitlines()[-1].strip() if out.strip() else "0"
    return int(v) if v.isdigit() else 0

def wait_log(path, pattern, timeout, at_least=1):
    end = time.time() + timeout
    while time.time() < end:
        if log_count(path, pattern) >= at_least: return True
        time.sleep(5)
    return False

# ------------------------------------------------------------------ boot
if not read_until(rb"(\$|#) ", a.boot_timeout):
    raise SystemExit("no shell prompt")
mon = Monitor(mon_path)
sh("export PS1='# '; stty cols 1000")
rc, out = sh("id -u")
note(f"serial shell uid {out.strip()}")
if not wait_log("/var/log/macbox.log", "Mac agent running", a.boot_timeout):
    shot("no-agent"); raise SystemExit("Mac 1's agent never started")
note("Mac 1 agent running")
rc, out = sh("ls -d /run/macbox/[1-9]*/main/toolbox | head -1")
SOCK1 = out.strip().splitlines()[-1].strip()

# Mac 2: the second disk, in a desktop window (until macbox-run gives
# instances windows itself)
sh("sed -e 's/^instance second/instance clip2/' -e 's#/second/#/clip2/#g' -e 's/^ramsize .*/ramsize 16/' "
   "-e '/^nogui/d' -e '/^fbdevicefile/d' /etc/macbox/instances/second > /etc/macbox/instances/clip2; "
   "chmod 644 /etc/macbox/instances/clip2")
rc, out = sh("MACBOX_DESKTOP=/run/desk/socket /usr/sbin/macbox-run clip2")
note(f"macbox-run clip2: rc={rc} {out.strip()[-120:]}")
LOG2 = "/var/log/macbox-clip2.log"
if not wait_log(LOG2, "Mac agent running", a.boot_timeout):
    shot("no-agent-2"); sh(f"tail -30 {LOG2}"); raise SystemExit("Mac 2's agent never started")
rc, out = sh("ls -d /run/macbox/[1-9]*/clip2/toolbox | head -1")
SOCK2 = out.strip().splitlines()[-1].strip()
note(f"sockets: {SOCK1} {SOCK2}")
time.sleep(20)        # Finder and Note Pad settle

wins = mac_windows()
note(f"windows: {wins}")
if len(wins) < 2: shot("no-two-windows"); raise SystemExit("two Mac windows expected")
# wins[0] is the front one: Mac 2 (created last). Drag it to the right so
# both title bars can be clicked.
w2 = [w for w in wins if w[6]][0]
w1 = [w for w in wins if w is not w2][0]
drag(w2[2] + 60, w2[3] - 10, SW - w2[4] - 8 + 60, w2[3] - 10)
wins = mac_windows()
w2 = [w for w in wins if w[0] == w2[0]][0]
w1 = [w for w in wins if w[0] == w1[0]][0]
note(f"Mac 1 window {w1}, Mac 2 window {w2}")
def title1(): return (w1[2] + 40, w1[3] - 10)
def title2(): return (w2[2] + w2[4] - 60, w2[3] - 10)
shot("01-two-macs")

def mac_paste(sock):
    rc, out = sh(f"MACBOX_TOOLBOX={sock} macpaste --mac; echo")
    return rc, out

# 1. Mac 1 -> Mac 2
click(*title1())
time.sleep(2)
key("meta_l-a", 1)
type_text("Copied in Mac 1, pasted in Mac 2.")
key("meta_l-a", 1); key("meta_l-c", 2)
shot("02-mac1-copied")
click(*title2())
time.sleep(6)            # Mac 1's sync, the desktop's clipboard into Mac 2
rc, out = sh("grep 'clipboard' /run/desk/desk.log | tail -8; grep 'clipboard' /var/log/macbox.log | tail -4; "
             f"grep 'clipboard' {LOG2} | tail -4")
key("meta_l-a", 1); key("meta_l-v", 3)
shot("03-mac2-pasted")
rc, out = mac_paste(SOCK2)
record("Mac 1 -> Mac 2: Mac 2's scrap holds Mac 1's copy", "Copied in Mac 1, pasted in Mac 2." in out, out.strip()[-80:])

# 2. Mac -> Linux
rc, out = sh("macpaste --desk; echo")
record("Mac -> Linux: macpaste --desk", rc == 0 and "Copied in Mac 1, pasted in Mac 2." in out, f"rc={rc} {out.strip()[-80:]}")

# 3. Linux -> Mac: Mac 2 is in front and gets it at once; Mac 1 when clicked
n1 = log_count("/var/log/macbox.log", "clipboard: from the desktop")
rc, out = sh("printf 'From Linux: caf\\303\\251 \\342\\200\\234quoted\\342\\200\\235' | maccopy --desk")
record("maccopy --desk", rc == 0, f"rc={rc} {out.strip()[-80:]}")
time.sleep(5)
rc, out = mac_paste(SOCK2)
record("Linux -> front Mac (Mac 2) at once", "From Linux: café “quoted”" in out, out.strip()[-80:])
# 4a. Mac 1 is in the background: it was not sent it
rc, out = mac_paste(SOCK1)
record("background Mac 1 not sent the clipboard", "From Linux" not in out and
       log_count("/var/log/macbox.log", "clipboard: from the desktop") == n1, out.strip()[-80:])
click(*title1())
time.sleep(6)
key("meta_l-a", 1); key("meta_l-v", 3)
shot("04-mac1-pasted-from-linux")
rc, out = mac_paste(SOCK1)
record("Linux -> Mac 1 after a click on its window", "From Linux: café “quoted”" in out, out.strip()[-80:])

# 4b. A background Mac cannot set the clipboard: Linux puts text into
# Mac 2's own scrap (Mac 1 in front); its macbox offers it to the desktop,
# which refuses it
refused0 = log_count("/run/desk/desk.log", "refused the clipboard from")
rc, out = sh(f"MACBOX_TOOLBOX={SOCK2} maccopy --mac 'Background Mac text'")
time.sleep(5)
rc, out = sh("macpaste --desk; echo")
record("background Mac cannot set the clipboard",
       "Background Mac text" not in out and log_count("/run/desk/desk.log", "refused the clipboard from") > refused0,
       out.strip()[-60:])
rc, out = sh("grep 'refused the clipboard' /run/desk/desk.log | tail -2")
note(out.strip())

# 5. Size limits
rc, out = sh("head -c 70000 /dev/zero | tr '\\0' 'x' | maccopy --desk")
record("maccopy --desk of 70 KB refused (exit 65)", rc == 65, f"rc={rc} {out.strip()[-80:]}")
rc, out = sh(f"head -c 100000 /dev/zero | tr '\\0' 'y' | MACBOX_TOOLBOX={SOCK1} maccopy --mac")
time.sleep(5)
rc, out = sh("macpaste --desk; echo rc=$?")
record("a Mac copy larger than 64 KB empties the desktop clipboard", "rc=1" in out and "From Linux" not in out,
       out.strip()[-80:])
rc, out = sh("grep 'clipboard' /run/desk/desk.log | tail -4; grep 'clipboard' /var/log/macbox.log | tail -3")

# 6. Edit > Show Clipboard
sh("printf 'Shown in Edit > Show Clipboard' | maccopy --desk")
pointer_to(100, 8)
mon.cmd("mouse_button 1"); time.sleep(0.8)
shot("05-edit-menu")
# the Edit menu's items are 16 pixels high from y 20 (separators too):
# "Show Clipboard", the 8th, is at 132-147
pointer_to(100, 140)
p, _ = desk_stats()
note(f"pointer in the menu at {p}")
shot("05b-edit-menu-down")
mon.cmd("mouse_button 0"); time.sleep(2)
shot("06-show-clipboard")
_, wins = desk_stats()
record("Edit > Show Clipboard opens a window", any(w[1] == "Clipboard" for w in wins), str([w[1] for w in wins]))

# the logs, for the record (serial.log)
sh(f"grep -i 'clipboard' /run/desk/desk.log; tail -60 /var/log/macbox.log; tail -60 {LOG2}")
shot("99-final")
try: mon.cmd("quit")
except OSError: pass
try: qemu.wait(10)
except subprocess.TimeoutExpired: qemu.kill()
print("\n==== results")
for n, ok, d in results:
    print(f"{'PASS' if ok else 'FAIL'}  {n}  {d}")
open(f"{OUT}/results.txt", "w").write("".join(f"{'PASS' if ok else 'FAIL'}  {n}  {d}\n" for n, ok, d in results))
sys.exit(0 if results and all(ok for _, ok, _ in results) else 1)
