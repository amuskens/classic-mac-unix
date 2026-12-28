#!/usr/bin/env python3
"""PDF Printer end-to-end test on QEMU q800 (docs/pdf-printer.md).

Boots out/vmlinux + out/initramfs.cpio.gz with `macbox rootshell` from a
copy of the System 7.5.3 disk with PDF Printer (Extensions), Linux Toolbox
(Startup Items) and SimpleText (Apple Menu Items) installed, starts the fake
print service tools/pdfprinter/fakeprintd in the guest (handed in on a raw
second disk), then drives the Mac through the QEMU monitor:

  1. Chooser (opened with `mactool apple Chooser`): click the PDF Printer
     icon (found on the screen by its bitmap), close the Chooser.
  2. SimpleText: type a line, Command-P, check our Print dialog, Return.
  3. Check what fakeprintd received (JOB, PAGE, END, the user's uid) and
     copy the page out to OUT/page-1.pict.

  tools/pdfprinter/qemu-test.py [--out out/pdfprinter-qemu] [--kernel K]

images/system753.dsk (or $DISK) is never written: the test works on a copy.
"""
import argparse, base64, gzip, os, re, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/pdfprinter-qemu")
ap.add_argument("--disk", help="a prepared disk (default: make one from $DISK or images/system753.dsk)")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--fakeprintd", default="out/pdfprinter/fakeprintd")
ap.add_argument("--boot-timeout", type=float, default=900)
ap.add_argument("--keep", action="store_true", help="leave QEMU running at the end (Ctrl-C to stop)")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(__file__), "..", ".."))
os.makedirs(a.out, exist_ok=True)
OUT = os.path.abspath(a.out)
ICON = os.path.join(os.path.dirname(os.path.abspath(__file__)), "make-icon.py")

# ------------------------------------------------------------------ disks
disk = a.disk
if not disk:
    disk = f"{OUT}/pdf-test.dsk"
    subprocess.run(["scripts/install-mac-apps.sh", "--copy", disk], check=True)
    env = dict(os.environ, HOME=OUT)            # (hfsutils keep their state in $HOME)
    subprocess.run(["hmount", disk], check=True, env=env, capture_output=True)
    try:
        subprocess.run(["hcopy", "-m", ":Apple Extras:SimpleText", f"{OUT}/simpletext.bin"], check=True, env=env)
        subprocess.run(["hcopy", "-m", f"{OUT}/simpletext.bin", ":System Folder:Apple Menu Items:SimpleText"],
                       check=True, env=env)
    finally:
        subprocess.run(["humount"], env=env, capture_output=True)
        if os.path.exists(f"{OUT}/simpletext.bin"): os.unlink(f"{OUT}/simpletext.bin")
fp = open(a.fakeprintd, "rb").read()
fp_blocks = (len(fp) + 511) // 512
open(f"{OUT}/fakeprintd.raw", "wb").write(fp + b"\0" * (fp_blocks * 512 - len(fp)))

mon_path = f"/tmp/pdfp-mon-{os.getpid()}.sock"
if os.path.exists(mon_path): os.unlink(mon_path)
ovl = f"{OUT}/disk-overlay.qcow2"
if os.path.exists(ovl): os.unlink(ovl)
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(disk), ovl], check=True)

qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram),
     "-kernel", a.kernel, "-initrd", a.initrd,
     "-append", "console=tty0 console=ttyS0 macbox rootshell",
     "-display", "none", "-serial", "stdio", "-g", "800x600x8",
     "-monitor", f"unix:{mon_path},server,nowait",
     "-drive", f"file={ovl},format=qcow2,if=none,id=macdisk", "-device", "scsi-hd,drive=macdisk,scsi-id=0",
     "-drive", f"file={OUT}/fakeprintd.raw,format=raw,if=none,id=fp,readonly=on", "-device", "scsi-hd,drive=fp,scsi-id=1",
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
        try: chunk = qemu.stdout.read(65536)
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
    """a shell command on the serial console: (rc, output)"""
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
        if ch.isalpha() and ch.isupper(): key(f"shift-{ch.lower()}", 0.15)
        elif ch.isalnum(): key(ch, 0.15)
        else: key(KEYS[ch], 0.15)


def grab():
    p = f"{OUT}/.grab.ppm"
    mon.cmd(f"screendump {p}")
    for _ in range(50):
        if os.path.exists(p) and os.path.getsize(p) > 1000: break
        time.sleep(0.1)
    time.sleep(0.2)
    d = open(p, "rb").read()
    os.unlink(p)
    parts = d.split(b"\n", 3)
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
    """the arrow's hot spot: a pixel that changes when the pointer moves and
    has the arrow's shape below it"""
    move(-30, -30)
    a_ = grab()
    move(30, 30)
    b = grab()
    w, h, d = b
    def blk(x, y): return 0 <= x < w and 0 <= y < h and black(b, x, y)
    for y in range(1, h - 3):
        row = y * w
        for x in range(1, w - 3):
            i = (row + x) * 3
            if d[i] < 64 and a_[2][i:i + 3] != d[i:i + 3] and \
               blk(x, y + 1) and blk(x + 1, y + 1) and blk(x, y + 2) and blk(x + 1, y + 2) and blk(x + 2, y + 2) and \
               not blk(x - 1, y) and not blk(x + 1, y) and not blk(x, y - 1):
                return (x, y)
    return None


def click_at(x, y, double=False):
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
    for _ in range(2 if double else 1):
        mon.cmd("mouse_button 1"); time.sleep(0.15); mon.cmd("mouse_button 0"); time.sleep(0.15)


def icon_rows():
    """our 32x32 Chooser icon (tools/pdfprinter/make-icon.py), as rows of X/."""
    src = open(ICON).read()
    art = re.search(r'big = """\n(.*?)"""', src, re.S).group(1)
    return art.strip("\n").split("\n")


def find_icon(img):
    """top-left of the PDF Printer icon on the screen (black where the icon
    is black, not black where it is white inside its outline), or None"""
    w, h, d = img
    rows = icon_rows()
    key_row = 11                                    # the printer's top edge: 26 black pixels
    k0 = rows[key_row].index("X")
    run = rows[key_row].count("X")
    for y in range(key_row, h - 32 + key_row):
        line = "".join("X" if d[(y * w + x) * 3] < 64 else "." for x in range(w))
        start = 0
        while True:
            i = line.find("X" * run, start)
            if i < 0: break
            start = i + 1
            x0, y0 = i - k0, y - key_row
            if x0 < 0 or x0 + 32 > w: continue
            ok = True
            for r, pat in enumerate(rows):
                for c, ch in enumerate(pat):
                    if ch == "X" and not black(img, x0 + c, y0 + r):
                        ok = False; break
                if not ok: break
            if ok: return x0, y0
    return None


def record(name, ok, detail=""):
    results.append((name, ok, detail))
    note(f"{'PASS' if ok else 'FAIL'} {name} {detail}")


def fetch(guest, host):
    rc, out = sh(f"echo FBEGIN; gzip -c {guest} | base64; echo FEND", 300)
    m = re.findall(r"FBEGIN\n(.*?)FEND", out or "", re.S)
    if not m: return False
    data = gzip.decompress(base64.b64decode(re.sub(r"[^A-Za-z0-9+/=]", "", m[-1])))
    open(host, "wb").write(data)
    return True


def fakelog():
    rc, out = sh("cat /tmp/fakeprint.log")
    return out


try:
    # -------------------------------------------------------------- boot
    if not read_until(rb"(\$|#) ", a.boot_timeout):
        raise SystemExit("no shell prompt")
    note("shell prompt")
    mon = Monitor(mon_path)
    sh("export PS1='# '; stty cols 1000")
    rc, out = sh(f"dd if=/dev/sdb of=/tmp/fakeprintd bs=512 count={fp_blocks} 2>/dev/null; chmod 755 /tmp/fakeprintd; "
                 "/tmp/fakeprintd > /tmp/fakeprint.log 2>&1 &")
    time.sleep(2)
    record("fake print service started", "listening" in fakelog())
    end = time.time() + a.boot_timeout
    while time.time() < end:
        rc, out = sh("grep -c 'Mac agent running' /var/log/macbox.log 2>/dev/null || true", 60)
        last = out.strip().splitlines()[-1].strip() if out.strip() else ""
        if last.isdigit() and int(last) > 0: break
        time.sleep(10)
    else:
        shot("no-agent"); sh("tail -30 /var/log/macbox.log"); raise SystemExit("Mac agent never started")
    note("Mac agent running")
    rc, out = sh("ls -d /run/macbox/[1-9]*/*/toolbox | head -1")
    sock = out.strip().splitlines()[-1].strip() if out.strip() else "/run/macbox/0/main/toolbox"
    sh(f"export MACBOX_TOOLBOX={sock}")
    rc, out = sh("grep -E 'LinuxPrint|print:' /var/log/macbox.log")
    record(".LinuxPrint driver installed", ".LinuxPrint driver installed" in out, out.strip()[-160:])
    time.sleep(20)
    shot("01-desktop")

    # ---------------------------------------------------------- Chooser
    sh("mactool apple Chooser")
    time.sleep(15)
    shot("02-chooser")
    img = grab()
    pos = find_icon(img)
    record("PDF Printer icon in the Chooser", pos is not None, str(pos))
    if pos:
        click_at(pos[0] + 16, pos[1] + 14)
        time.sleep(4)
        shot("03-chooser-selected")
    key("meta_l-w", 4)
    shot("04-chooser-closed")
    key("ret", 3)                                   # "Please choose Page Setup..." if it asks
    shot("05-after-chooser")

    # ------------------------------------------------------- SimpleText
    sh("mactool apple SimpleText")
    time.sleep(20)
    shot("06-simpletext")
    type_text("Hello from SimpleText on Copland. Printed to PDF via macbox.")
    time.sleep(1)
    key("meta_l-p", 8)
    shot("07-print-dialog")
    key("ret", 2)
    out = ""
    for _ in range(30):
        out = fakelog()
        if "END job" in out: break
        time.sleep(3)
    shot("08-after-print")
    note("fakeprintd:\n" + out)
    m = re.search(r"JOB (\d+) uid (\d+) kind (\d+) pages (\d+) page (\d+) x (\d+) name \"([^\"]*)\" app \"([^\"]*)\"", out)
    record("JOB arrived", m is not None, m.group(0) if m else "")
    if m:
        record("JOB from the Mac's user (not root)", m.group(2) != "0", f"uid {m.group(2)}")
        record("JOB page size US Letter", (m.group(5), m.group(6)) == ("612", "792"))
        record("JOB app SimpleText", m.group(8) == "SimpleText", m.group(8))
    pm = re.search(r"job (\d+) page 1: (\d+) bytes -> (\S+)", out)
    record("PAGE arrived", pm is not None, pm.group(0) if pm else "")
    record("END answered", "END job" in out)
    rc, mlog = sh("grep 'print:' /var/log/macbox.log")
    note("macbox:\n" + mlog)
    record("macbox: job queued", "queued" in mlog)
    if pm and fetch(pm.group(3), f"{OUT}/page-1.pict"):
        d = open(f"{OUT}/page-1.pict", "rb").read()
        pic = d[512:]
        top, left, bottom, right = [int.from_bytes(pic[i:i + 2], "big", signed=True) for i in (2, 4, 6, 8)]
        v2 = pic[10:12] == b"\x00\x11" and pic[12:14] == b"\x02\xff"
        text = b"Hello from SimpleText" in pic
        record("page is a PICT 2 with the paper as its frame",
               v2 and (top, left, bottom, right) == (-18, -18, 774, 594), f"frame {top},{left},{bottom},{right}, v2 {v2}")
        record("page holds the typed text", text)
        note(f"page saved: {OUT}/page-1.pict ({len(pic)} bytes)")
finally:
    passed = sum(1 for r in results if r[1])
    with open(f"{OUT}/results.txt", "w") as f:
        for n, ok, d in results:
            f.write(f"{'PASS' if ok else 'FAIL'} {n} {d}\n")
    note(f"{passed}/{len(results)} passed; results in {OUT}/results.txt")
    if a.keep:
        note("QEMU keeps running (--keep); monitor at " + mon_path)
        try:
            while qemu.poll() is None: pump(1)
        except KeyboardInterrupt: pass
    qemu.kill()
