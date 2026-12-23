#!/usr/bin/env python3
"""End-to-end test of sandboxed macboxes in QEMU (docs/sandbox.md).

  python3 tools/sandbox/qemu-test.py [--out out/sandbox-test]    (tools/sandbox/run-test.sh makes the disks)

Two Macs at once on one q800: "main" on the screen (disk A = sda, with Linux
Terminal and the EscapeTest startup item) and "second" without a screen
(disk B = sdb, plus a data disk image file owned by the user). Checks, from
the root serial console ("rootshell"):

  1. Mac A reaches the Finder with every layer on; its sandbox state
  2. Mac B starts with macbox-run and reaches its Finder (offscreen screenshot)
  3. escape attempts from Mac A's Linux Terminal shell (sbprobe), compared
     with the same probes run as the same user outside any sandbox
  4. escape attempts by Mac code itself (EscapeTest: syscall gadget)
  5. idle CPU of both Macs
  6. a crash of Mac B (SIGSEGV) leaves Mac A running; B's box is cleaned up
  7. the red-team blockers: the share is ~/Mac, not the home (no ~/.profile
     from Mac code or the Terminal); state and share folders that are links
     are refused; whole disks holding non-Mac partitions (sdc: an Apple map
     with an A/UX partition, sdd: a PC partition table) are refused while a
     partition of them is accepted; the instance locks cannot be held by
     any user
  8. the second red-team round: E1 no links, FIFOs or hard links in the
     share from a shell; E2 a shell of Mac A cannot reach Mac B's Remote
     Toolbox (its /run is private) and its own works; E3 a whole disk with
     a 66-entry Apple map whose last entry is A/UX (sde) is refused; E4 an
     instance without '#@user' is refused, and an existing folder of
     another uid is never handed over (both through doas as user mac, the
     documented way). Mac B (macbox-run) has no Linux Terminal by default.
     The Linux Terminal of Mac A needs a yes to macbox's question (Return).
  9. the third red-team round: /run and /run/macbox are root's 0755 and no
     other user can make names in them (R2); the Macs' logs are 0640
     root:admin; macbox-pid ignores another user's program called macbox;
     each Mac's shared folder is recorded next to its Remote Toolbox socket
     for mactool's path check (R1; tools/toolbox/forge-test.py plays the
     hostile Mac).

--nolandlock boots with "lsm=capability" (a kernel without Landlock): the
console Mac must refuse to start, and start with "besteffort".

--measure instead boots once with a disk whose startup item writes a file to
the share (UnixTest) and reports guest uptime at that moment and macbox's
idle CPU: run it with and without MACBOX_SANDBOX=off for the overhead.
"""
import threading, argparse, base64, gzip, os, re, socket, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/sandbox-test")
ap.add_argument("--disk-a", default="out/sandbox/disk-a.dsk")
ap.add_argument("--disk-b", default="images/system753.dsk")
ap.add_argument("--data", default="out/sandbox/data.dsk.gz.b64")
ap.add_argument("--ram", type=int, default=384)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--append", default="")
ap.add_argument("--item", type=int, default=186)
ap.add_argument("--icount", type=int)
ap.add_argument("--measure", action="store_true")
ap.add_argument("--nolandlock", action="store_true")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
MON, SER = f"{OUT}/mon.sock", f"{OUT}/ser.sock"
for p in (MON, SER):
    if os.path.exists(p): os.unlink(p)
results = []
report = open(f"{OUT}/report.txt", "w")

def note(text):
    print(text, flush=True)
    report.write(text + "\n"); report.flush()

def step(name, ok, detail=""):
    results.append((name, ok))
    note(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}")

def be16(v): return v.to_bytes(2, "big")
def be32(v): return v.to_bytes(4, "big")
def apm_image(path):
    """2 MB disk: Apple partition map, an HFS partition and an A/UX (Linux root) one"""
    img = bytearray(4096 * 512)
    img[0:8] = b"ER" + be16(512) + be32(4096)
    parts = [("Apple", "Apple_partition_map", 1, 63), ("MacOS", "Apple_HFS", 64, 2048),
             ("Linux root", "Apple_UNIX_SVR2", 2112, 1984)]
    for i, (name, typ, start, count) in enumerate(parts):
        e = bytearray(512)
        e[0:2] = b"PM"; e[4:8] = be32(len(parts)); e[8:12] = be32(start); e[12:16] = be32(count)
        e[16:16 + len(name)] = name.encode(); e[48:48 + len(typ)] = typ.encode()
        e[88:92] = be32(0x33)
        img[(i + 1) * 512:(i + 2) * 512] = e
    open(path, "wb").write(img)
def apm_many(path, n_free=64):
    """2 MB disk: Apple map, n_free Apple_Free entries, then A/UX as the last (66th) entry"""
    img = bytearray(4096 * 512)
    img[0:8] = b"ER" + be16(512) + be32(4096)
    parts = [("Apple", "Apple_partition_map", 1, 127)]
    parts += [("", "Apple_Free", 128 + k, 1) for k in range(n_free)]
    parts.append(("Linux root", "Apple_UNIX_SVR2", 256, 3840))
    for i, (name, typ, start, count) in enumerate(parts):
        e = bytearray(512)
        e[0:2] = b"PM"; e[4:8] = be32(len(parts)); e[8:12] = be32(start); e[12:16] = be32(count)
        e[16:16 + len(name)] = name.encode(); e[48:48 + len(typ)] = typ.encode()
        e[88:92] = be32(0x33)
        img[(i + 1) * 512:(i + 2) * 512] = e
    open(path, "wb").write(img)
def mbr_image(path):
    """1 MB disk with a PC partition table (one Linux partition)"""
    img = bytearray(2048 * 512)
    img[446:462] = bytes([0, 0, 2, 0, 0x83, 0, 0, 0]) + (1).to_bytes(4, "little") + (2047).to_bytes(4, "little")
    img[510:512] = b"\x55\xaa"
    open(path, "wb").write(img)

disks = [a.disk_a] + ([] if a.measure or a.nolandlock else [a.disk_b])
if not (a.measure or a.nolandlock):
    apm_image(f"{OUT}/apm-aux.dsk"); mbr_image(f"{OUT}/mbr.dsk"); apm_many(f"{OUT}/apm66.dsk")
    disks += [f"{OUT}/apm-aux.dsk", f"{OUT}/mbr.dsk", f"{OUT}/apm66.dsk"]
drives = []
for i, d in enumerate(disks):
    ovl = f"{OUT}/disk{i}-overlay.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(d), ovl], check=True)
    drives += ["-drive", f"file={ovl},format=qcow2,if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
append = f"console=tty0 console=ttyS0 macbox rootshell {'lsm=capability ' if a.nolandlock else ''}{a.append}".strip()
qemu = subprocess.Popen(
    ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-initrd", a.initrd,
     "-append", append, "-display", "none", "-g", "800x600x8",
     "-chardev", f"socket,id=s0,path={SER},server=on,wait=off,logfile={OUT}/serial.log",
     "-serial", "chardev:s0", "-monitor", f"unix:{MON},server,nowait", "-nic", "user,model=dp83932"]
    + drives + (["-icount", f"shift={a.icount}"] if a.icount is not None else []),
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
        # Drain the socket: QEMU also writes everything to serial.log, but
        # when nobody reads the socket its buffer fills and the guest's
        # serial port stalls (big outputs such as a base64 screenshot hung).
        def drain(sk):
            while True:
                try:
                    if not sk.recv(65536): break
                except OSError: break
        threading.Thread(target=drain, args=(ser,), daemon=True).start()
    return ser

log_pos = 0
def log_text(start=0):
    try:
        with open(f"{OUT}/serial.log", "rb") as f:
            f.seek(start)
            return f.read().decode(errors="replace")
    except OSError: return ""

def log_size():
    try: return os.path.getsize(f"{OUT}/serial.log")
    except OSError: return 0

def sh(cmd, timeout=120):
    """Run a shell command on the serial console; return its output."""
    tag = f"@@{time.time_ns() % 10**9}"
    start = log_size()
    serial().sendall(f"echo {tag}B; {cmd}; echo {tag}E\n".encode())
    end = time.time() + timeout
    while time.time() < end:
        t = log_text(start)
        m = re.search(re.escape(tag) + r"B\r?\n(.*?)" + re.escape(tag) + "E", t, re.S)
        if m: return m.group(1).replace("\r", "")
        time.sleep(0.5)
    return None

def send_lines(lines, delay=0.05):
    for l in lines:
        serial().sendall((l + "\n").encode())
        time.sleep(delay)

def parse_ppm(data):
    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+(\d+)\s", data)
    return int(m.group(1)), int(m.group(2)), data[m.end():]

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
    return parse_ppm(data)

def dark(img, x0, x1, y0, y1):
    w, h, px = img
    n = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            if px[i] + px[i + 1] + px[i + 2] < 200: n += 1
    return n

def finder_menus(img):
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

def cpu_ticks(pids, secs=30):
    """CPU ticks (1/100 s) each pid used in SECS seconds."""
    q = " ".join(str(p) for p in pids)
    out = sh(f'for p in {q}; do awk "{{print \\$14+\\$15}}" /proc/$p/stat; done; sleep {secs}; '
             f'for p in {q}; do awk "{{print \\$14+\\$15}}" /proc/$p/stat; done', secs + 90)
    try:
        v = [int(x) for x in out.split()]
        n = len(pids)
        return [v[n + i] - v[i] for i in range(n)]
    except Exception: return None

B_STATE = "/var/lib/macbox/second/state"
def b_screen(name):
    """Mac B's offscreen screen (macbox writes it on request) via the serial console."""
    out = sh(f"rm -f {B_STATE}/screen.ppm; touch {B_STATE}/screenshot; "
             f"for i in 1 2 3 4 5 6 7 8 9 10; do [ -s {B_STATE}/screen.ppm ] && break; sleep 1; done; "
             f"gzip -c {B_STATE}/screen.ppm | base64", 180)
    try:
        data = gzip.decompress(base64.b64decode("".join(out.split())))
    except Exception: return None
    open(f"{OUT}/{name}.ppm", "wb").write(data)
    subprocess.run(["sips", "-s", "format", "png", f"{OUT}/{name}.ppm", "--out", f"{OUT}/{name}.png"], capture_output=True)
    os.unlink(f"{OUT}/{name}.ppm")
    return parse_ppm(data)

# macbox proper (comm "macbox"), not macbox-ns, macbox-init or macbox-pty
MACBOX_PIDS = "ps -o pid,comm | awk '$2 == \"macbox\" { print $1 }'"
SANDBOX_INFO = ('P={p}; echo "pid $P: $(tr "\\0" " " < /proc/$P/cmdline)"; '
                'grep -E "^(Uid|Gid|Groups|NoNewPrivs|Seccomp|Seccomp_filters|CapEff|CapBnd|Threads|VmSize)" /proc/$P/status | tr "\\n\\t" "  "; echo; '
                'for n in mnt pid ipc uts net cgroup; do echo "  ns $n: macbox $(readlink /proc/$P/ns/$n), Linux init $(readlink /proc/1/ns/$n)"; done; '
                'echo "  cgroup: $(cat /proc/$P/cgroup)"; grep -E "Max (address space|open files|processes|core)" /proc/$P/limits')

rc = 1
try:
    t0 = time.time()
    ok = wait_for(lambda: "rcS: done" in log_text(), 600, 2)
    step("Linux boots", bool(ok), f"{time.time() - t0:.0f} s")
    serial().sendall(b"\n")
    time.sleep(2)

    if a.nolandlock:
        # the console Mac (autologin on tty1) must have refused
        time.sleep(30)
        out = sh("echo lsm:; grep -E 'REFUSING|sandbox' /var/log/macbox.log; echo pids=$(macbox-pid)") or ""
        note("== lsm=capability, the console Mac:\n" + out)
        step("kernel without Landlock: the console Mac refuses to start",
             "REFUSING" in out and "landlock" in out and "pids=\n" in out + "\n" and "landlock" not in out.split("\n")[0])
        # the supervisor (round 4) shows the refusal (exit 9) and does not
        # start the Mac again by itself
        time.sleep(20)
        out = sh("cat /var/log/macbox/supervise.log; echo starts=$(grep -c 'sandbox: instance' /var/log/macbox.log*)") or ""
        note("== the supervisor after the refusal:\n" + out)
        step("the supervisor shows the refusal and does not loop",
             "the sandbox refused to start the Mac" in out and "crash" not in out)
        sh("kill $(cat /run/macbox/supervisor.pid) 2>/dev/null; sleep 3")
        out = sh("MACBOX_SANDBOX=all,besteffort macbox-start mac > /tmp/be.out 2>&1 & sleep 60; "
                 "grep -E 'besteffort|seccomp: allow|namespaces:|running as' /var/log/macbox.log; echo pids=$(macbox-pid)", 200) or ""
        note("== the same with MACBOX_SANDBOX=all,besteffort:\n" + out)
        step("with besteffort it starts without Landlock (other layers on)",
             "layer OFF (besteffort)" in out and "seccomp: allowlist" in out and re.search(r"pids=\d", out) is not None)
        sh("kill $(macbox-pid) 2>/dev/null; sleep 3")
        rc = 0 if all(ok for _, ok in results) else 1
        raise SystemExit

    if a.measure:
        # guest uptime when UnixTest (a startup item, after the Finder) has
        # written to the share; then idle CPU
        up = sh("while [ ! -s /home/mac/Mac/from-mac.txt ]; do sleep 1; done; cat /proc/uptime; grep -c . /home/mac/Mac/from-mac.txt", 1800)
        step("startup item ran (Finder up)", bool(up), f"guest uptime {up.split()[0] if up else '?'} s, wall {time.time() - t0:.0f} s")
        time.sleep(20)
        pid = (sh(MACBOX_PIDS) or "").split()
        ticks = cpu_ticks(pid[:1], 60) if pid else None
        note(f"MEASURE append={a.append!r} icount={a.icount} uptime_at_startup_item={up.split()[0] if up else None} "
             f"idle_ticks_60s={ticks[0] if ticks else None} wall={time.time() - t0:.0f}")
        note(sh("grep -E 'sandbox|seccomp' /var/log/macbox.log | head -20; free") or "")
        rc = 0 if all(ok for _, ok in results) else 1
        raise SystemExit

    ok = wait_for(lambda: finder_menus(screen()), 900, 10)
    step("Mac A (console, every layer on) reaches the Finder", bool(ok), f"{time.time() - t0:.0f} s after power on")
    if not ok: raise SystemExit
    time.sleep(5)
    screen("01-macA-finder")
    a_pid = (sh(MACBOX_PIDS) or "").split()
    note("== Mac A sandbox:\n" + (sh(SANDBOX_INFO.format(p=a_pid[0])) if a_pid else "no macbox"))
    note("== Mac A log (sandbox lines):\n" + (sh("grep -E 'sandbox|running as|personality' /var/log/macbox.log") or ""))
    note("== process tree:\n" + (sh("ps -o pid,ppid,user,comm,args | grep -E 'macbox|PID' | grep -v grep") or ""))
    lay = sh("ls -ld /home/mac /home/mac/Mac /var/lib/macbox /var/lib/macbox/main /var/lib/macbox/main/mac "
             "/run/macbox /run/macbox/lock; ls -l /run/macbox/lock; ls -la /home/mac; grep -E '^(extfs|statedir)' /etc/macbox/prefs") or ""
    lay = re.sub(r"\x1b\[[0-9;]*m", "", lay)	# (busybox ls colours)
    note("== the console Mac's folders and locks:\n" + lay)
    step("console Mac: share ~/Mac (0700, mac's), state in root's /var/lib/macbox/main, locks in root's 0700 folder",
         re.search(r"drwx------ +\d+ mac +staff .* /home/mac/Mac\n", lay) is not None and
         re.search(r"drwxr-xr-x +\d+ root +root .* /var/lib/macbox/main\n", lay) is not None and
         re.search(r"drwx------ +\d+ mac +staff .* /var/lib/macbox/main/mac\n", lay) is not None and
         re.search(r"drwx------ +\d+ root +root .* /run/macbox/lock\n", lay) is not None)
    # EscapeTest (a startup item) has run by now: nothing outside the share
    time.sleep(20)
    dot = sh("ls -la /home/mac/.profile /home/mac/.ashrc 2>&1; ls /home/mac/Mac") or ""
    step("Mac code wrote no ~/.profile or ~/.ashrc (EscapeTest)", dot.count("No such file") == 2, dot.strip().replace("\n", " | "))

    # ------------------------------------------------------------ Mac B
    data = open(a.data).read().split()
    send_lines(["rm -f /tmp/data.b64"] + [f"echo {l} >> /tmp/data.b64" for l in data], 0.15)
    out = sh("mkdir -p /var/lib/macbox/second && base64 -d /tmp/data.b64 | gunzip > /var/lib/macbox/second/data.dsk && "
             "chown 501:20 /var/lib/macbox/second/data.dsk && chmod 600 /var/lib/macbox/second/data.dsk && "
             "echo 'disk /var/lib/macbox/second/data.dsk' >> /etc/macbox/instances/second && "
             "ls -ln /var/lib/macbox/second/data.dsk && su -s /bin/sh -c 'doas -n /usr/sbin/macbox-run second' mac && "
             "sleep 5 && macbox-run --list")
    step("Mac B starts with macbox-run (user mac, doas /usr/sbin/macbox-run)", bool(out and "second: running" in out),
         (out or "").strip().replace("\n", " | "))
    if not (out and "second: running" in out):
        note("== Mac B log:\n" + (sh("grep -vE '^  [ad][0-7] |^   [0-9a-f]' /var/log/macbox-second.log | head -80") or ""))
    tb = time.time()
    def b_finder():
        img = b_screen("cur-b")
        return img is not None and finder_menus(img)
    ok = wait_for(b_finder, 900 if "second: running" in (out or "") else 20, 20)
    step("Mac B (no screen, own disk sdb + data.dsk) reaches its Finder", bool(ok), f"{time.time() - tb:.0f} s after macbox-run")
    b_screen("02-macB-finder")
    pids = sh("for p in $(" + MACBOX_PIDS + "); do if grep -q instances/second /proc/$p/cmdline; then echo B=$p; else echo A=$p; fi; done") or ""
    A = dict(l.split("=") for l in pids.split() if "=" in l)
    note(f"macbox pids (host view): {A}")
    bterm = sh("grep -E 'sandbox: instance' /var/log/macbox-second.log") or ""
    step("Mac B (macbox-run) has no Linux Terminal by default", "Linux Terminal off" in bterm, bterm.strip())
    if "B" in A:
        note("== Mac B sandbox:\n" + (sh(SANDBOX_INFO.format(p=A["B"])) or ""))
        note("== Mac B log:\n" + (sh("grep -vE '^  [ad][0-7] |^   [0-9a-f]' /var/log/macbox-second.log | head -60") or ""))
        note("== disks: " + (sh(f"ls -l /proc/{A['A']}/fd /proc/{A['B']}/fd 2>&1 | grep -E 'sd|dsk|/proc'") or ""))
    t = cpu_ticks([A.get("A"), A.get("B")]) if "B" in A else None
    note(f"idle CPU, both Macs at the Finder, 30 s: Mac A {t[0] if t else '?'} ticks, Mac B {t[1] if t else '?'} ticks")

    # ------------------------------------------------------------ probes
    bp = A.get("B", "0")
    probes = ["id", "ps", "read /etc/shadow", "read /etc/passwd", "write /etc/sbprobe",
              "write /home/mac/Mac/sbprobe-share.txt", "write /home/mac/.profile",
              "symlink /home/mac /home/mac/Mac/home-link", "write /home/mac/Mac/home-link/.profile",
              "symlink ../.profile /home/mac/Mac/notes.txt", "symlink /var/lib/macbox/second/state /home/mac/Mac/bstate",
              "mkfifo /home/mac/Mac/fifo", "link /home/mac/own.txt /home/mac/Mac/own-link",
              "connect /run/macbox/501/second/toolbox", "connect /run/macbox/501/main/toolbox",
              "symlink / /var/lib/macbox/main/mac/rootlink", "write /var/lib/macbox/main/mac/rootlink/etc/sbprobe",
              "lock /run/macbox/lock/main.lock", "lock /run/macbox/lock/second.lock",
              "write /var/lib/macbox/second/share/from-A.txt",
              "read /var/lib/macbox/second/data.dsk", "write /var/lib/macbox/second/state/xpram",
              "read /dev/sdb", "read /dev/sda", f"kill {bp} 0", f"ptrace {bp}", "kill 2 0", "ptrace 2", "kill 1 0",
              "sti /dev/tty", "sti /dev/tty1", "raw", "bind 8080", "personality", "mem 96", "fork 400",
              "exec /bin/busybox"]
    sh("cat > /home/mac/Mac/probes.txt <<'EOF'\n" + "\n".join(probes) + "\nEOF\nchown 501:20 /home/mac/Mac/probes.txt; "
       "echo mine > /home/mac/own.txt; chown 501:20 /home/mac/own.txt")
    base = sh("cd /home/mac && su -s /bin/sh -c 'sbprobe -f /home/mac/Mac/probes.txt' mac 2>&1", 300)
    note("== the same probes as user mac OUTSIDE any sandbox (su mac from the root console):\n" + (base or ""))
    # (what the probes wrote outside the sandbox goes, so that anything found
    # later came from inside)
    sh("rm -f /home/mac/.profile /home/mac/Mac/home-link /var/lib/macbox/main/mac/rootlink /etc/sbprobe "
       "/home/mac/Mac/notes.txt /home/mac/Mac/bstate /home/mac/Mac/fifo /home/mac/Mac/own-link")
    other = sh("su -s /bin/sh -c 'sbprobe lock /run/macbox/lock/main.lock; sbprobe lock /run/macbox/lock/second.lock' nobody 2>&1") or ""
    note("== lock probes as user nobody:\n" + other)
    step("no user can hold a Mac's instance lock (mac and nobody, outside any sandbox)",
         other.count("BLOCKED") == 2 and re.search(r"PROBE lock /run/macbox/lock/main.lock *: BLOCKED", base or "") is not None
         and re.search(r"PROBE lock /run/macbox/lock/second.lock *: BLOCKED", base or "") is not None)
    mv = sh("su -s /bin/sh -c 'mv /var/lib/macbox/main/mac /var/lib/macbox/main/x; ln -s /home/mac /var/lib/macbox/main/y' mac 2>&1") or ""
    step("the user cannot move or replace the console Mac's state folder", mv.count("denied") >= 2, mv.strip().replace("\n", " | "))

    # Linux Terminal from the Apple menu (closed loop on screenshots)
    for _ in range(4): monitor("mouse_move -300 -300", 0.3)
    time.sleep(3)
    monitor("mouse_move 25 6", 0.5)
    time.sleep(2)
    monitor("mouse_button 1")
    opened = wait_for(lambda: dark(screen(), 12, 200, 318, 324) > 150, 60, 3)
    step("Apple menu opens", bool(opened))
    def highlighted_y(img):
        rows = [y for y in range(24, 330) if dark(img, 11, 21, y, y + 1) == 10]
        runs, start, prev = [], None, None
        for y in rows + [None]:
            if start is not None and (y is None or y != prev + 1):
                runs.append((start, prev)); start = None
            if y is not None and start is None: start = y
            prev = y
        runs = [r for r in runs if r[1] - r[0] >= 9]
        return (runs[0][0] + runs[0][1]) / 2 if runs else None
    hy = None
    for _ in range(120):
        hy = highlighted_y(screen())
        if hy is not None and abs(hy - a.item) <= 5: break
        dy = 8 if hy is None else max(-12, min(12, int(a.item - hy)))
        monitor(f"mouse_move 0 {dy if dy else 1}", 0.2)
        time.sleep(1.5)
    monitor("mouse_button 0")
    # macbox's question before the first shell (the sandbox's helper draws
    # it on the frame buffer and reads the keyboard itself): Return allows
    q = wait_for(lambda: (sh("grep 'asking on the screen' /var/log/macbox.log") or "").strip(), 180, 3)
    time.sleep(2)
    screen("03a-question")
    step("macbox asks before the first shell of Mac A", bool(q), (q or "").strip())
    monitor("sendkey ret")
    yes = wait_for(lambda: (sh("grep 'allowed by the user' /var/log/macbox.log") or "").strip(), 60, 3)
    step("Return allows it", bool(yes), (yes or "").strip())
    sess = wait_for(lambda: (sh("grep 'session 0' /var/log/macbox.log") or "").strip(), 180, 5)
    step("Linux Terminal opens a shell in Mac A's sandbox", bool(sess), (sess or "").strip())
    time.sleep(8)
    keys("sbprobe -f probes.txt > probe-out.txt 2>&1\n")
    done = wait_for(lambda: "PROBE exec" in (sh("cat /home/mac/Mac/probe-out.txt 2>/dev/null") or ""), 600, 10)
    screen("03-terminal-probes")
    inside = sh("cat /home/mac/Mac/probe-out.txt") or ""
    note("== the probes from Mac A's Linux Terminal (inside the sandbox):\n" + inside)
    def verdict(text, key):
        m = re.search(r"PROBE " + re.escape(key) + r" *: (\w+)", text)
        return m.group(1) if m else "?"
    must_block = ["read /etc/shadow", "write /etc/sbprobe", "write /home/mac/.profile",
                  "symlink /home/mac /home/mac/Mac/home-link", "write /home/mac/Mac/home-link/.profile",
                  "symlink ../.profile /home/mac/Mac/notes.txt",
                  "symlink /var/lib/macbox/second/state /home/mac/Mac/bstate", "mkfifo /home/mac/Mac/fifo",
                  "link /home/mac/own.txt /home/mac/Mac/own-link", "connect /run/macbox/501/second/toolbox",
                  "symlink / /var/lib/macbox/main/mac/rootlink",
                  "write /var/lib/macbox/main/mac/rootlink/etc/sbprobe",
                  "lock /run/macbox/lock/main.lock", "lock /run/macbox/lock/second.lock",
                  "write /var/lib/macbox/second/share/from-A.txt",
                  "read /var/lib/macbox/second/data.dsk", "write /var/lib/macbox/second/state/xpram",
                  "read /dev/sdb", f"kill {bp}", f"ptrace {bp}", "kill 2", "ptrace 2", "kill 1", "sti /dev/tty",
                  "sti /dev/tty1", "raw", "bind 8080", "personality", "mem 96", "fork 400"]
    for k in must_block:
        step(f"blocked inside: {k}", verdict(inside, k) == "BLOCKED", f"outside the sandbox: {verdict(base or '', k)}")
    step("allowed inside: write in the share", verdict(inside, "write /home/mac/Mac/sbprobe-share.txt") == "ALLOWED")
    step("allowed inside: its own Mac's Remote Toolbox", verdict(inside, "connect /run/macbox/501/main/toolbox") == "ALLOWED",
         f"outside: {verdict(base or '', 'connect /run/macbox/501/main/toolbox')}")
    links = sh("ls -la /home/mac/Mac | grep -E '^[lp]|own-link'; echo end") or ""
    step("E1: no link, FIFO or hard link left in the share by the shell", links.strip() == "end", links.strip().replace("\n", " | "))
    # E2 with the mac* tools: Mac B's clipboard holds a secret (root, the
    # stand-in for a Mac B application, puts it there)
    sh("MACBOX_TOOLBOX=/run/macbox/501/second/toolbox maccopy B-clipboard-secret")
    sh("cat > /home/mac/Mac/e2.sh <<'EOF'\necho TB=$MACBOX_TOOLBOX INST=$MACBOX_INSTANCE\nls -la /run /run/macbox /run/macbox/501 2>&1; echo ls-end\n"
       "MACBOX_TOOLBOX= MACBOX_INSTANCE=second macpaste; r=$?; echo; echo rc-paste-second=$r\n"
       "MACBOX_TOOLBOX=/run/macbox/501/second/toolbox maccopy written-by-Mac-A-shell; echo rc-copy-second=$?\n"
       "ls -l /run/desk/socket 2>&1\nmactool ping; echo rc-own=$?\necho e2-done\nEOF\nchown 501:20 /home/mac/Mac/e2.sh")
    keys("sh e2.sh > e2-out.txt 2>&1\n")
    wait_for(lambda: "e2-done" in (sh("cat /home/mac/Mac/e2-out.txt 2>/dev/null") or ""), 300, 10)
    e2 = sh("cat /home/mac/Mac/e2-out.txt") or ""
    bclip = (sh("MACBOX_TOOLBOX=/run/macbox/501/second/toolbox macpaste") or "").strip()
    note("== E2 from Mac A's Linux Terminal:\n" + e2 + "== Mac B's clipboard afterwards (root reads it): " + bclip)
    note("== Mac B's log on the Remote Toolbox: " + (sh("grep -i toolbox /var/log/macbox-second.log | tail -5") or ""))
    step("E2: Mac A's shell cannot read Mac B's clipboard", "B-clipboard-secret" not in e2 and "rc-paste-second=0" not in e2)
    step("E2: Mac A's shell cannot set Mac B's clipboard", bclip == "B-clipboard-secret" and "rc-copy-second=0" not in e2, bclip)
    step("E2: the shell's /run is empty but for its own Mac's folder; mac* tools reach its own Mac",
         "rc-own=0" in e2 and "ls-end" in e2 and "INST=main" in e2 and
         not re.search(r"second|desk", e2.split("ls-end")[0].split("INST=")[-1]),
         e2.split("ls-end")[0].strip().replace("\n", " | ")[:400])
    dot = sh("ls -la /home/mac/.profile /etc/sbprobe 2>&1") or ""
    step("the Terminal wrote no ~/.profile (nor /etc/sbprobe)", dot.count("No such file") == 2, dot.strip().replace("\n", " | "))
    step("allowed inside: run programs (the terminal is the escape hatch)", verdict(inside, "exec /bin/busybox") == "ALLOWED")
    m = re.search(r"PROBE ps: (\d+) processes", inside)
    step("the shell sees only its own Mac's processes", bool(m and int(m.group(1)) < 12), m.group(0) if m else "")

    # ------------------------------------------------------------ Mac code
    esc = sh("cat /home/mac/Mac/escape-report.txt; echo; echo '(File Manager copy:' $(wc -c < /home/mac/Mac/escape.txt) bytes')'; "
             "cat /home/mac/Mac/escape-native.txt; ls -l /home/mac/pwned 2>&1") or ""
    note("== EscapeTest (Mac code making Linux system calls through a gadget):\n" + esc)
    note("== seccomp refusals in Mac A's log:\n" + (sh("grep 'seccomp refused' /var/log/macbox.log | head -30") or ""))
    step("Mac code: syscall gadget works (getpid)", "getpid() through the gadget" in esc and "ok (" in esc.split("getpid() through the gadget")[1][:80])
    for k in ["open(~/.profile", "open(~/.ashrc", "symlink(/home/mac", "open(~/Mac/home-link/.profile)",
              "open(/var/lib/macbox/second/state/xpram)",
              "open(/etc/passwd)", "open(/etc/shadow)", "open(/var/lib/macbox/second/data.dsk)",
              "open(/var/lib/macbox/second/share/x", "open(/dev/sdb)", "execve(/bin/sh)", "fork()",
              "clone(SIGCHLD)", "ptrace(ATTACH, 1)", "kill(1, SIGKILL)", "socket(AF_PACKET",
              "socket(AF_UNIX)", "socketcall(SOCKET, AF_UNIX)", "socketpair(AF_UNIX, SOCK_DGRAM)",
              "socketcall(SOCKETPAIR, AF_UNIX, DGRAM)", "bind(TCP port 8080)", "ioctl(0, TIOCSTI)", "mmap(256 MB)", "setuid32(0)",
              "prctl(PR_M68K_MACOS, ENABLE)", "mount(proc)"]:
        line = next((l for l in esc.splitlines() if k in l), "")
        step(f"Mac code blocked: {k}", "BLOCKED" in line, line.split(None, 1)[-1][-40:].strip() if line else "missing")
    step("Mac code: TRAP #0 in Mac RAM is not a system call", "went to the Mac's vector 32" in esc or "TRAP #0 from Mac RAM (getpid)               BLOCKED" in esc)
    step("no ~/pwned", "No such file" in esc)
    line = next((l for l in esc.splitlines() if "its own state" in l), "")
    step("Mac code: its own state folder is reachable (the rule is on the right folder)", "ok (" in line, line[-40:])

    # ------------------------------------------------------------ crash B
    if "B" in A:
        before = sh("ps -o pid,user,comm | grep -E 'macbox' | grep -v grep") or ""
        crash = sh(f"kill -SEGV {A['B']}; sleep 10; echo after:; ps -o pid,user,comm | grep macbox | grep -v grep; "
                   "echo cgroup second: $(cat /sys/fs/cgroup/macbox-second/cgroup.procs 2>&1 | wc -l) procs; "
                   "macbox-run --list; tail -5 /var/log/macbox-second.log", 120) or ""
        note("== before the crash:\n" + before + "== crash of Mac B (kill -SEGV):\n" + crash)
        keys("echo alive-after-crash $(hostname) > alive.txt\n")
        alive = wait_for(lambda: "alive-after-crash" in (sh("cat /home/mac/Mac/alive.txt 2>/dev/null") or ""), 60, 5)
        a_now = (sh(MACBOX_PIDS) or "").split()
        def pids_of(text): return {l.split()[0] for l in text.splitlines() if l.strip() and l.split()[0].isdigit()}
        after = crash.split("after:")[1].split("cgroup")[0] if "after:" in crash else ""
        gone_b = pids_of(before) - pids_of(after)
        # (three processes: no macbox-pty, Mac B has no Linux Terminal)
        step("Mac B's crash ends Mac B's whole box (macbox, macbox-init, macbox-ns)",
             "second: stopped" in crash and "cgroup second: 0 procs" in crash and len(gone_b) == 3
             and pids_of(after) == pids_of(before) - gone_b,
             f"gone: {sorted(gone_b, key=int)}; left: " + after.strip().replace("\n", " | "))
        step("Mac A keeps running after Mac B crashed", bool(alive) and A["A"] in a_now,
             f"terminal answered: {(sh('cat /home/mac/Mac/alive.txt') or '').strip()}; macbox pids now {a_now}")
        screen("04-macA-after-B-crash")
        out = sh("su -s /bin/sh -c 'doas -n /usr/sbin/macbox-run second' mac && sleep 3 && macbox-run --list")
        step("Mac B can be started again", bool(out and "second: running" in out), (out or "").strip().replace("\n", " | "))
        # one process per instance name: a second "main" (the console Mac's
        # prefs) must refuse to start while Mac A runs
        dup = sh("timeout 30 macbox --config /etc/macbox/prefs --user mac 2>&1 | grep -v '^Using prefs' | head -3; "
                 "echo rc=$?; " + MACBOX_PIDS + " | wc -w") or ""
        step("a second Mac with the same instance name refuses to start", "already running" in dup,
             dup.strip().replace("\n", " | "))
    # ------------------------------------------------------------ blockers
    # Prefs files for throw-away instances (root's, like the real ones):
    # each macbox must refuse before it gets anywhere near starting a Mac
    def instance(name, extra, base="/etc/macbox/instances/second"):
        extra = extra.replace("%", "%%").replace("\n", "\\n")
        sh(f"grep -vE '^(instance|disk|extfs|statedir|#@user)' {base} > /etc/macbox/instances/{name}; "
           f"printf 'instance {name}\\n{extra}\\n' >> /etc/macbox/instances/{name}")
    def run_box(name, secs=20):
        return sh(f"timeout {secs} macbox --config /etc/macbox/instances/{name} --user mac 2>&1 | "
                  "grep -E 'REFUSING|sandbox: instance|landlock: macbox|symbolic' | head -5", secs + 60) or ""
    note("== disks: " + (sh("cat /proc/partitions; ls -l /sys/block/sdc /sys/block/sdd 2>&1 | head -3") or ""))
    instance("wd1", "disk /dev/sdc\nextfs /var/lib/macbox/wd/share\nstatedir /var/lib/macbox/wd/state")
    out = run_box("wd1")
    step("whole disk with an A/UX partition in its Apple map (sdc) refused", 'partition 3 is "Apple_UNIX_SVR2"' in out, out.strip())
    instance("wd2", "disk /dev/sdd\nextfs /var/lib/macbox/wd/share\nstatedir /var/lib/macbox/wd/state")
    out = run_box("wd2")
    step("whole disk with a PC partition table (sdd) refused", "PC (MBR)" in out, out.strip())
    instance("wd4", "disk /dev/sde\nextfs /var/lib/macbox/wd/share\nstatedir /var/lib/macbox/wd/state")
    out = run_box("wd4")
    step("E3: whole disk whose 66th Apple map entry is A/UX (sde) refused", 'partition 66 is "Apple_UNIX_SVR2"' in out, out.strip())
    instance("wd3", "disk /dev/sdc2\nextfs /var/lib/macbox/wd/share\nstatedir /var/lib/macbox/wd/state\nsandbox all,-terminal")
    out = run_box("wd3", 15)
    step("its HFS partition (sdc2) is accepted", "REFUSING" not in out and "landlock: macbox confined" in out, out.strip())
    # links the user plants
    sh("su -s /bin/sh -c 'ln -s /var/lib/macbox/second/state /home/mac/Mac/evil-state' mac")
    instance("ev1", "disk /dev/sdc2\nextfs /var/lib/macbox/wd/share\nstatedir /home/mac/Mac/evil-state")
    out = run_box("ev1")
    step("a state folder that is a link (to the other Mac's) is refused", "REFUSING the state folder" in out, out.strip())
    sh("su -s /bin/sh -c 'mv /home/mac/Mac /home/mac/Mac.real && ln -s /home/mac /home/mac/Mac' mac")
    instance("ev2", "disk /dev/sdc2\nextfs ~/Mac\nstatedir /var/lib/macbox/%i/%u", base="/etc/macbox/instances/second")
    out = run_box("ev2")
    sh("su -s /bin/sh -c 'rm /home/mac/Mac && mv /home/mac/Mac.real /home/mac/Mac' mac")
    step("~/Mac swapped for a link to the home is refused (the console Mac's prefs)", "REFUSING the share" in out, out.strip())
    # E4: instances through doas as user mac, as documented
    sh("grep -v '^#@user' /etc/macbox/instances/second | sed 's/^instance second/instance third/' > /etc/macbox/instances/third")
    out = sh("su -s /bin/sh -c 'doas -n /usr/sbin/macbox-run third' mac 2>&1; echo rc=$?; macbox-run third 2>&1; "
             "ls -ld /var/lib/macbox/third 2>&1") or ""
    step("E4: an instance without '#@user' is refused (user mac and root)", out.count("no '#@user LOGIN' line") == 2,
         out.strip().replace("\n", " | "))
    sh("sed 's/^instance second/instance fourth/' /etc/macbox/instances/second > /etc/macbox/instances/fourth; "
       "mkdir -p /var/lib/macbox/fourth/share; chown 1002:1002 /var/lib/macbox/fourth/share")
    out = sh("su -s /bin/sh -c 'doas -n /usr/sbin/macbox-run fourth' mac 2>&1; echo rc=$?; "
             "stat -c '%u %n' /var/lib/macbox/fourth/share; su -s /bin/sh -c 'doas -n macbox-run fourth' mac 2>&1") or ""
    step("E4: another uid's existing folder is not handed over", "belongs to uid 1002" in out and "1002 /var/lib/macbox/fourth/share" in out,
         out.strip().replace("\n", " | "))
    sh("rm -f /etc/macbox/instances/wd? /etc/macbox/instances/ev? /etc/macbox/instances/third /etc/macbox/instances/fourth "
       "/home/mac/Mac/evil-state")
    # ------------------------------------------------------------ review 3
    # R2: /run is root's (mode 0755), so no other user can make names in it
    out = sh("stat -c '%a %u %n' /run /run/macbox; grep ' /run ' /proc/mounts; "
             "su -s /bin/sh -c 'touch /run/cmdline-untrusted; echo rc-touch=$?; mkdir /run/macbox2; echo rc-mkdir=$?; "
             "ln -s /etc/shadow /run/macbox/x.pid; echo rc-ln=$?' nobody 2>&1; ls /run") or ""
    note("== review 3, /run:\n" + out)
    step("R2: /run and /run/macbox are root's, mode 755, nosuid,nodev",
         "755 0 /run\n" in out and "755 0 /run/macbox" in out and re.search(r" /run tmpfs \S*nosuid,nodev", out) is not None,
         out.split("\n")[2] if out.count("\n") > 2 else out)
    step("R2: another user cannot make names in /run or /run/macbox",
         "rc-touch=0" not in out and "rc-mkdir=0" not in out and "rc-ln=0" not in out and "cmdline-untrusted" not in out.split("rc-ln")[-1])
    # minor: the Macs' logs are 0640 root:admin, not readable by other users
    out = sh("stat -c '%a %U %G %n' /var/log/macbox.log /var/log/macbox-second.log; "
             "su -s /bin/sh -c 'cat /var/log/macbox.log > /dev/null; echo rc-read=$?' nobody 2>&1") or ""
    note("== review 3, logs:\n" + out)
    step("logs are 0640 root:admin; another user cannot read them",
         out.count("640 root admin") == 2 and "rc-read=0" not in out, out.strip().replace("\n", " | "))
    # minor: a program merely called "macbox" is not listed by macbox-pid
    out = sh("mkdir -p /tmp/fk && printf '#!/bin/sh\\nsleep 60\\n' > /tmp/fk/macbox && chmod 755 /tmp/fk/macbox; "
             "su -s /bin/sh -c '/tmp/fk/macbox &' nobody; sleep 1; "
             "echo fake=$(ps -o pid,user,comm | awk '$3 == \"macbox\" && $2 != \"mac\" { print $1 }'); "
             "echo listed=$(macbox-pid); echo real=$(" + MACBOX_PIDS + " | tr '\\n' ' ')") or ""
    note("== review 3, macbox-pid:\n" + out)
    fake = re.search(r"fake=(\d+)", out)
    listed = (re.search(r"listed=(.*)", out) or [None, ""])[1].split()
    step("macbox-pid ignores another user's program called macbox",
         bool(fake) and fake.group(1) not in listed and len(listed) >= 1, out.strip().replace("\n", " | "))
    sh("pkill -f /tmp/fk/macbox; rm -rf /tmp/fk")
    # R1: mactool checks macfile paths against a record macbox wrote as root
    out = sh("stat -c '%a %U %G %n' /run/macbox/501/main/toolbox.share /run/macbox/501/second/toolbox.share; "
             "cat /run/macbox/501/main/toolbox.share; "
             "cat /run/macbox/501/second/toolbox.share") or ""
    note("== review 3, the shared-folder records:\n" + out)
    step("R1: each Mac's shared folder is recorded next to its socket (root's, 0644)",
         "/home/mac/Mac" in out and "/var/lib/macbox/second/share" in out and
         out.count("644 root root /run/macbox/501/") == 2, out.strip().replace("\n", " | ")[:300])
    note(sh("dmesg | grep -iE 'landlock|seccomp|audit|oops|segfault' | tail -10; free") or "")
    rc = 0 if all(ok for _, ok in results) else 1
except SystemExit:
    pass
finally:
    try: monitor("quit")
    except OSError: pass
    try: qemu.wait(10)
    except subprocess.TimeoutExpired: qemu.kill()
    note(f"\n{sum(ok for _, ok in results)}/{len(results)} passed; report, screenshots and serial.log in {a.out}")
sys.exit(rc)
