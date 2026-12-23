#!/usr/bin/env python3
"""Several Macs as windows of the native desktop, in QEMU (docs/desktop.md).

  python3 tools/desktop/qemu-test.py [--out out/desktop-windows]

Boots `desktop macbox showmac rootshell` on a q800 with three SCSI disks (qcow2
overlays of images/system753.dsk): the console Mac on sda (macbox-start, a
window without a close box), and two extra Macs "second" (sdb) and "third"
(sdc, an instance file made from "second") started with macbox-run as user
mac. Checks, from the root serial console and screenshots:

  1. three Mac windows, each reaching its Finder; titles "Mac OS", "second",
     "third"; the extra ones with a close box, the console Mac without
  2. the window menu (right end of the desk menu bar) lists the windows and
     brings the chosen one to the front
  3. keys and clicks reach only the front Mac (desk's per-window event
     counters, `deskstat -u`); a click in a background Mac only brings it
     forward
  4. the desk's Shut Down is refused while Macs run, naming them all
  5. the close box of "third": Mac OS shuts down cleanly (its log: the
     Finder's Shut Down event, exit 80), its window goes, the others keep
     running, its disk is clean afterwards (hfsclean -n)
  6. memory and CPU with three Macs and after the Shut Down (deskstat, 30 s
     of idle CPU)

Screenshots and report.txt go to --out.
"""
import argparse, os, sys, re, socket, subprocess, threading, time
# mac gets the test password in a copy of the initramfs: the desktop's
# first-password step is tools/accounts/first-password-test.py's subject
# (docs/accounts.md, "Tests")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import initrd_with_password  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/desktop-windows")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--ram", type=int, default=512)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--geometry", default="1152x870x8")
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

drives = []
for i in range(3):
    ovl = f"{OUT}/disk{i}-overlay.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
    drives += ["-drive", f"file={ovl},format=qcow2,if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
append = f"console=tty0 console=ttyS0 desktop macbox showmac rootshell {a.append}".strip()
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
    """{title: (id, x0, y0, w, h, closebox)} from desk's log, for windows still open"""
    log = desk_log()
    wins = {}
    for m in re.finditer(r'Mac window (\d+) "(.*?)" (\d+)x(\d+) at (\d+),(\d+)(, close box)?', log):
        wins[m.group(2)] = (int(m.group(1)), int(m.group(5)), int(m.group(6)), int(m.group(3)), int(m.group(4)), bool(m.group(7)))
    for m in re.finditer(r'window "(.*?)" closed', log):
        wins.pop(m.group(1), None)
    return wins

def stats():
    """deskstat -u: {title: dict(front, keys, buttons, moves)}"""
    out = sh("deskstat -u", 60)
    st = {}
    for m in re.finditer(r'window (\d+) "(.*?)" at (\d+),(\d+) (\d+)x(\d+)( front)?.*?keys (\d+) buttons (\d+) moves (\d+)', out):
        st[m.group(2)] = dict(front=bool(m.group(7)), keys=int(m.group(8)), buttons=int(m.group(9)), moves=int(m.group(10)))
    return st, out

def front_title():
    st, _ = stats()
    return next((t for t, v in st.items() if v["front"]), None)

MACBOX_PIDS = "ps -o pid,comm | awk '$2 == \"macbox\" { print $1 }'"

def measure(label):
    """idle CPU of each macbox and desk over 30 s, deskstat, free"""
    pl = sh(MACBOX_PIDS).split()
    dpid = sh("ps -o pid,comm | awk '$2 == \"desk\" { print $1; exit }'").strip()
    ticks = sh(f'for p in {" ".join(pl)} {dpid}; do awk "{{print \\$14+\\$15}}" /proc/$p/stat; done; sleep 30; '
               f'for p in {" ".join(pl)} {dpid}; do awk "{{print \\$14+\\$15}}" /proc/$p/stat; done', 150).split()
    n = len(pl) + 1
    try: dt = [int(ticks[n + i]) - int(ticks[i]) for i in range(n)]
    except Exception: dt = None
    note(f"== {label}: idle CPU over 30 s (ticks of 1/100 s): macbox {pl} -> {dt[:-1] if dt else '?'}, desk {dpid} -> {dt[-1] if dt else '?'}")
    note(sh("deskstat -u", 60))
    note(sh("free"))
    step(f"memory/CPU figures, {label}", dt is not None)

rc = 1
try:
    t0 = time.time()
    ok = wait_for(lambda: "rcS: done" in log_text(), 600, 2)
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    serial().sendall(b"\n"); time.sleep(2)

    # ------------------------------------------------ the console Mac
    ok = wait_for(lambda: "Mac OS" in mac_windows(), 300, 5)
    step("the console Mac opens a window (no close box)", ok and not mac_windows()["Mac OS"][5],
         str(mac_windows().get("Mac OS")))
    W = mac_windows()
    if "Mac OS" not in W: raise SystemExit
    _, x0, y0, w, h, _ = W["Mac OS"]
    ok = wait_for(lambda: finder_in(screen(), x0, y0, w), 900, 10)
    step("the console Mac reaches the Finder in its window", ok, f"{time.time() - t0:.0f} s after power on")
    if not ok: screen("fail-console"); raise SystemExit
    time.sleep(5)
    ptr_home()
    # move it to the top-left corner (drag by the title bar), out of the way
    ptr_to(x0 + 150, y0 - 10); press(); ptr_to(2 + 150, 42 - 10); release(); time.sleep(2)
    screen("01-console-mac")

    # ------------------------------------------------ two extra Macs
    out = sh("sed -e 's/second/third/g' -e 's#/dev/sdb#/dev/sdc#' /etc/macbox/instances/second > /etc/macbox/instances/third && "
             "chmod 644 /etc/macbox/instances/third && "
             "su -s /bin/sh -c 'doas -n /usr/sbin/macbox-run second; doas -n /usr/sbin/macbox-run third' mac; "
             "sleep 5; macbox-run --list")
    note("== macbox-run:\n" + out)
    step("macbox-run starts second and third in desktop windows",
         out.count("in a desktop window") == 2 and "second: running" in out and "third: running" in out)
    ok = wait_for(lambda: {"second", "third"} <= set(mac_windows()), 120, 5)
    W = mac_windows()
    note(f"Mac windows: {W}")
    step("their windows are titled with the instance name and have a close box",
         ok and W["second"][5] and W["third"][5])
    if not ok: raise SystemExit
    # tile: second to the right of the console Mac, third below it
    targets = {"second": (SW - W["second"][3] - 4, 42), "third": (2 + 60, 42 + W["Mac OS"][4] + 26)}
    for t in ("third", "second"):	# (third is in front: move it first)
        _, x, y, ww, hh, _ = mac_windows()[t]
        tx, ty = targets[t]
        ptr_to(x + 100, y - 10); press(); ptr_to(tx + 100, ty - 10); release(); time.sleep(2)
    W = mac_windows() | {}
    # (desk logs moves only in its stats: take the positions from there)
    st, out = stats()
    for m in re.finditer(r'window (\d+) "(.*?)" at (\d+),(\d+) (\d+)x(\d+)', out):
        if m.group(2) in W:
            W[m.group(2)] = (int(m.group(1)), int(m.group(3)), int(m.group(4)), int(m.group(5)), int(m.group(6)), W[m.group(2)][5])
    note(f"after tiling: {W}")
    tb = time.time()
    def all_finders():
        img = screen()
        return all(finder_in(img, W[t][1], W[t][2], W[t][3]) for t in W)
    ok = wait_for(all_finders, 900, 15)
    step("three Mac windows, each at its Finder", ok, f"{time.time() - tb:.0f} s after macbox-run")
    screen("02-three-macs")
    pids = sh("for p in $(" + MACBOX_PIDS + "); do n=$(tr '\\0' '\\n' < /proc/$p/environ | sed -n 's/^MACBOX_RUN=//p'); echo ${n:-console}=$p; done")
    P = dict(l.split("=") for l in pids.split() if "=" in l)
    note(f"macbox pids: {P}")

    # ------------------------------------------------ the window menu
    def window_menu(title, shot=None):
        """choose TITLE from the window menu; return the order the menu listed"""
        wx = SW - 18
        ptr_to(wx, 10); press(); time.sleep(1.5)
        _, out = stats()	# (the menu lists the windows front to back, as the stats do)
        order = re.findall(r'window \d+ "(.*?)" at', out)
        if title in order:
            ptr_to(wx - 30, 19 + 1 + order.index(title) * 16 + 8); time.sleep(0.5)
            if shot: screen(shot)
        release(); time.sleep(2)
        return order
    order = window_menu("third", "03-window-menu-third")
    ft = front_title()
    note(f"window menu listed {order}; front now {ft!r}")
    ok1 = ft == "third" and order[:1] == ["second"] and {"Mac OS", "third", "Home", "Finder"} <= set(order)
    order = window_menu("second", "04-window-menu-second")
    ft = front_title()
    note(f"window menu listed {order}; front now {ft!r}")
    step("the window menu lists every window and brings the chosen one to the front (third, then second)",
         ok1 and ft == "second" and order[:2] == ["third", "second"])

    # ------------------------------------------------ input goes to the front Mac only
    s0, _ = stats()
    for k in ("a", "b", "c", "ret"): monitor(f"sendkey {k}", 0.2)
    _, xs, ys, ws, hs, _ = W["second"]
    ptr_to(xs + ws // 2, ys + hs // 2); time.sleep(0.5)
    click(xs + ws // 2, ys + hs // 2)
    time.sleep(1)
    s1, _ = stats()
    d = {t: {k: s1[t][k] - s0[t][k] for k in ("keys", "buttons", "moves")} for t in ("Mac OS", "second", "third") if t in s0 and t in s1}
    note(f"events sent while second was in front: {d}")
    step("keys, clicks and moves reach only the front Mac (second)",
         d.get("second", {}).get("keys", 0) >= 8 and d["second"]["buttons"] >= 2 and d["second"]["moves"] > 0 and
         all(d[t][k] == 0 for t in ("Mac OS", "third") for k in ("keys", "buttons", "moves")))
    # Apple menu of the front Mac: opens inside its window
    ptr_to(xs + 20, ys + 10); press(); time.sleep(2)
    img = screen("05-second-apple-menu")
    opened = dark(img, xs + 12, xs + 200, ys + 20, ys + 200) > 400
    release(); time.sleep(1)
    step("the front Mac's Apple menu opens in its window", opened)
    # a click in a background Mac (the console Mac) only brings it forward
    s0, _ = stats()
    _, xc, yc, wc, hc, _ = W["Mac OS"]
    click(xc + 100, yc + 200)
    time.sleep(1)
    s1, _ = stats()
    ft = front_title()
    step("a click in a background Mac brings it forward without reaching it",
         ft == "Mac OS" and s1["Mac OS"]["buttons"] == s0["Mac OS"]["buttons"], f"front {ft!r}, buttons {s0['Mac OS']['buttons']}->{s1['Mac OS']['buttons']}")
    screen("06-console-in-front")

    measure("three Macs at the Finder, second in front")

    # ------------------------------------------------ desk's Shut Down refused
    img = screen()
    # the menu titles in the bar: runs of dark columns (the emblem, File,
    # Special, Applications; the window icon is left out)
    cols = [x for x in range(0, SW - 40) if dark(img, x, x + 1, 4, 16) > 0]
    runs = []
    for x in cols:
        if runs and x - runs[-1][1] <= 6: runs[-1][1] = x
        else: runs.append([x, x])
    note(f"menu bar title runs: {runs}")
    sx = (runs[2][0] + runs[2][1]) // 2
    ptr_to(sx, 10); press(); time.sleep(1)
    ptr_to(sx + 10, 19 + 1 + 3 * 16 + 8); time.sleep(0.5)
    screen("07-special-menu")
    release(); time.sleep(2)
    screen("08-shutdown-refused")
    lg = desk_log()
    m = re.findall(r"shut down refused: .*", lg)
    step("desk's Shut Down is refused while the three Macs run", m and "3 Macs" in m[-1] and "second" in m[-1] and "third" in m[-1],
         m[-1] if m else "")
    # close the note (its close box)
    st, out = stats()
    m = re.search(r'window \d+ "Macs Are Running" at (\d+),(\d+)', out)
    if m: click(int(m.group(1)) + 12, int(m.group(2)) - 11)
    st, _ = stats()
    step("the note closes with its close box", "Macs Are Running" not in st)

    # ------------------------------------------------ the close box shuts "third" down
    _, xt, yt, wt, ht, _ = W["third"]
    click(xt + 200, yt - 10)		# bring it forward (title bar)
    time.sleep(1)
    # an application open in it: the Calculator (Apple menu, 4th row:
    # About, a line, the Photoshop alias, Calculator)
    ptr_to(xt + 20, yt + 10); press(); time.sleep(1)
    ptr_to(xt + 40, yt + 20 + 3 * 16 + 8); time.sleep(1)
    screen("09-third-apple-menu")
    release(); time.sleep(5)
    screen("10-third-calculator")
    ft = front_title()
    note(f"front before the close box: {ft}")
    tc = time.time()
    click(xt + 12, yt - 11)
    screen("11-third-closing")
    def gone():
        return "third" not in mac_windows()
    ok = wait_for(gone, 300, 5)
    note(f"third's window went after {time.time() - tc:.0f} s")
    screen("12-third-gone")
    tl = sh("grep -E 'close box|the Mac (was shut down|restarted)|desktop window' /var/log/macbox-third.log")
    note("== third's log:\n" + tl)
    step("the close box asks Mac OS to shut down (the Finder's Shut Down event)",
         "close box: asking Mac OS to shut down" in tl and "Finder Shut Down event sent (result 0)" in tl)
    step("third shuts down cleanly (exit 80) and its window goes", ok and "the Mac was shut down; exit 80" in tl,
         f"{time.time() - tc:.0f} s")
    out = sh("macbox-run --list; for p in " + " ".join(P.values()) + "; do [ -d /proc/$p ] && echo alive $p; done; "
             "/usr/bin/hfsclean -n /dev/sdc; echo hfsclean=$?")
    note(out)
    step("the other two Macs keep running", f"alive {P.get('console')}" in out and f"alive {P.get('second')}" in out
         and "third: stopped" in out and f"alive {P.get('third')}" not in out)
    step("third's disk is clean after its Shut Down (hfsclean -n: nothing to fix)", "hfsclean=0" in out)
    st, _ = stats()
    step("the console Mac and second still have their windows", {"Mac OS", "second"} <= set(mac_windows()))

    measure("two Macs (console, second) after third's Shut Down")
    rc = 0 if all(ok for _, ok in results) else 1
except SystemExit:
    pass
finally:
    try: note("== desk.log (tail):\n" + "\n".join(desk_log().splitlines()[-40:]))
    except Exception: pass
    n_ok = sum(1 for _, ok in results if ok)
    note(f"RESULT: {n_ok}/{len(results)} passed")
    qemu.kill(); qemu.wait()
raise SystemExit(rc)
