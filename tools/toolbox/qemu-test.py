#!/usr/bin/env python3
"""Remote Toolbox end-to-end test on QEMU q800 (docs/remote-toolbox.md).

Boots out/vmlinux + out/initramfs.cpio.gz into the Mac desktop (macbox) from
a copy of a System 7.5.3 disk that has Linux Toolbox (and Note Pad) in
Startup Items, then drives the Linux tools from the serial console and the
Mac through the QEMU monitor (keys, mouse), checking exit codes and output
and saving screenshots:

  tools/toolbox/qemu-test.py --disk out/rtb-test.dsk --out out/rtb-qemu

Prepare the disk with tools/toolbox/make-test-disk.sh. The disk image itself
is never written (a qcow2 overlay in --out takes the changes).
"""
import argparse, os, re, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--disk", required=True)
ap.add_argument("--out", default="out/rtb-qemu")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--append", default="")
ap.add_argument("--icount", type=int, help="QEMU -icount shift=N")
ap.add_argument("--only", default="", help="comma list of test names to run (default: all)")
ap.add_argument("--boot-timeout", type=float, default=900)
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(__file__), "..", ".."))
os.makedirs(a.out, exist_ok=True)
OUT = os.path.abspath(a.out)
mon_path = f"{OUT}/monitor.sock"
if os.path.exists(mon_path): os.unlink(mon_path)
ovl = f"{OUT}/disk-overlay.qcow2"
if os.path.exists(ovl): os.unlink(ovl)
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)

qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram),
     "-kernel", a.kernel, "-initrd", a.initrd,
     "-append", f"console=tty0 console=ttyS0 macbox {a.append}".strip(),
     "-display", "none", "-serial", "stdio", "-g", "800x600x8",
     "-monitor", f"unix:{mon_path},server,nowait",
     "-drive", f"file={ovl},format=qcow2,if=none,id=macdisk", "-device", "scsi-hd,drive=macdisk,scsi-id=0",
     "-nic", "user,model=dp83932"] + (["-icount", f"shift={a.icount}"] if a.icount is not None else []),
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
    """regex on the serial stream; consumes up to the match"""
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
    k = out.find(b"$?")            # drop the echoed command line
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

def key(k, wait=0.25):
    mon.cmd(f"sendkey {k}")
    time.sleep(wait)

KEYS = {" ": "spc", ".": "dot", ",": "comma", "-": "minus", "'": "apostrophe", "/": "slash"}
def type_text(s):
    for ch in s:
        if ch.isalpha() and ch.isupper(): key(f"shift-{ch.lower()}", 0.15)
        elif ch.isalnum(): key(ch, 0.15)
        else: key(KEYS[ch], 0.15)

def grab():
    """framebuffer as (w, h, bytes) from a PPM screendump"""
    p = f"{OUT}/.grab.ppm"
    mon.cmd(f"screendump {p}")
    for _ in range(50):
        if os.path.exists(p) and os.path.getsize(p) > 1000: break
        time.sleep(0.1)
    time.sleep(0.2)
    d = open(p, "rb").read()
    os.unlink(p)
    parts = d.split(b"\n", 3)          # P6, "w h", maxval, data
    w, h = map(int, parts[1].split())
    return w, h, parts[3]

def black(img, x, y):
    w, h, d = img
    i = (y * w + x) * 3
    return d[i] < 64 and d[i + 1] < 64 and d[i + 2] < 64

def move(dx, dy):
    """relative move in 2-unit steps (keeps the Mac's acceleration out of it)"""
    while dx or dy:
        sx = max(-2, min(2, dx)); sy = max(-2, min(2, dy))
        mon.cmd(f"mouse_move {sx} {sy}")
        dx -= sx; dy -= sy
        time.sleep(0.03)
    time.sleep(0.6)

def cursor_pos():
    """Find the arrow's tip (its hot spot): a pixel that changes when the
    pointer moves a little and has the arrow's shape below it."""
    move(-30, -30)
    a = grab()
    move(30, 30)
    b = grab()
    w, h, d = b
    def blk(x, y): return 0 <= x < w and 0 <= y < h and black(b, x, y)
    for y in range(1, h - 3):
        row = y * w
        for x in range(1, w - 3):
            i = (row + x) * 3
            if d[i] < 64 and a[2][i:i + 3] != d[i:i + 3] and \
               blk(x, y + 1) and blk(x + 1, y + 1) and blk(x, y + 2) and blk(x + 1, y + 2) and blk(x + 2, y + 2) and \
               not blk(x - 1, y) and not blk(x + 1, y) and not blk(x, y - 1):
                return (x, y)
    return None

def click_at(x, y):
    """Move the pointer onto (x, y), checked on screenshots, and click."""
    gain = 0.3
    p = cursor_pos()
    for it in range(8):
        if p is None: note("pointer not found"); break
        ex, ey = x - p[0], y - p[1]
        note(f"pointer at {p}, target ({x}, {y}), gain {gain:.2f}")
        if abs(ex) <= 2 and abs(ey) <= 2: break
        cx, cy = int(round(ex / gain)), int(round(ey / gain))
        move(cx, cy)
        q = cursor_pos()
        if q and abs(cx) + abs(cy) > 40:
            g = (abs(q[0] - p[0]) + abs(q[1] - p[1])) / (abs(cx) + abs(cy))
            if 0.05 < g < 5: gain = g
        p = q
    time.sleep(0.5)
    mon.cmd("mouse_button 1"); time.sleep(0.2); mon.cmd("mouse_button 0")

def button_pos(req_hint=None, timeout=90):
    """wait for the agent's 'request N: button K at X,Y' lines in the macbox log"""
    end = time.time() + timeout
    while time.time() < end:
        rc, out = sh("grep 'toolbox agent: request' /var/log/macbox.log | tail -6", 60)
        reqs = [int(r) for r in re.findall(r"request (\d+):", out)]
        lines = re.findall(r"request (\d+): button (\d+) at (-?\d+),(-?\d+)", out)
        if reqs:
            last = max(reqs)
            if req_hint is None or last > req_hint:
                return last, {int(b): (int(x), int(y)) for r, b, x, y in lines if int(r) == last}
        time.sleep(3)
    return None, {}

def record(name, ok, detail=""):
    results.append((name, ok, detail))
    note(f"{'PASS' if ok else 'FAIL'} {name} {detail}")

def wait_file(path, timeout=60):
    end = time.time() + timeout
    while time.time() < end:
        rc, out = sh(f"cat {path} 2>/dev/null", 60)
        if rc == 0 and out.strip(): return out
        time.sleep(2)
    return ""

def want(name):
    return not a.only or name in a.only.split(",")

# ------------------------------------------------------------------ boot
# Since the accounts work the serial console logs in as the user "mac"
# ("mac@copland:~$ "); with "rootshell" in --append it is a root shell ("# ").
# The tools run as whoever that shell is; the default run is the user's.
if not read_until(rb"(\$|#) ", a.boot_timeout):
    raise SystemExit("no shell prompt")
note("shell prompt")
mon = Monitor(mon_path)
sh("export PS1='# '; stty cols 1000")
rc, out = sh("id -u; id")
uid = out.strip().splitlines()[0].strip() if out.strip() else "?"
note(f"serial shell: {out.strip().splitlines()[-1] if out.strip() else '?'}")
results.append(("tools run as uid " + uid, True, out.strip().splitlines()[-1] if out.strip() else ""))
end = time.time() + a.boot_timeout
while time.time() < end:
    rc, out = sh("grep -c 'Mac agent running' /var/log/macbox.log 2>/dev/null || true", 60)
    last = out.strip().splitlines()[-1].strip() if out.strip() else ""
    if last.isdigit() and int(last) > 0: break
    time.sleep(10)
else:
    shot("no-agent"); sh("tail -30 /var/log/macbox.log"); raise SystemExit("Mac agent never started")
note("Mac agent running")
if uid == "0":
    # root (rootshell) is served by every box (SO_PEERCRED), but mactool
    # looks for root's own /run/macbox/0: point it at the box's socket
    # (one socket per Mac: /run/macbox/<uid>/<instance>/toolbox)
    rc, out = sh("ls -d /run/macbox/[1-9]*/*/toolbox | head -1")
    sock = out.strip().splitlines()[-1].strip() if out.strip() else "/run/macbox/0/main/toolbox"
    sh(f"export MACBOX_TOOLBOX={sock}")
    note(f"root shell: MACBOX_TOOLBOX={sock}")
time.sleep(25)        # let the Finder and Note Pad settle
shot("01-desktop")
last_req = 0

if want("ping"):
    rc, out = sh("mactool ping")
    record("ping", rc == 0 and "agent running" in out, out.strip()[-80:])

if want("selftest"):
    rc, out = sh("mactool selftest", 180)
    record("selftest", rc == 0 and "passed" in out, f"rc={rc}")
    rc, out = sh("pidof macbox")
    record("macbox alive after selftest", rc == 0, out.strip())

if want("alert-key"):
    sh("rm -f /tmp/a1; (macalert -i \"Exit status = button index. Unicode: $(printf 'caf\\303\\251 \\342\\200\\234quotes\\342\\200\\235')\" "
       "-b OK -b Cancel 'Hello from Linux! This alert was put up by macalert.'; echo $? > /tmp/a1) &")
    last_req, pos = button_pos(last_req)
    time.sleep(2)
    shot("02-macalert")
    key("ret", 1)
    out = wait_file("/tmp/a1")
    record("macalert Return -> default button (exit 0)", out.strip().endswith("0"), f"exit={out.strip()}")

if want("alert-click"):
    sh("rm -f /tmp/a2; (macalert --icon caution -b Yes -b No -b Maybe -p 'Click the No button'; echo $? > /tmp/a2) &")
    last_req, pos = button_pos(last_req)
    note(f"buttons: {pos}")
    time.sleep(2)
    shot("03-macalert-3buttons")
    if 1 in pos:
        click_at(*pos[1])
    out = wait_file("/tmp/a2", 40)
    record("macalert mouse click on 'No' (exit 1)", out.strip().endswith("1"), f"exit={out.strip()!r}")
    if not out.strip():
        shot("03b-after-click"); key("ret", 1); wait_file("/tmp/a2", 20)

if want("ask"):
    sh("rm -f /tmp/ask; (macask -d 'ignored' 'What is your name?' > /tmp/ask.txt; echo $? > /tmp/ask) &")
    last_req, pos = button_pos(last_req)
    time.sleep(2)
    type_text("Caf"); key("alt-e"); key("e")                   # e acute (dead key)
    type_text(" "); key("alt-bracket_left"); type_text("Mac"); key("alt-shift-bracket_left")   # curly quotes
    time.sleep(1)
    shot("04-macask")
    key("ret", 1)
    out = wait_file("/tmp/ask")
    rc, txt = sh("od -c /tmp/ask.txt | head -3; cat /tmp/ask.txt")
    ok = out.strip().endswith("0")
    rc2, hexd = sh("od -An -tx1 /tmp/ask.txt | tr -d ' \\n'; echo")
    want_hex = "Café “Mac”\n".encode().hex()
    record("macask typed text in UTF-8 (exit 0)", ok and want_hex in hexd.replace("\n", ""), f"exit={out.strip()} hex={hexd.strip()[:80]} want={want_hex}")

if want("dialog"):
    sh("rm -f /tmp/dlg; (macdialog --title 'Linux account' --text 'Settings for the new account.' "
       "--field 'user=User name=guest' --field 'shell=Shell=/bin/sh' --check 'admin=Administrator' "
       "--check 'ssh=Allow SSH=1' --shell > /tmp/dlg.txt; echo $? > /tmp/dlg) &")
    last_req, pos = button_pos(last_req)
    time.sleep(2)
    type_text("anders")
    time.sleep(0.5)
    shot("05-macdialog")
    key("ret", 1)
    out = wait_file("/tmp/dlg")
    rc, txt = sh("cat /tmp/dlg.txt")
    record("macdialog fields and checkboxes", out.strip().endswith("0") and "user='anders'" in txt
           and "shell='/bin/sh'" in txt and "admin='0'" in txt and "ssh='1'" in txt, txt.strip().replace("\n", " | ")[-160:])

if want("file"):
    sh("mkdir -p /home/mac/Mac/Projects && echo hello > /home/mac/Mac/Projects/readme.txt")
    sh("rm -f /tmp/f1; (macfile open --dir /home/mac/Mac/Projects > /tmp/f1.txt; echo $? > /tmp/f1) &")
    last_req, pos = button_pos(last_req, 60)
    time.sleep(6)
    shot("06-macfile-open")
    key("ret", 2)
    out = wait_file("/tmp/f1")
    rc, txt = sh("cat /tmp/f1.txt")
    record("macfile open -> Linux path", out.strip().endswith("0") and "/home/mac/Mac/Projects/readme.txt" in txt, txt.strip()[-80:])
    sh("rm -f /tmp/f2; (macfile save --name 'report.txt' > /tmp/f2.txt; echo $? > /tmp/f2) &")
    time.sleep(10)
    shot("07-macfile-save")
    key("ret", 2)
    out = wait_file("/tmp/f2")
    rc, txt = sh("cat /tmp/f2.txt")
    record("macfile save -> Linux path", out.strip().endswith("0") and txt.strip().endswith("/home/mac/Mac/report.txt"), txt.strip()[-80:])
    # a symbolic link in the share is never in a returned path (the Linux
    # program would write wherever it points; docs/remote-toolbox.md)
    sh("ln -sfn Projects /home/mac/Mac/Lnk; chown -h 501:20 /home/mac/Mac/Lnk")
    sh("rm -f /tmp/f3; (macfile open --dir /home/mac/Mac/Lnk > /tmp/f3.txt 2>&1; echo $? > /tmp/f3) &")
    last_req, pos = button_pos(last_req, 60)
    time.sleep(6)
    shot("07b-macfile-open-link")
    key("ret", 2)
    out = wait_file("/tmp/f3")
    rc, txt = sh("cat /tmp/f3.txt; grep -c 'through a symbolic link' /var/log/macbox.log")
    record("macfile open through a link in the share -> no path (exit 2)", out.strip().endswith("2") and "/home/mac" not in txt,
           (out.strip()[-3:] + " " + txt.strip().replace("\n", " | "))[-120:])
    sh("rm -f /home/mac/Mac/Lnk")

if want("cancel"):
    sh("macalert 'This alert goes away when its Linux program is killed' & echo $! > /tmp/apid")
    last_req, pos = button_pos(last_req)
    time.sleep(2)
    shot("08-before-kill")
    sh("kill $(cat /tmp/apid)")
    time.sleep(6)
    shot("09-after-kill")
    rc, out = sh("mactool ping")
    record("killed client: dialog closed, macbox fine", rc == 0, out.strip()[-60:])

if want("timeout"):
    rc, out = sh("macalert -t 4 'This alert times out in 4 seconds'", 120)
    record("macalert --timeout -> exit 124", rc == 124, f"rc={rc}")

if want("clip"):
    # Linux -> Mac: Note Pad (in Startup Items) must be the front application
    pos_np = None
    shot("10-before-clip")
    rc, out = sh("printf 'From Linux: caf\\303\\251 \\342\\200\\234double\\342\\200\\235 \\342\\200\\230single\\342\\200\\231 na\\303\\257ve \\342\\200\\224 done\\342\\200\\246\\n' | maccopy")
    record("maccopy", rc == 0, f"rc={rc}")
    time.sleep(4)
    key("meta_l-v", 2)
    time.sleep(2)
    shot("11-notepad-after-paste")
    # Mac -> Linux: type some Mac text, select all, copy
    key("ret"); key("alt-u"); key("o")          # o umlaut
    type_text(" Mac"); key("alt-shift-bracket_right"); type_text("s")   # right single quote
    key("meta_l-a", 1); key("meta_l-c", 2)
    time.sleep(2)
    shot("12-notepad-copied")
    rc, out = sh("macpaste > /tmp/paste.txt; echo rc=$?; cat /tmp/paste.txt; od -An -tx1 /tmp/paste.txt | tr -d ' \\n'; echo")
    expect = "From Linux: café “double” ‘single’ naïve — done…\n"
    record("macpaste after Linux->Mac paste in Note Pad", expect.encode().hex() in out.replace("\n", ""), out.strip()[-200:])
    record("macpaste Mac-typed text (ö, ’)", "ö Mac’s".encode().hex() in out.replace("\n", ""), "")

if want("perm"):
    # The box's socket belongs to the user macbox runs as (it is created
    # while macbox is still root and handed over; docs/remote-toolbox.md)
    rc, out = sh("pidof macbox >/dev/null && awk '/^Uid:/ {print $2}' /proc/$(pidof macbox | cut -d' ' -f1)/status")
    box_uid = out.strip().splitlines()[-1].strip() if out.strip() else "?"
    rc, out = sh(f"stat -c '%u:%g %a %F' /run/macbox/{box_uid}/main /run/macbox/{box_uid}/main/toolbox")
    lines = out.strip().splitlines()
    record(f"socket dir and socket belong to the box's user ({box_uid}), 0700/0600",
           len(lines) == 2 and lines[0].startswith(f"{box_uid}:") and " 700 " in lines[0]
           and lines[1].startswith(f"{box_uid}:") and " 600 " in lines[1] and "socket" in lines[1], " | ".join(lines))
    if uid != "0":
        rc, out = sh("MACBOX_TOOLBOX=/run/macbox/0/main/toolbox mactool ping")
        record("root's socket path (none, or not ours) -> exit 69/77", rc in (69, 77), f"rc={rc} {out.strip()[-70:]}")
    else:
        # root shell ("rootshell"): another user against the box's socket
        d = f"/run/macbox/{box_uid}/main"
        sh("adduser -D -H -s /bin/sh tester 2>/dev/null; id tester")
        rc, out = sh(f"MACBOX_TOOLBOX={d}/toolbox chpst -u tester mactool ping")
        record("other user, private socket dir -> exit 77", rc == 77, f"rc={rc} {out.strip()[-80:]}")
        # open the file permissions up: SO_PEERCRED must still refuse
        sh(f"chmod 755 {d}; chmod 666 {d}/toolbox")
        rc, out = sh(f"MACBOX_TOOLBOX={d}/toolbox chpst -u tester mactool ping")
        rc2, log2 = sh("grep -c 'refused a connection from another user' /var/log/macbox.log")
        sh(f"chmod 700 {d}; chmod 600 {d}/toolbox")
        record("other user, open socket -> SO_PEERCRED refuses (exit 69)", rc == 69 and log2.strip().endswith(("1", "2", "3")),
               f"rc={rc} refused-lines={log2.strip()[-3:]}")
        rc, out = sh(f"chpst -u $(awk -F: '$3 == {box_uid} {{print $1; exit}}' /etc/passwd) mactool ping")
        record("the box's user through its own socket -> exit 0", rc == 0, f"rc={rc} {out.strip()[-70:]}")
    rc, out = sh("MACBOX_TOOLBOX=/tmp/nothing-here macalert hi")
    record("no macbox -> exit 69", rc == 69, f"rc={rc} {out.strip()[-70:]}")
    rc, out = sh("macask -p -t 3 'Timeout with -p?'")
    record("macask -p with a timeout -> exit 124, no crash", rc == 124, f"rc={rc} {out.strip()[-70:]}")

sh("grep -i 'toolbox' /var/log/macbox.log | tail -40")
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
