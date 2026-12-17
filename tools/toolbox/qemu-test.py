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
    ["qemu-system-m68k", "-M", "q800", "-m", str(a.ram),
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
    qemu.stdin.write(f"{cmd}; echo {tag}$?{tag}\n".encode())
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
    nl = out.find(b"\n")          # drop the echoed command line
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

def click_at(x, y):
    """Pointer to the top-left corner, then to (x, y) in small steps so the
    Mac's mouse acceleration stays at 1:1, then click."""
    for _ in range(8):
        mon.cmd("mouse_move -120 -120"); time.sleep(0.05)
    time.sleep(0.5)
    cx = cy = 0
    while cx < x or cy < y:
        dx = min(2, x - cx); dy = min(2, y - cy)
        mon.cmd(f"mouse_move {dx} {dy}")
        cx += dx; cy += dy
        time.sleep(0.04)
    time.sleep(0.5)
    mon.cmd("mouse_button 1"); time.sleep(0.2); mon.cmd("mouse_button 0")

def button_pos(req_hint=None, timeout=90):
    """wait for the agent's 'request N: button K at X,Y' lines in the macbox log"""
    end = time.time() + timeout
    while time.time() < end:
        rc, out = sh("grep 'toolbox agent: request' /var/log/macbox.log | tail -6", 60)
        lines = re.findall(r"request (\d+): button (\d+) at (-?\d+),(-?\d+)", out)
        if lines:
            last = max(int(l[0]) for l in lines)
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
if not read_until(rb"# ", a.boot_timeout):
    raise SystemExit("no shell prompt")
note("shell prompt")
mon = Monitor(mon_path)
sh("export PS1='# '")
end = time.time() + a.boot_timeout
while time.time() < end:
    rc, out = sh("grep -c 'Mac agent running' /var/log/macbox.log", 60)
    if out.strip().splitlines() and out.strip().splitlines()[-1].strip() not in ("", "0"): break
    time.sleep(10)
else:
    shot("no-agent"); sh("tail -30 /var/log/macbox.log"); raise SystemExit("Mac agent never started")
note("Mac agent running")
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
        shot("03b-after-click"); key("esc", 1); wait_file("/tmp/a2", 20)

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
    sh("mkdir -p /home/mac/Projects && echo hello > /home/mac/Projects/readme.txt")
    sh("rm -f /tmp/f1; (macfile open --dir /home/mac/Projects > /tmp/f1.txt; echo $? > /tmp/f1) &")
    last_req, pos = button_pos(last_req, 60)
    time.sleep(6)
    shot("06-macfile-open")
    key("ret", 2)
    out = wait_file("/tmp/f1")
    rc, txt = sh("cat /tmp/f1.txt")
    record("macfile open -> Linux path", out.strip().endswith("0") and "/home/mac/Projects/readme.txt" in txt, txt.strip()[-80:])
    sh("rm -f /tmp/f2; (macfile save --name 'report.txt' > /tmp/f2.txt; echo $? > /tmp/f2) &")
    time.sleep(10)
    shot("07-macfile-save")
    key("ret", 2)
    out = wait_file("/tmp/f2")
    rc, txt = sh("cat /tmp/f2.txt")
    record("macfile save -> Linux path", out.strip().endswith("0") and txt.strip().endswith("/home/mac/report.txt"), txt.strip()[-80:])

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
