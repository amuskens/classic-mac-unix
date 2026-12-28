#!/usr/bin/env python3
"""End-to-end test of Linux Terminal in QEMU (see docs/linux-terminal.md).

  python3 tools/terminal/qemu-test.py [--out out/term-test] [--disk out/term/sys-term.dsk]

Boots out/vmlinux + out/initramfs.cpio.gz to the Mac desktop with a disk
that has Linux Terminal in Apple Menu Items (scripts/install-mac-apps.sh
--copy), then drives the Mac through the QEMU monitor and checks the
results from the Linux serial console:

  1. Apple menu -> Linux Terminal (closed loop on screenshots: the pointer
     moves until the highlighted menu item is the right one; mouse
     acceleration and a loaded host make blind moves unreliable); macbox's
     question before the first shell (drawn by the sandbox's helper on the
     frame buffer, docs/sandbox.md) is answered with Return
  2. shell commands typed on the Mac keyboard; their output files are
     checked on the Linux side, screenshots show the window
  3. vi (insert, Esc, :wq) and top (q), Control-C, Command-period
  4. idle CPU of macbox with the terminal open
  5. Command-W hangs up and reaps the shell and its background job
  6. Command-N, Command-Q: every shell gone, the Finder in front again

--deny instead answers the question with Esc: no shell, and the next
attempt is refused without asking again (the Terminal stays off until the
Mac quits).

--recolour instead keeps setting the box's black (palette entry 255) to
white from a root shell while the question is up, as Mac code can through
the Palette Manager, and presses Return: the helper must notice and the
answer must be no (sandbox review 3).

Waits are polls with generous limits: under host load the boot to the
Finder takes 60-300 s. Prints PASS/FAIL per step; exit status 1 on failure.
"""
import argparse, os, re, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/term-test")
ap.add_argument("--disk", default="out/term/sys-term.dsk")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--deny", action="store_true", help="answer macbox's question with Esc")
ap.add_argument("--recolour", action="store_true",
                help="while the question is up, keep setting its black (palette entry 255) to white, "
                     "as a hostile Mac can (FBIOPUTCMAP), then press Return: the answer must be no")
ap.add_argument("--item", type=int, default=186,
                help="y of the Linux Terminal item in the open Apple menu (system753.dsk: 186)")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
MON, SER = f"{OUT}/mon.sock", f"{OUT}/ser.sock"
for p in (MON, SER):
    if os.path.exists(p): os.unlink(p)
results = []

def step(name, ok, detail=""):
    results.append((name, ok))
    print(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}", flush=True)

ovl = f"{OUT}/disk-overlay.qcow2"
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-initrd", a.initrd,
     # --recolour: a root shell on the serial console stands in for Mac code
     # setting the palette (only macbox, or root, may open /dev/fb0)
     "-append", "console=tty0 console=ttyS0 macbox" + (" rootshell" if a.recolour else ""), "-display", "none", "-g", "800x600x8",
     "-chardev", f"socket,id=s0,path={SER},server=on,wait=off,logfile={OUT}/serial.log",
     "-serial", "chardev:s0", "-monitor", f"unix:{MON},server,nowait", "-nic", "user,model=dp83932",
     "-drive", f"file={ovl},format=qcow2,if=none,id=macdisk", "-device", "scsi-hd,drive=macdisk,scsi-id=0"],
    stdin=subprocess.DEVNULL, stdout=open(f"{OUT}/qemu.out", "wb"), stderr=subprocess.STDOUT)

def monitor(cmd, wait=0.2):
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
        ser.setblocking(False)
    return ser

def log_text():
    try: return open(f"{OUT}/serial.log", "rb").read().decode(errors="replace")
    except OSError: return ""

def sh(cmd, timeout=60):
    """Run a shell command on the serial console; return its output."""
    tag = f"@@{time.time_ns() % 10**9}"
    start = len(log_text())
    serial().sendall(f"echo {tag}B; {cmd}; echo {tag}E\n".encode())
    end = time.time() + timeout
    while time.time() < end:
        t = log_text()[start:]
        m = re.search(re.escape(tag) + r"B\r?\n(.*?)" + re.escape(tag) + "E", t, re.S)
        if m: return m.group(1).replace("\r", "")
        time.sleep(0.5)
    return None

def screen(name=None):
    """Screendump; returns (width, height, bytes RGB). Saves NAME.png if given."""
    ppm = f"{OUT}/cur.ppm"
    monitor(f"screendump {ppm}", 0.5)
    for _ in range(20):
        if os.path.exists(ppm) and os.path.getsize(ppm) > 1000: break
        time.sleep(0.2)
    data = open(ppm, "rb").read()
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    w, h = int(m.group(1)), int(m.group(2))
    px = data[m.end():]
    if name:
        subprocess.run(["sips", "-s", "format", "png", ppm, "--out", f"{OUT}/{name}.png"], capture_output=True)
    os.unlink(ppm)
    return w, h, px

def dark(img, x0, x1, y0, y1):
    w, h, px = img
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            if px[i] + px[i + 1] + px[i + 2] < 200: n += 1
    return n

def finder_menus(img):
    """The Finder is frontmost: white menu bar with its "Special" title drawn
    (the black Linux console before macbox starts must not count)."""
    w = img[0]
    return dark(img, 0, w, 1, 2) < 40 and 40 < dark(img, 205, 260, 3, 16) < 400

def keys(text):
    names = {' ': 'spc', '\n': 'ret', '-': 'minus', '=': 'equal', '/': 'slash', '.': 'dot', ',': 'comma',
             ';': 'semicolon', "'": 'apostrophe', '[': 'bracket_left', ']': 'bracket_right', '\\': 'backslash'}
    shifted = {'|': 'backslash', '$': '4', '_': 'minus', ':': 'semicolon', '"': 'apostrophe', '>': 'dot',
               '<': 'comma', '!': '1', '&': '7', '*': '8', '(': '9', ')': '0', '+': 'equal', '?': 'slash', '#': '3'}
    for ch in text:
        if ch in shifted: k = "shift-" + shifted[ch]
        elif ch.isupper(): k = "shift-" + ch.lower()
        else: k = names.get(ch, ch)
        monitor(f"sendkey {k}", 0.05)
        time.sleep(0.1)

def wait_for(pred, timeout, every=5):
    end = time.time() + timeout
    while time.time() < end:
        r = pred()
        if r: return r
        time.sleep(every)
    return None

def idle_ticks():
    """CPU ticks (1/100 s) macbox used in 30 s, or None."""
    out = sh('P=$(macbox-pid); a=$(awk "{print \\$14+\\$15}" /proc/$P/stat); sleep 30; '
             'b=$(awk "{print \\$14+\\$15}" /proc/$P/stat); echo $((b-a))', 90)
    try: return int(out.strip().splitlines()[-1])
    except Exception: return None

def shell_line(cmd, settle=4):
    keys(cmd + "\n")
    time.sleep(settle)

rc = 1
try:
    # ------------------------------------------------------------ boot
    t0 = time.time()
    ok = wait_for(lambda: "rcS: done" in log_text(), 400, 2)
    step("Linux boots", bool(ok), f"{time.time() - t0:.0f} s")
    serial().sendall(b"\n")
    # the Finder is up when its "Special" menu title is drawn
    ok = wait_for(lambda: finder_menus(screen()), 900, 10)
    step("Finder desktop", bool(ok), f"{time.time() - t0:.0f} s after power on")
    if not ok: raise SystemExit
    time.sleep(10)
    screen("01-desktop")
    drv = sh("grep LinuxPTY /var/log/macbox.log")
    step(".LinuxPTY installed at boot", bool(drv and "installed" in drv), (drv or "").strip())
    base_ticks = idle_ticks()      # baseline: the Finder alone

    # ------------------------------------------------------------ Apple menu
    def open_terminal(shot="02-apple-menu"):
        for _ in range(4): monitor("mouse_move -300 -300", 0.3)     # pin the pointer top left
        time.sleep(3)
        monitor("mouse_move 25 6", 0.5)
        time.sleep(2)
        monitor("mouse_button 1")
        opened = wait_for(lambda: dark(screen(), 12, 200, 318, 324) > 150, 60, 3)  # the menu's bottom edge
        step("Apple menu opens", bool(opened))
        def highlighted_y(img):
            # the highlighted item is a run of >= 10 rows whose blank left
            # margin (between the menu's border at x=9 and the icons at x=24)
            # is inverted; text rows break runs in the text column, the margin
            # has none. The one-pixel bottom border is filtered by the length.
            rows = [y for y in range(24, 330) if dark(img, 11, 21, y, y + 1) == 10]
            runs, start = [], None
            for y in rows + [None]:
                if start is not None and (y is None or y != prev + 1):
                    runs.append((start, prev)); start = None
                if y is not None and start is None: start = y
                prev = y
            runs = [r for r in runs if r[1] - r[0] >= 9]
            return (runs[0][0] + runs[0][1]) / 2 if runs else None
        hy = None
        for _ in range(120):
            img = screen()
            hy = highlighted_y(img)
            if hy is not None and abs(hy - a.item) <= 5: break
            if hy is None: dy = 8
            else: dy = max(-12, min(12, int(a.item - hy)))
            monitor(f"mouse_move 0 {dy if dy else 1}", 0.2)
            time.sleep(1.5)
        screen(shot)
        step("Linux Terminal highlighted in the Apple menu", hy is not None and abs(hy - a.item) <= 5, f"bar at y={hy}")
        if not (hy is not None and abs(hy - a.item) <= 5): raise SystemExit
        monitor("mouse_button 0")

    def question(timeout=120):
        """macbox's question before the first shell: the log line and the box"""
        q = wait_for(lambda: (sh("grep 'asking on the screen' /var/log/macbox.log") or "").strip(), timeout, 3)
        time.sleep(2)
        img = screen("03a-question")
        w, h = img[0], img[1]
        # a white box with black text in the middle of the screen (the
        # desktop pattern there would be about half dark)
        ink = dark(img, w // 2 - 150, w // 2 + 150, h // 3 - 10, h // 3 + 40)
        return q, ink, ink / (300 * 50)
    open_terminal()
    q, ink, frac = question()
    step("macbox asks before the first shell (box drawn on the screen)", bool(q) and ink > 50 and frac < 0.3,
         f"{(q or '').strip()}; {ink} dark pixels ({frac:.0%}) in the box's top")
    if a.recolour:
        # sandbox review 3: Mac code sets the palette itself, so it could
        # blank the box's text and wait for a Return meant for something
        # else. Root stands in for the Mac here, fighting the helper for
        # entry 255 every 20 ms for 6 s; Return is pressed meanwhile.
        sh("(sbprobe cmap 255 0xffff 0xffff 0xffff 6 > /tmp/cmap.out 2>&1 &)")
        time.sleep(2)
        img = screen("03r-recoloured")
        ink = dark(img, img[0] // 2 - 150, img[0] // 2 + 150, img[1] // 3 - 10, img[1] // 3 + 40)
        monitor("sendkey ret")
        time.sleep(6)
        log = sh("grep -E 'Linux Terminal' /var/log/macbox.log; cat /tmp/cmap.out") or ""
        print("== the question while the Mac recolours it:\n" + log)
        sessions = (sh("grep -c 'session 0' /var/log/macbox.log") or "").strip()
        step("the helper sees the palette change and keeps its colours (text still dark)",
             "changed the screen colours" in log, f"{ink} dark pixels in the box's top during the fight (informational)")
        step("Return pressed during the change is no yes: denied, no shell",
             "denied by the user (the Mac changed the question's colours)" in log and sessions == "0", f"sessions {sessions}")
        rc = 0 if all(ok for _, ok in results) else 1
        raise SystemExit
    if a.deny:
        monitor("sendkey esc")
        den = wait_for(lambda: (sh("grep 'denied by the user' /var/log/macbox.log") or "").strip(), 60, 3)
        time.sleep(8)
        screen("03b-denied")
        sessions = (sh("grep -c 'session 0' /var/log/macbox.log") or "").strip()
        step("Esc denies: no shell", bool(den) and sessions == "0", f"{(den or '').strip()}; sessions {sessions}")
        # the window says "Press Return to try again": Return now goes to
        # the Mac (the helper let go of the keyboard)
        monitor("sendkey ret")
        off = wait_for(lambda: (sh("grep 'turned off for this Mac' /var/log/macbox.log") or "").strip(), 120, 5)
        time.sleep(5)
        screen("03c-retry")
        asked = (sh("grep -c 'asking on the screen' /var/log/macbox.log") or "").strip()
        sessions = (sh("grep -c 'session 0' /var/log/macbox.log") or "").strip()
        step("the next attempt is refused without a question", bool(off) and asked == "1" and sessions == "0",
             f"{(off or '').strip()[:100]}; questions asked {asked}, sessions {sessions}")
        print(sh("grep -E 'Linux Terminal|LinuxPTY' /var/log/macbox.log"))
        rc = 0 if all(ok for _, ok in results) else 1
        raise SystemExit
    monitor("sendkey ret")
    sess = wait_for(lambda: (sh("grep 'session 0' /var/log/macbox.log") or "").strip(), 180, 5)
    step("Linux Terminal opens a shell", bool(sess), sess or "")
    time.sleep(8)
    screen("03-terminal")

    # ------------------------------------------------------------ commands
    # (files go to the Mac's share, ~/Mac: a sandboxed Mac's shells
    # have a private /tmp, docs/sandbox.md)
    shell_line("uname -a > /home/mac/Mac/t-uname; echo $TERM > /home/mac/Mac/t-term; stty size > /home/mac/Mac/t-size")
    out = sh("cat /home/mac/Mac/t-uname /home/mac/Mac/t-term /home/mac/Mac/t-size")
    step("typed commands run in the shell", bool(out and "Linux" in out and "vt100" in out and "24 80" in out),
         (out or "").replace("\n", " | "))
    shell_line("ls -l --color=always / | head -12; cat /proc/cpuinfo | head -6", 6)
    screen("04-ls-cpuinfo")
    shell_line("seq 1 300 | tail -3; echo scrolled", 6)
    screen("05-scrolled")

    # ------------------------------------------------------------ vi
    shell_line("vi /home/mac/Mac/t-vi.txt", 6)
    keys("iHello from the Mac")
    monitor("sendkey esc"); time.sleep(1)
    keys(":wq\n"); time.sleep(4)
    out = sh("cat /home/mac/Mac/t-vi.txt")
    step("vi edits and saves a file", bool(out and "Hello from the Mac" in out), (out or "").strip())

    # ------------------------------------------------------------ top
    shell_line("top", 12)
    screen("06-top")
    running = sh("pidof top")
    keys("q"); time.sleep(4)
    gone = sh("pidof top || echo none")
    step("top runs and quits with q", bool(running and running.strip()) and bool(gone and "none" in gone))

    # ------------------------------------------------------------ interrupts
    shell_line("sleep 300", 3)
    monitor("sendkey ctrl-c"); time.sleep(3)
    shell_line("sleep 301", 3)
    monitor("sendkey meta_l-dot"); time.sleep(3)
    shell_line("echo status $? > /home/mac/Mac/t-int")
    out = sh("cat /home/mac/Mac/t-int; pidof sleep || echo nosleep")
    step("Control-C and Command-period interrupt", bool(out and "status 130" in out and "nosleep" in out),
         (out or "").replace("\n", " | "))
    screen("07-interrupts")

    # ------------------------------------------------------------ idle CPU
    time.sleep(10)
    ticks = idle_ticks()
    step("idle CPU with the terminal open", ticks is not None and ticks < 300,
         f"macbox {ticks} ticks in 30 s = {(ticks or 0) / 30:.1f}% of the CPU "
         f"(Finder alone before launch: {base_ticks} ticks = {(base_ticks or 0) / 30:.1f}%)")

    # ------------------------------------------------------------ close + reap
    shell_line("sleep 1000 &", 3)
    # shells are children of macbox, or of its helper macbox-pty when sandboxed
    CHILDREN = ("ps -o ppid,pid,comm | awk -v m=\" $(macbox-pid) $(pidof macbox-pty) \" "
                "'index(m, \" \" $1 \" \") && $3 != \"macbox-pty\"' | wc -l")
    before = sh(f"pidof sleep; {CHILDREN}")
    monitor("sendkey meta_l-w"); time.sleep(10)
    after = sh(f"pidof sleep || echo nosleep; {CHILDREN}; ps -o stat | grep -c Z")
    b, af = (before or "").split(), (after or "").split()
    step("Command-W hangs up the shell and its background job",
         len(b) == 2 and len(af) == 3 and af[0] == "nosleep" and af[1] == "0",
         f"before: sleep pid {b[:1]}, macbox children {b[1:]}; after: {af[:2]}")
    step("no zombie processes", len(af) == 3 and af[2] == "0", f"{af[2:]} zombies")

    # ------------------------------------------------------------ new window, quit
    monitor("sendkey meta_l-n"); time.sleep(10)
    n = sh("grep -c 'session' /var/log/macbox.log")
    screen("08-new-window")
    tq = time.time()
    monitor("sendkey meta_l-q")
    quit_ok = wait_for(lambda: finder_menus(screen()) and (sh(CHILDREN) or "").strip() == "0", 120, 3)
    tq = time.time() - tq
    left = sh(CHILDREN)
    img = screen("09-after-quit")
    step("Command-N opens a second shell; Command-Q quits and none is left",
         bool(n and int(n.strip()) >= 2) and left is not None and left.strip() == "0",
         f"sessions opened {(n or '').strip()}, macbox children after quit {(left or '').strip()}, {tq:.0f} s")
    step("Finder in front again", finder_menus(img))
    out = sh("tail -5 /var/log/macbox.log")
    print(out)
    rc = 0 if all(ok for _, ok in results) else 1
except SystemExit:
    pass
finally:
    try: monitor("quit")
    except OSError: pass
    try: qemu.wait(10)
    except subprocess.TimeoutExpired: qemu.kill()
    print(f"\n{sum(ok for _, ok in results)}/{len(results)} passed; screenshots and serial.log in {a.out}")
sys.exit(rc)
