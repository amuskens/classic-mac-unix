#!/usr/bin/env python3
"""About This Computer with the Bluebox, in QEMU (docs/desktop.md).

  python3 tools/desktop/about-memory-test.py [--out out/about-memory]

Boots `desktop macbox showmac rootshell` on a q800 with one SCSI disk (a
qcow2 overlay of images/system753.dsk) and opens About This Computer from
the Apple menu twice: as soon as desk runs (the Bluebox may still be
booting: its row then says "Starting") and after the Bluebox reaches its
Finder. Screenshots, the macbox processes' VmRSS/VmSwap and its --ramsize,
for comparison with the rows, and report.txt go to --out.
"""
import argparse, os, sys, re, socket, subprocess, threading, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import initrd_with_password  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/about-memory")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--geometry", default="800x600x8")
ap.add_argument("--append", default="")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
SW, SH = (int(v) for v in a.geometry.split("x")[:2])
MON, SER = f"{OUT}/mon.sock", f"{OUT}/ser.sock"
for p in (MON, SER, f"{OUT}/serial.log"):
    if os.path.exists(p): os.unlink(p)
results = []
report = open(f"{OUT}/report.txt", "w")

def note(text):
    print(text, flush=True)
    report.write(text + "\n"); report.flush()

def step(name, ok, detail=""):
    results.append((name, bool(ok)))
    note(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}")

ovl = f"{OUT}/disk-overlay.qcow2"
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
append = f"console=tty0 console=ttyS0 desktop macbox showmac rootshell {a.append}".strip()
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-initrd", initrd_with_password(a.initrd, OUT),
     "-append", append, "-display", "none", "-g", a.geometry,
     "-chardev", f"socket,id=s0,path={SER},server=on,wait=off,logfile={OUT}/serial.log",
     "-serial", "chardev:s0", "-monitor", f"unix:{MON},server,nowait", "-nic", "user,model=dp83932",
     "-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"],
    stdin=subprocess.DEVNULL, stdout=open(f"{OUT}/qemu.out", "wb"), stderr=subprocess.STDOUT)

def monitor(cmd, wait=0.1):
    for _ in range(50):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(MON); break
        except OSError: time.sleep(0.2)
    s.sendall(cmd.encode() + b"\n"); time.sleep(wait)
    s.settimeout(0.3); out = b""
    try:
        while True:
            d = s.recv(65536)
            if not d: break
            out += d
    except OSError: pass
    s.close()
    return out.decode(errors="replace")

ser = None
def serial():
    global ser
    if ser is None:
        for _ in range(100):
            try:
                ser = socket.socket(socket.AF_UNIX); ser.connect(SER); break
            except OSError: ser = None; time.sleep(0.2)
        def drain(sk):	# (QEMU logs to serial.log; an unread socket stalls the port)
            while True:
                try:
                    if not sk.recv(65536): break
                except OSError: break
        threading.Thread(target=drain, args=(ser,), daemon=True).start()
    return ser

def log_text(start=0):
    try:
        with open(f"{OUT}/serial.log", "rb") as f:
            f.seek(start)
            return f.read().decode(errors="replace")
    except OSError: return ""

def sh(cmd, timeout=120):
    """Run a shell command on the root serial console; return its output."""
    tag = f"@@{time.time_ns() % 10**9}"
    start = os.path.getsize(f"{OUT}/serial.log") if os.path.exists(f"{OUT}/serial.log") else 0
    serial().sendall(f"echo {tag}B; {cmd}; echo {tag}E\n".encode())
    end = time.time() + timeout
    while time.time() < end:
        m = re.search(re.escape(tag) + r"B\r?\n(.*?)" + re.escape(tag) + "E", log_text(start), re.S)
        if m: return re.sub(r"\x1b\[[0-9;]*m", "", m.group(1).replace("\r", ""))
        time.sleep(0.5)
    return ""

def screen(name=None):
    ppm = f"{OUT}/cur.ppm"
    if os.path.exists(ppm): os.unlink(ppm)
    monitor(f"screendump {ppm}", 0.5)
    for _ in range(20):
        if os.path.exists(ppm) and os.path.getsize(ppm) > 1000: break
        time.sleep(0.2)
    data = open(ppm, "rb").read()
    if name:
        subprocess.run(["sips", "-s", "format", "png", ppm, "--out", f"{OUT}/{name}.png"], capture_output=True)
    os.unlink(ppm)
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    return int(m.group(1)), int(m.group(2)), data[m.end():]

def dark(img, x0, x1, y0, y1):
    w, h, px = img
    n = 0
    for y in range(max(y0, 0), min(y1, h)):
        for x in range(max(x0, 0), min(x1, w)):
            i = (y * w + x) * 3
            if px[i] + px[i + 1] + px[i + 2] < 200: n += 1
    return n

def finder_in(img, x0, y0, w):
    """The Finder's menu bar at the top of a Mac screen whose top-left is x0,y0"""
    return dark(img, x0 + 30, x0 + w - 30, y0 + 1, y0 + 2) < 40 and 40 < dark(img, x0 + 205, x0 + 260, y0 + 3, y0 + 16) < 400

def wait_for(pred, timeout, every=5):
    end = time.time() + timeout
    while time.time() < end:
        r = pred()
        if r: return r
        time.sleep(every)
    return None

# ---------------------------------------------------------------- pointer
# QEMU's ADB mouse is relative: pin the pointer at the top-left corner with
# large moves, then keep track of where it is (desk moves it 1:1).
ptr = [0, 0]
def ptr_home():
    for _ in range(int(max(SW, SH) / 100) + 4): monitor("mouse_move -120 -120", 0.05)
    time.sleep(0.5)
    ptr[0] = ptr[1] = 0
def ptr_to(x, y):
    dx, dy = x - ptr[0], y - ptr[1]
    while dx or dy:
        sx = max(-60, min(60, dx)); sy = max(-60, min(60, dy))
        monitor(f"mouse_move {sx} {sy}", 0.05)
        dx -= sx; dy -= sy
    ptr[0], ptr[1] = x, y
    time.sleep(0.5)
def press(): monitor("mouse_button 1", 0.3)
def release(): monitor("mouse_button 0", 0.3)
def click(x, y):
    ptr_to(x, y); press(); time.sleep(0.2); release(); time.sleep(0.5)

def desk_log(): return sh("cat /run/desk/desk.log")

def mac_windows():
    """{title: (id, x0, y0, w, h)} from desk's log"""
    wins = {}
    for m in re.finditer(r'Mac window (\d+) "(.*?)" (\d+)x(\d+) at (\d+),(\d+)', desk_log()):
        wins[m.group(2)] = (int(m.group(1)), int(m.group(5)), int(m.group(6)), int(m.group(3)), int(m.group(4)))
    return wins

ABOUT_W, ABOUT_H = 380, 240
def about(name):
    """About This Computer from the Apple menu (press, drag, release), then
    a screenshot; returns the image and the window's content origin"""
    ptr_home()
    ptr_to(18, 10); press(); ptr_to(70, 29); release(); time.sleep(4)
    img = screen(name)
    # (wm.c: centred, MENUBAR_H + TITLE_H + 40 from the top)
    return img, ((SW - ABOUT_W) // 2, 20 + 20 + 40)

def blue_rows(img, x0, y0):
    """the About window's bars that have a fill: (top, bottom) of each run
    of rows with the bar colour near the bars' left end"""
    w, h, px = img
    hit = []
    for y in range(y0 + 86, y0 + ABOUT_H - 8):
        for x in range(x0 + 158, x0 + 176):
            i = (y * w + x) * 3
            if px[i + 2] > 150 and px[i] < 150 and px[i + 1] < 150:
                hit.append(y - y0); break
    runs = []
    for y in hit:
        if runs and y == runs[-1][1] + 1: runs[-1][1] = y
        else: runs.append([y, y])
    return [tuple(r) for r in runs]

def mac_mem():
    return sh("for p in $(ps -o pid,comm | awk '$2 == \"macbox\" { print $1 }'); do "
              "printf '%s ' $p; tr '\\0' ' ' < /proc/$p/cmdline | grep -o -- '--ramsize [0-9]*' | tr '\\n' ' '; "
              "grep -E '^(VmRSS|VmSwap)' /proc/$p/status | tr -s ' \\t\\n' ' '; echo; done; "
              "cat /run/macbox/macbox.pid 2>/dev/null")

rc = 1
try:
    t0 = time.time()
    ok = wait_for(lambda: "rcS: done" in log_text() or qemu.poll() is not None, 600, 2)
    ok = ok and qemu.poll() is None
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    if not ok: raise SystemExit
    serial().sendall(b"\n"); time.sleep(2)
    ok = wait_for(lambda: "running, socket" in desk_log(), 300, 3)
    step("desk runs", ok)
    W = mac_windows()
    early = "Bluebox" not in W
    img, (ax, ay) = about("01-about-early")
    note("== macbox before the Bluebox window: " + mac_mem())
    note("Bluebox window already open" if not early else "Bluebox not connected yet: its row should say Starting")
    step("About opens (early): the Desktop row has a bar", bool(blue_rows(img, ax, ay)), str(blue_rows(img, ax, ay)))

    ok = wait_for(lambda: "Bluebox" in mac_windows(), 600, 5)
    step("the Bluebox opens a window", ok, str(mac_windows().get("Bluebox")))
    time.sleep(60)	# let Mac OS boot on (its RAM fills)
    img, (ax, ay) = about("02-about-bluebox")
    mem = mac_mem()
    note("== macbox with the Bluebox window: " + mem)
    rows = blue_rows(img, ax, ay)
    # Desktop's bar, then the Bluebox's 16 pixels lower
    step("About shows a bar for the Desktop and one for the Bluebox", len(rows) >= 2, str(rows))
    # the Bluebox crashes (its Mac process killed): macbox-supervise starts
    # it again, and until it connects About lists it as starting. On QEMU
    # that takes a second or two, so as soon as the new Mac process exists
    # (macbox under macbox-init under the outer macbox, which by then has
    # renamed itself macbox-ns, as during a real 68030 boot) the three are
    # stopped, About is shown, and they go on.
    pids = sh("ps -o pid,comm | awk '$2 == \"macbox\" { print $1 }'").split()
    note("== killing the Bluebox's Mac process " + (pids[-1] if pids else "?"))
    out = sh("OLD=$(cat /run/macbox/macbox.pid); kill -KILL " + (pids[-1] if pids else "0") + "; "
             "while P=$(cat /run/macbox/macbox.pid 2>/dev/null); [ -z \"$P\" ] || [ \"$P\" = \"$OLD\" ]; do :; done; "
             # (shell builtins only: a forked cat or awk per try is
             # slower than the Mac's connecting, and takes pids)
             "M=; while [ -z \"$M\" ]; do q=$((P + 1)); while [ $q -le $((P + 32)) ]; do "
             "c=; read -r c 2>/dev/null < /proc/$q/comm; "
             "if [ \"$c\" = macbox ]; then read -r a b s I r 2>/dev/null < /proc/$q/stat; "
             "c=; read -r c 2>/dev/null < /proc/$I/comm; [ \"$c\" = macbox-init ] && M=$q && break; fi; "
             "q=$((q + 1)); done; done; "
             "kill -STOP $M $I $P; echo stopped $P $I $M; echo $M $I $P > /tmp/about-stopped; "
             "printf 'outer: '; tr '\\0' ' ' < /proc/$P/cmdline; echo", 120)
    note("== " + out.strip())
    step("the outer macbox has renamed itself macbox-ns", "outer: macbox-ns" in out, out.strip().splitlines()[-1] if out.strip() else "")
    time.sleep(5)
    img, (ax, ay) = about("03-about-bluebox-starting")
    note("== macbox while stopped: " + mac_mem().replace("\n", " | "))
    rows = blue_rows(img, ax, ay)
    step("About lists the Bluebox while it starts (Desktop, Bluebox, Finder bars)", len(rows) >= 3, str(rows))
    # its gray note ("Starting: Mac OS with N MB RAM") under the second row
    gray = sum(1 for y in range(ay + 120, ay + 131) for x in range(ax + 24, ax + 300)
               if 60 < sum(img[2][(y * img[0] + x) * 3:(y * img[0] + x) * 3 + 3]) < 600)
    step("the Bluebox row has its note under it", gray > 50, f"{gray} gray pixels")
    m = re.search(r"stopped \d+ \d+ (\d+)", out)
    step("the Mac had not connected when About was shown (its row is the starting one)",
         m and f"(pid {m.group(1)}) connected" not in desk_log(), m.group(1) if m else "")
    sh("kill -CONT $(cat /tmp/about-stopped)")
    ok = wait_for(lambda: len(re.findall(r'Mac window \d+ "Bluebox"', desk_log())) >= 2, 600, 5)
    step("the Bluebox comes back after the crash", ok)
    time.sleep(30)
    img, (ax, ay) = about("04-about-bluebox-back")
    note("== macbox after the restart: " + mac_mem())
    note(sh("tail -n 30 /run/desk/desk.log"))
    rc = 0 if all(ok for _, ok in results) else 1
finally:
    note(f"== {sum(ok for _, ok in results)}/{len(results)} passed")
    try: monitor("quit")
    except Exception: pass
    try: qemu.wait(10)
    except subprocess.TimeoutExpired: qemu.kill()
sys.exit(rc)
