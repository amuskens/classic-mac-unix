#!/usr/bin/env python3
"""App Macs in windows of the native desktop, in QEMU (docs/app-macs.md).

  tools/appmacs/run-desktop-test.sh [OUTDIR]   (makes the disks, then runs this)
  python3 tools/appmacs/desktop-test.py [--out out/appmacs-desktop]

Boots `desktop macbox showmac rootshell` on a q800: the console Mac in a window
(sda, a qcow2 overlay of images/system753.dsk) and the app base disk on sdb
(an overlay of out/appbase.dsk: System 7.5.3 with SimpleText in the System
Folder). The desktop runs for user mac. Checks:

  1. macbox-app --list includes the SimpleText profile
  2. desk-app starts SimpleText in a Mac of its own, in a desktop window,
     as user mac (desk-app, doas, macbox-app): first launch = cold boot in a
     window, snapshot with its layer, then a clone in a new window
  3. Command-Q quits SimpleText: the Mac ends (exit 80) and its window
     closes; no error note
  4. second launch: a clone of the window snapshot (no cold
     boot), timed from the launcher request to SimpleText running
     (a guest loop polling macbox-app's log every 0.1 s)
  5. drag a document, use File > New from the global menu, close the new
     document, then quit without exposing the guest shutdown screen
  6. crash isolation: two app Macs in windows (one from desk-app, one
     started as root for mac with MACBOX_USR2_OPCODE, the crash injection
     of docs/crash-handling.md); SIGUSR2 to the second makes its next
     A-line trap an illegal instruction (a bomb). Only that launch ends,
     macbox-app reports its status, its window goes; the other app Mac and
     the console Mac keep running (same pids, screenshots). Then SIGABRT to
     a clone launched by desk-app (macbox itself dies): macbox-app reports
     status 4, desk-app shows it in a note window
  7. a snapshot taken on another kind of screen is refused (prefs binding:
     display), and macbox-app takes a new one
  8. desk-app's error note: an application without a profile is refused;
     the note window shows macbox-app's message, desk-app ends with it
  9. the base disk was never written (qemu-img compare)

Screenshots and report.txt go to --out.
"""
import argparse, os, sys, re, socket, subprocess, threading, time
# mac gets the test password in a copy of the initramfs: the desktop's
# first-password step is tools/accounts/first-password-test.py's subject
# (docs/accounts.md, "Tests")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import initrd_with_password  # noqa: E402

from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/appmacs-desktop")
ap.add_argument("--disk", default=system_disk("system", "images/system753.dsk"))
ap.add_argument("--base", default=system_disk("minimal", "out/appbase.dsk"))
ap.add_argument("--ram", type=int, default=512)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--geometry", default="1152x870x8")
ap.add_argument("--opcode", default="4afc", help="MACBOX_USR2_OPCODE for the crash (4afc: ILLEGAL)")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
SW, SH = (int(v) for v in a.geometry.split("x")[:2])
# (Unix socket paths must stay under 104 bytes: not in OUT)
MON, SER = f"/tmp/amd-mon-{os.getpid()}.sock", f"/tmp/amd-ser-{os.getpid()}.sock"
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

drives = []
ovls = []
for i, d in enumerate([a.disk, a.base]):
    ovl = f"{OUT}/disk{i}-overlay.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(d), ovl], check=True)
    ovls.append(ovl)
    drives += ["-drive", f"file={ovl},format=qcow2,if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
append = "console=tty0 console=ttyS0 desktop macbox showmac rootshell"
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-initrd", initrd_with_password(a.initrd, OUT),
     "-append", append, "-display", "none", "-g", a.geometry,
     "-chardev", f"socket,id=s0,path={SER},server=on,wait=off,logfile={OUT}/serial.log",
     "-serial", "chardev:s0", "-monitor", f"unix:{MON},server,nowait", "-nic", "user,model=dp83932"] + drives,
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

def white(img, x0, x1, y0, y1):
    w, h, px = img
    n = t = 0
    for y in range(max(y0, 0), min(y1, h), 2):
        for x in range(max(x0, 0), min(x1, w), 2):
            i = (y * w + x) * 3
            t += 1
            if px[i] > 240 and px[i + 1] > 240 and px[i + 2] > 240: n += 1
    return n / t if t else 0

def finder_in(img, x0, y0, w):
    """The Finder's menu bar at the top of a Mac screen whose top-left is x0,y0"""
    return dark(img, x0 + 30, x0 + w - 30, y0 + 1, y0 + 2) < 40 and 40 < dark(img, x0 + 205, x0 + 260, y0 + 3, y0 + 16) < 400

def simpletext_in(img, win):
    """An integrated SimpleText window with the guest menus at y=0."""
    _, x0, y0, w, h, _ = win
    return (x0 == y0 == 0 and dark(img, 110, 285, 3, 16) > 80 and
            white(img, 20, 550, 68, 360) > 0.97)

def wait_for(pred, timeout, every=5):
    end = time.time() + timeout
    while time.time() < end:
        r = pred()
        if r: return r
        time.sleep(every)
    return None

# ---------------------------------------------------------------- pointer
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
    """{id: (title, x0, y0, w, h, closebox)} from desk's log, for windows still open.
    A window goes with its client ("client NAME (pid P) gone"; desk runs
    verbose): matched by pid, as several windows can have the same title."""
    log = desk_log()
    wins, by_pid = {}, {}
    for m in re.finditer(r'client .*? \(pid (\d+)\): Mac window (\d+) "(.*?)" (\d+)x(\d+) at (\d+),(\d+)(, close box)?'
                         r'|client .*? \(pid (\d+)\) gone', log):
        if m.group(2):
            k = int(m.group(2))
            wins[k] = (m.group(3), int(m.group(6)), int(m.group(7)), int(m.group(4)), int(m.group(5)), bool(m.group(8)))
            by_pid[m.group(1)] = k
        else:
            k = by_pid.pop(m.group(9), None)
            if k is not None: wins.pop(k, None)
    return wins

def titled(t):
    """the windows of app T: titled T, or "T N" for its launch N > 1"""
    return [w for i, w in sorted(mac_windows().items()) if w[0] == t or re.fullmatch(re.escape(t) + r" [2-9]", w[0])]

def launch_simpletext():
    """Run Finder's launcher as the desktop user. Time it on the guest clock."""
    stamp = sh("cut -d' ' -f1 /proc/uptime; "
               "su mac -c 'exec desk-app SimpleText' >/tmp/simpletext-launch 2>&1 & true")
    return float(stamp.strip())

APP = "/usr/sbin/macbox-app"
TOP = "/var/lib/macbox/apps/mac"
LOG1 = "/var/log/macbox-app-mac-SimpleText-1.log"
LOG2 = "/var/log/macbox-app-mac-SimpleText-2.log"

def wait_log(log, pattern, timeout, every=3, count=1):
    end = time.time() + timeout
    while time.time() < end:
        n = sh(f"grep -c -E '{pattern}' {log} 2>/dev/null").strip()
        if n.isdigit() and int(n) >= count:
            return True
        time.sleep(every)
    return False

def desk_time(pattern):
    """desk's timestamp (CLOCK_MONOTONIC, as /proc/uptime) of its last log line matching pattern"""
    out = sh(f"grep -E '{pattern}' /run/desk/desk.log | tail -1")
    m = re.match(r"desk\s+(\d+\.\d+):", out.strip())
    return float(m.group(1)) if m else None

def time_running(log, n):
    """Start a guest loop that writes the uptime at which LOG has N 'SimpleText running' lines"""
    sh(f"rm -f /tmp/t-run; (while [ \"$(cat {log} 2>/dev/null | grep -c 'startup application SimpleText running')\" -lt {n} ]; "
       f"do sleep 0.1; done; cut -d' ' -f1 /proc/uptime > /tmp/t-run) > /dev/null 2>&1 & true")

rc = 1
try:
    t0 = time.time()
    ok = wait_for(lambda: "rcS: done" in log_text(), 600, 2)
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    serial().sendall(b"\n"); time.sleep(2)
    uid = sh("id -u mac").strip()
    note("== setup:\n" + sh(
        # Exercise the optional multiple-launch mode in this isolation test.
        "touch /etc/macbox/allow-duplicates; "
        # the test's profile: SimpleText's, with the base on sdb
        "sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText; "
        "grep '^disk' /etc/macbox/apps/SimpleText /etc/macbox/prefs; ls -l /etc/macbox/apps /run/desk; "
        "grep -v '^#' /etc/doas.conf; id mac"))

    # ------------------------------------------------ the console Mac
    def console():
        return next((w for i, w in mac_windows().items() if w[0] == "Mac OS"), None)
    ok = wait_for(console, 300, 5)
    step("the console Mac opens a window", ok, str(console()))
    if not ok: raise SystemExit
    _, x0, y0, w, h, _ = console()
    ok = wait_for(lambda: finder_in(screen(), x0, y0, w), 900, 10)
    step("the console Mac reaches the Finder in its window", ok, f"{time.time() - t0:.0f} s after power on")
    if not ok: screen("fail-console"); raise SystemExit
    time.sleep(5)
    ptr_home()
    # move it out of the way: bottom right
    nx, ny = SW - w - 4, SH - h - 4
    ptr_to(x0 + 150, y0 - 10); press(); ptr_to(nx + 150, ny - 10); release(); time.sleep(2)
    CON = console()
    screen("01-console-mac")
    pid_console = sh("ps -o pid,args | grep '[/]usr/bin/macbox --config /etc/macbox/prefs' | awk '{ print $1; exit }'").strip() or "?"
    note(f"console Mac pid {pid_console}, window {CON}")

    # ------------------------------------------------ 1. profile discovery
    profiles = sh(f"su mac -c 'doas -n {APP} --list'")
    step("the launcher lists the SimpleText profile", "SimpleText: SimpleText" in profiles.splitlines())

    # ------------------------------------------------ 2. first launch
    # (each launch rewrites its log; remove it first, so that no wait below
    # reads the previous launch's lines)
    sh(f"rm -f {LOG1} {LOG2}")
    t_request = time.time()
    launch_simpletext()
    time.sleep(1)
    boot = screen("01-cold-start")
    step("the snapshot producer stays hidden and Finder remains visible",
         finder_in(boot, nx, ny, w) and "app SimpleText:" not in desk_log() and
         white(boot, 20, 390, 350, 600) < 0.7)

    ok = wait_log(LOG1, "snapshot taken|ended after", 600)
    t_snap = time.time() - t_request
    ok2 = wait_log(LOG1, "startup application SimpleText running", 300, count=2)
    t_up = time.time() - t_request
    out = sh(f"grep -E '^macbox-app|boot blocks|startup application|snapshot|layer|restore|clone of|desktop window|REFUS' {LOG1}; "
             f"ps -o user,pid,args | grep -E 'desk-app|macbox-app|/usr/bin/macbox' | grep -v grep; "
             f"grep -E 'desk-app|Mac window|closed' /run/desk/desk.log")
    note("== first launch:\n" + out)
    step("desk-app runs as mac and starts macbox-app through doas",
         "SimpleText for mac" in out
         and re.search(r"\n\s*mac\s+\d+\s+.*desk-app SimpleText", "\n" + out) is not None)
    step("first launch: cold boot in a desktop window, snapshot with its layer, origin exits",
         ok and "in a window of the desktop" in out and "snapshot taken" in out and "exiting after the snapshot" in out
         and re.search(r"desktop window \d+ \"SimpleText\"", out) is not None, f"{t_snap:.0f} s after launch request")
    step("first launch: the clone runs SimpleText in a new window", ok2 and "from the snapshot" in out
         and f"clone of a snapshot: instance app{uid}-SimpleText-1" in out, f"{t_up:.0f} s after launch request")
    W = titled("SimpleText")
    time.sleep(4)
    img = screen("02-first-launch")
    step("one SimpleText window, showing SimpleText (no Finder)", len(W) == 1 and simpletext_in(img, W[0]), str(W))
    ram, depth = sh(f"desk box-resolve {uid} p-SimpleText 0").split()
    desk_variant = f"SimpleText-desk-{depth}-ram{ram}"
    ls = sh(f"ls -ln {TOP}/snap/{desk_variant}")
    note(ls)
    step(f"the window snapshot is mac's, in snap/{desk_variant}", re.search(rf"-rw------- +1 {uid} .* SimpleText\.msnap\n", ls + "\n")
         is not None and "SimpleText.msnap.layer" in ls)

    # ------------------------------------------------ 3. Command-Q closes it
    monitor("sendkey meta_l-q")
    ok = wait_log(LOG1, "ended after", 120)
    time.sleep(3)
    out = sh(f"grep -E '^macbox-app|quit|exit 80' {LOG1} | tail -5; pidof desk-app; echo desk-app-end; "
             f"grep -E 'closed|started' /run/desk/desk.log | tail -4; ps -o args | grep '[d]esktext -t SimpleText'; echo ps-end")
    note("== Command-Q:\n" + out)
    step("Command-Q quits SimpleText; the Mac ends (exit 80)", ok and "SimpleText quit (or the Mac was shut down)" in out)
    step("its window closes, desk-app ends without an error note",
         not titled("SimpleText") and re.search(r"\ndesk-app-end", "\n" + out) is not None and "desktext -t SimpleText" not in out)
    screen("03-after-quit")

    # ------------------------------------------------ 4. second launch: a clone
    sh(f"rm -f {LOG1}")
    time_running(LOG1, 1)
    t_request = launch_simpletext()
    ok = wait_for(lambda: sh("cat /tmp/t-run 2>/dev/null").strip(), 120, 1)
    t_win = desk_time('Mac window .* "SimpleText"')
    t_run = float(ok) if ok else None
    out = sh(f"grep -E '^macbox-app|snapshot|restore|startup application|cold' {LOG1}")
    note("== second launch:\n" + out)
    detail = (f"launch request -> window {t_win - t_request:.2f} s, -> SimpleText running {t_run - t_request:.2f} s (guest uptime)"
              if t_win and t_run else f"times: {t_request} {t_win} {t_run}")
    m = re.search(r"restore: resumed ([\d.]+) s after start", out)
    if m: detail += f"; macbox: resumed {m.group(1)} s after its start"
    step("second launch is a clone of the window snapshot (no cold boot)",
         ok and "cold boot" not in out and "from the snapshot" in out and "resumed" in out, detail)
    time.sleep(3)
    W = titled("SimpleText")
    img = screen("04-second-launch")
    step("the clone's window shows SimpleText", len(W) == 1 and simpletext_in(img, W[0]), str(W))

    # Drag the actual document to the right, exposing the Linux desktop.
    ptr_to(200, 30); press(); time.sleep(0.5)
    ptr_to(620, 45); time.sleep(0.5); release(); time.sleep(2)
    img = screen("05-dragged")
    step("drag moves the document and exposes the desktop",
         white(img, 20, 390, 350, 600) < 0.7 and white(img, 455, 995, 90, 370) > 0.97)
    # The dropdown must be visible over the desktop outside the document.
    ptr_to(52, 9); press(); time.sleep(1)
    img = screen("05-global-file")
    step("the global File menu drops down over the Linux desktop",
         white(img, 36, 152, 22, 208) > 0.6 and dark(img, 36, 152, 22, 208) > 280)
    ptr_to(65, 28); time.sleep(0.5); release(); time.sleep(2)
    img = screen("05-two-documents")
    step("File > New opens a second document in the same Mac",
         white(img, 20, 390, 350, 600) > 0.97 and white(img, 680, 980, 90, 370) > 0.97)
    click(18, 30)
    time.sleep(2)
    img = screen("05-closed")
    step("the document close box leaves the first document open",
         white(img, 20, 390, 350, 600) < 0.7 and white(img, 455, 995, 90, 370) > 0.97)
    monitor("sendkey meta_l-q")
    ok = wait_log(LOG1, "ended after", 120)
    step("the app withdraws its windows before the Mac exits",
         ok and "app SimpleText: 0 surfaces closing" in desk_log() and not titled("SimpleText"))

    # ------------------------------------------------ 6. crash isolation
    sh(f"rm -f {LOG1} {LOG2}")
    launch_simpletext()
    okA = wait_log(LOG1, "startup application SimpleText running", 120, every=2)
    sh(f"(DOAS_USER=mac MACBOX_USR2_OPCODE={a.opcode} {APP} SimpleText --fg > /tmp/crash.out 2>&1 &)")
    okB = wait_log(LOG2, "startup application SimpleText running", 300, every=2)
    time.sleep(3)
    W = titled("SimpleText")
    pa = sh(f"cat /run/macbox/app{uid}-SimpleText-1.pid").strip()
    pb = sh(f"cat /run/macbox/app{uid}-SimpleText-2.pid").strip()
    note(f"== two app Macs: A pid {pa}, B pid {pb}, console {pid_console}; windows {W}")
    img = screen("06-two-app-macs")
    step("two app Macs in windows next to the console Mac", okA and okB and len(W) == 2 and pa and pb,
         " ".join(f"{w[0]}@{w[1]},{w[2]}" for w in W))
    sh(f"grep -E 'restore|resumed|personality' {LOG2}")
    sh(f"kill -USR2 {pb}")
    ok = wait_for(lambda: "ended after" in sh("cat /tmp/crash.out"), 300, 3)
    time.sleep(3)
    out = sh(f"cat /tmp/crash.out; grep -E 'taken as opcode|exception|SIGSEGV|bus error|unexpectedly|system error|exit|status|quit' {LOG2} | tail -15")
    note("== the crash (B):\n" + out)
    st = re.search(r"the Mac ended with status (\d+)", out)
    step("SIGUSR2 with MACBOX_USR2_OPCODE makes B's next trap a bomb", "taken as opcode" in out)
    # (Mac OS ends the application after the bomb; an app Mac shuts down when
    # its application quits, so macbox-app reports this as a quit)
    step("B's launch ends and macbox-app reports how", ok and (st is not None or "quit (or the Mac" in out),
         st.group(0) if st else out.strip().splitlines()[-1] if out.strip() else "")
    time.sleep(2)
    W2 = titled("SimpleText")
    out = sh(f"for p in {pa} {pb} {pid_console}; do [ -d /proc/$p ] && echo alive $p; done; ls /run/macbox; "
             f"su -s /bin/sh -c 'doas -n {APP} --list' mac")
    note("== after the crash:\n" + out + f"\nwindows: {W2}")
    step("only B ended: A and the console Mac keep running (same pids)",
         f"alive {pa}" in out and f"alive {pid_console}" in out and f"alive {pb}" not in out
         and "running: SimpleText-1" in out and "running: SimpleText-2" not in out)
    step("B's window went, A's stays", len(W2) == 1 and W and W2[0][:3] == W[0][:3], str(W2))
    img = screen("07-after-crash")
    con = console()
    step("A still shows SimpleText and the console Mac its Finder",
         W2 and simpletext_in(img, W2[0]) and con and finder_in(img, nx, ny, w))
    # A still works: Command-Q (A is in front once B's window is gone? bring it forward)
    if W2:
        click(200, 120)
        monitor("sendkey meta_l-q")
        ok = wait_log(LOG1, "ended after", 120)
        step("A still answers: Command-Q ends it", ok and not titled("SimpleText"))

    # macbox itself dies (SIGABRT, status 4: the "macbox dies" row of
    # docs/crash-handling.md) in a desk-app launch: macbox-app reports
    # the status, desk-app shows it in a note, the console Mac keeps running
    time.sleep(3)
    sh(f"rm -f {LOG1}")
    launch_simpletext()
    ok = wait_log(LOG1, "startup application SimpleText running", 120, every=2)
    pc = sh(f"cat /run/macbox/app{uid}-SimpleText-1.pid").strip()
    sh(f"kill -ABRT {pc}")
    ok2 = wait_log(LOG1, "ended after", 120)
    okn = wait_for(lambda: re.search(r'client SimpleText: window \d+ "SimpleText" 420x140', desk_log()), 60, 2)
    time.sleep(2)
    img = screen("07b-abort-note")
    out = sh(f"grep -E '^macbox-app|SIGABRT' {LOG1}; [ -d /proc/{pid_console} ] && echo console-alive; "
             f"ps -o user,args | grep '[d]esktext -t SimpleText'")
    note(f"== SIGABRT to the clone (pid {pc}):\n" + out)
    st = re.search(r"the Mac ended with status (\d+)", out)
    step("macbox dies (SIGABRT): macbox-app reports status 4, desk-app shows it in a note",
         ok and ok2 and st is not None and st.group(1) == "4" and okn is not None
         and re.search(r"mac\s+.*desktext -t SimpleText", out) is not None, st.group(0) if st else "")
    step("after it the console Mac keeps running", "console-alive" in out and console() is not None)
    sh("pkill -f 'desktext -t SimpleText'")
    wait_for(lambda: "desk-app SimpleText" not in sh("ps -o args | grep '[d]esk-app SimpleText'"), 30, 2)

    # ------------------------------------------------ 7. a snapshot of another kind of screen
    # A headless snapshot put in place of the window one. Without the
    # display line in the prefs binding only the screen sizes would differ.
    # (A headless launch for mac while the desktop runs: as root for mac,
    # with the desktop's socket moved aside while macbox-app looks for it.)
    sh(f"rm -f {LOG1}; mv /run/desk/socket /run/desk/socket.x; DOAS_USER=mac {APP} SimpleText; "
       f"mv /run/desk/socket.x /run/desk/socket", 60)
    ok = wait_log(LOG1, "startup application SimpleText running", 600, count=2)
    sh(f"DOAS_USER=mac {APP} --stop SimpleText")
    wait_log(LOG1, "ended after", 60)
    # Move the disposable pair together. BusyBox cp expands the sparse disk
    # layer to 224 MB, which can fill the test guest's RAM filesystem.
    staged = sh(f"cd {TOP}/snap && mv -f SimpleText/SimpleText.msnap SimpleText/SimpleText.msnap.layer "
                f"{desk_variant}/ && echo staged")
    if staged.strip() != "staged":
        raise RuntimeError(f"could not stage the headless snapshot and layer: {staged}")
    sh(f"rm -f {LOG1}")
    launch_simpletext()
    ok = wait_log(LOG1, "startup application SimpleText running", 600, count=2)
    out = sh(f"grep -E '^macbox-app|prefs differ|display=|snapshot taken' {LOG1}")
    note("== a headless snapshot in the window variant:\n" + out)
    step("a snapshot of another kind of screen is refused (display in the prefs binding) and taken again",
         ok and "display=headless" in out and "display=desktop window" in out and "cannot be used; removing it" in out
         and "snapshot taken" in out)
    W = titled("SimpleText")
    if W:
        monitor("sendkey meta_l-q")
        wait_log(LOG1, "ended after", 120)

    # ------------------------------------------------ 8. desk-app's error note
    # An application without a profile: macbox-app refuses it; desk-app (as
    # mac, as Finder runs it) shows macbox-app's message in a note window
    # titled with the name, from a pipe (no temporary file), and ends when
    # the note is closed.
    sh("su -s /bin/sh -c 'desk-app NoSuchApp > /dev/null 2>&1 &' mac")
    ok = wait_for(lambda: re.search(r'client NoSuchApp: window \d+ "NoSuchApp"', desk_log()), 60, 2)
    time.sleep(2)
    img = screen("08-error-note")
    out = sh("ps -o user,args | grep -E '[d]esk-app NoSuchApp|[d]esktext -t NoSuchApp'; ls /tmp | grep -c desk-app")
    note("== desk-app's error note:\n" + out)
    step("desk-app shows macbox-app's refusal in a note window (as mac, no temporary file)",
         ok and re.search(r"mac\s+.*desktext -t NoSuchApp", out) is not None and out.strip().endswith("0"))
    sh("pkill -f 'desktext -t NoSuchApp'")
    ok = wait_for(lambda: "desk-app NoSuchApp" not in sh("ps -o args | grep '[d]esk-app NoSuchApp'"), 30, 2)
    step("desk-app ends when its note goes", ok)
    rc = 0
except SystemExit:
    pass
except Exception:
    import traceback
    note("test error:\n" + traceback.format_exc())
    step("the test ran to the end", False)
finally:
    try: note("== desk.log (tail):\n" + "\n".join(desk_log().splitlines()[-30:]))
    except Exception: pass
    try: monitor("quit")
    except Exception: pass
    try: qemu.wait(15)
    except Exception: qemu.kill()
    for p in (MON, SER):
        if os.path.exists(p): os.unlink(p)
    r = subprocess.run(["qemu-img", "compare", "-q", ovls[1], os.path.abspath(a.base)])
    step("the base disk was never written (qemu-img compare of its overlay)", r.returncode == 0)
    n_ok = sum(1 for _, ok in results if ok)
    note(f"\n{n_ok}/{len(results)} passed")
    raise SystemExit(0 if results and all(ok for _, ok in results) else 1)
