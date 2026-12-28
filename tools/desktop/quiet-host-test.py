#!/usr/bin/env python3
"""The quiet host services in QEMU (docs/quadra-speed.md, "Quiet host").

  # once: an initramfs with Remote Access (Dropbear and a throwaway key)
  python3 tools/desktop/quiet-host-test.py --make-initrd out/quiet-host/initrd.gz \\
      --initrd out/initramfs.cpio.gz --key out/quiet-host/key.pub
  # the test (no docker needed; it can run on another Mac with QEMU)
  python3 tools/desktop/quiet-host-test.py --initrd out/quiet-host/initrd.gz \\
      --key out/quiet-host/key [--out out/quiet-host]

Boots `desktop macbox showmac rootshell` on a q800 with images/system753.dsk
(a qcow2 overlay) and SSH forwarded to a local port. From the root serial
console it checks:

  1. desk's quiet hint: /run/desk/quiet is there while the console Mac is
     the active window, and goes when Command-Tab brings another window
     forward
  2. remote-ssh-watch parks while desk's server listens: "parked" in its
     log, no wakeups in 30 s, and a key login reaches desk's server
  3. macprintd sleeps: no wakeups in 30 s with nothing to print
  4. the Finder's idle checks while the Mac is in front: its wakeups in
     30 s (about 5 at 6 s, about 20 at 1.5 s)
  5. desk's server killed: desk wakes the watch, the fallback server
     listens and a key login works; the seconds it took
  6. desk killed: S49desktop wakes the watch (its log), SSH still works

Times are QEMU times. They say nothing about a 68k Mac.
"""
import argparse, os, re, socket, subprocess, sys, threading, time
# mac gets the test password in a copy of the initramfs: the desktop's
# first-password step is tools/accounts/first-password-test.py's subject
# (docs/accounts.md, "Tests")
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import initrd_with_password  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/quiet-host")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--key", help="private key (test) or public key (--make-initrd)")
ap.add_argument("--port", type=int, default=2299)
ap.add_argument("--append", default="")
ap.add_argument("--make-initrd", metavar="OUT", help="add Dropbear (out/remote/dropbearmulti) and --key to --initrd")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))

if a.make_initrd:
    # As scripts/make-hda.sh does for REMOTE_KEY, with mode 1 (SSH only).
    out = os.path.abspath(a.make_initrd)
    os.makedirs(os.path.dirname(out), exist_ok=True)
    for f in ("out/remote/dropbearmulti", a.initrd, a.key):
        if not f or not os.path.exists(f): sys.exit(f"missing {f}")
    d = os.path.dirname(out)
    subprocess.run(["cp", a.initrd, f"{d}/in.gz"], check=True)
    subprocess.run(["cp", "out/remote/dropbearmulti", f"{d}/dropbearmulti"], check=True)
    key = open(a.key).read().split()
    if len(key) < 2 or key[0] != "ssh-ed25519": sys.exit("--key: an ssh-ed25519 public key")
    open(f"{d}/authorized_keys", "w").write(f"{key[0]} {key[1]}\n")
    subprocess.run(["docker", "run", "--rm", "-v", f"{d}:/w", "apple-linux-build", "sh", "-ec", """
mkdir /r && cd /r && gzip -dc /w/in.gz | cpio -idm --quiet
install -m 755 /w/dropbearmulti usr/sbin/dropbear
ln -s dropbear usr/sbin/dropbearkey
install -D -m 644 /w/authorized_keys etc/remote/authorized_keys
echo "quadra-remote:x:781:mac" >> etc/group
echo 1 > etc/remote/mode
find . | cpio -o -H newc --quiet | gzip -9 > /w/out.gz
"""], check=True)
    os.replace(f"{d}/out.gz", out)
    for f in ("in.gz", "dropbearmulti", "authorized_keys"): os.unlink(f"{d}/{f}")
    print(f"initrd with Remote Access: {out}")
    sys.exit(0)

OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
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
append = f"console=tty0 console=ttyS0 desktop macbox showmac rootshell {a.append}".strip()
qemu = None
def boot():
    global qemu, ser
    ser = None
    for p in (MON, SER, f"{OUT}/serial.log", ovl):
        if os.path.exists(p): os.unlink(p)
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
    qemu = subprocess.Popen(
        ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel, "-initrd", initrd_with_password(a.initrd, OUT),
         "-append", append, "-display", "none", "-g", "800x600x8",
         "-chardev", f"socket,id=s0,path={SER},server=on,wait=off,logfile={OUT}/serial.log",
         "-serial", "chardev:s0", "-monitor", f"unix:{MON},server,nowait",
         "-nic", f"user,model=dp83932,hostfwd=tcp:127.0.0.1:{a.port}-:22",
         "-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"],
        stdin=subprocess.DEVNULL, stdout=open(f"{OUT}/qemu.out", "wb"), stderr=subprocess.STDOUT)

def halt(name):
    if qemu is None: return
    sh("cat /run/remote-ssh.log", 10)
    subprocess.run(["cp", f"{OUT}/serial.log", f"{OUT}/serial-{name}.log"])
    qemu.terminate()
    try: qemu.wait(20)
    except subprocess.TimeoutExpired: qemu.kill()
    if os.path.exists(ovl): os.unlink(ovl)

def monitor(cmd, wait=0.1):
    for _ in range(50):
        try:
            s = socket.socket(socket.AF_UNIX); s.connect(MON); break
        except OSError: time.sleep(0.2)
    s.sendall(cmd.encode() + b"\n"); time.sleep(wait)
    s.close()

ser = None
def serial():
    global ser
    if ser is None:
        for _ in range(100):
            try:
                ser = socket.socket(socket.AF_UNIX); ser.connect(SER); break
            except OSError: ser = None; time.sleep(0.2)
        def drain(sk):	# QEMU logs to serial.log; an unread socket stalls the port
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
        if m: return re.sub(r"\x1b\[[0-9;]*m", "", m.group(1).replace("\r", "")).strip()
        time.sleep(0.5)
    return ""

def wait_for(pred, timeout, every=5):
    end = time.time() + timeout
    while time.time() < end:
        r = pred()
        if r: return r
        time.sleep(every)
    return None

def ssh_ok():
    r = subprocess.run(["ssh", "-i", a.key, "-o", "IdentitiesOnly=yes", "-o", "BatchMode=yes",
                        "-o", "StrictHostKeyChecking=no", "-o", "UserKnownHostsFile=/dev/null",
                        "-o", "ConnectTimeout=30", "-p", str(a.port), "mac@127.0.0.1", "echo remote-ok"],
                       capture_output=True, text=True, timeout=120)
    return "remote-ok" in r.stdout

def wakeups(pid, secs=30):
    """Voluntary context switches of PID (all its threads) in SECS."""
    cmd = (f"s=0; for t in /proc/{pid}/task/*; do "
           f"while read k v; do [ \"$k\" = voluntary_ctxt_switches: ] && s=$((s+v)); done < $t/status; done; echo $s")
    a0 = sh(cmd)
    time.sleep(secs)
    a1 = sh(cmd)
    try: return int(a1.split()[-1]) - int(a0.split()[-1])
    except (ValueError, IndexError): return None

def up_and_parked():
    if not wait_for(lambda: "#" in log_text() and sh("echo up", 10) == "up", 600, 10):
        raise SystemExit("no root shell on the serial console")
    if not wait_for(lambda: sh("[ -S /run/desk/socket ] && echo y", 10) == "y", 300):
        raise SystemExit("desk did not start")
    return wait_for(lambda: sh("grep -c parked /run/remote-ssh.log") not in ("", "0"), 400, 5)

def case_services():
    parked = up_and_parked()
    note("boot 1: services")
    # 1. the quiet hint
    hint = wait_for(lambda: sh("[ -e /run/desk/quiet ] && echo y", 10) == "y", 400, 10)
    step("quiet hint while the console Mac is the active window", hint,
         sh("grep 'quiet hint' /run/desk/desk.log | head -2"))
    # 2. the watch
    wpid = sh("cat /run/remote-ssh-watch.pid")
    step("SSH watch parks while desk's server listens", parked, sh("tail -3 /run/remote-ssh.log"))
    step("key login to desk's server", wait_for(ssh_ok, 180, 10),
         sh("cat /run/desk/ssh.pid; cat /run/remote-ssh.pid 2>/dev/null || echo 'no fallback'"))
    n = wakeups(wpid)
    step("parked watch: no wakeups in 30 s", n == 0, f"{n} wakeups")
    # 3. macprintd
    mp = sh("pidof macprintd").split()
    if mp:
        n = wakeups(mp[0])
        step("macprintd idle: at most 1 wakeup in 30 s", n is not None and n <= 1, f"{n} wakeups")
    else:
        note("macprintd not running: skipped")
    # 4. the Finder while the Mac is in front
    fp = sh("pidof deskfinder").split()
    if fp:
        n = wakeups(fp[0])
        step("Finder idle checks while a Mac is in front: under 12 wakeups in 30 s", n is not None and n < 12,
             f"{n} wakeups (1.5 s checks alone would be 20)")
    # 1b. another window to the front: the hint goes
    monitor("sendkey meta_l-tab", 0.5)
    gone = wait_for(lambda: sh("[ -e /run/desk/quiet ] || echo gone", 10) == "gone", 20, 2)
    step("quiet hint goes when Command-Tab brings another window forward", gone)
    if gone and fp:
        n = wakeups(fp[0])
        note(f"Finder wakeups in 30 s without the hint: {n}")
    monitor("sendkey meta_l-tab", 0.5)
    # 5. desk's server killed: desk wakes the parked watch at once. While
    #    desk runs the watch starts the fallback after two 10 s checks,
    #    but not before 240 s of uptime (GRACE), as before; parked and
    #    never woken it would wait up to 600 s.
    up_s = int(float(sh("cut -d' ' -f1 /proc/uptime") or 0))
    t0 = time.time()
    sh("kill $(cat /run/desk/ssh.pid)")
    woke = wait_for(lambda: sh("grep -c 'polling every' /run/remote-ssh.log") not in ("", "0"), 30, 1)
    step("desk's server killed: desk wakes the watch", woke, f"{time.time() - t0:.0f} s")
    limit = max(240 - up_s, 20) + 40
    up = wait_for(lambda: sh("remote-ssh-watch status | grep -c 'fallback server: [0-9]'") == "1", limit + 30, 2)
    step(f"the fallback server starts within {limit} s (uptime {up_s} s at the kill)",
         up and time.time() - t0 < limit, f"{time.time() - t0:.0f} s; " + sh("tail -3 /run/remote-ssh.log"))
    step("key login to the fallback server", wait_for(ssh_ok, 120, 10))

def case_desk_exit():
    # 6. desk killed while the watch is parked: S49desktop wakes it
    parked = up_and_parked()
    note("boot 2: desk exits")
    step("SSH watch parked (boot 2)", parked)
    t0 = time.time()
    sh("kill -9 $(pidof desk)")
    woke = wait_for(lambda: sh("grep -c 'polling every' /run/remote-ssh.log") not in ("", "0"), 60, 1)
    step("desk killed: S49desktop wakes the watch, which polls again", woke,
         f"{time.time() - t0:.0f} s; " + sh("tail -2 /run/remote-ssh.log"))
    # desk's orphaned server still listens; once it goes the fallback starts
    sh("kill $(cat /run/desk/ssh.pid)")
    up = wait_for(lambda: sh("remote-ssh-watch status | grep -c 'fallback server: [0-9]'") == "1", 120, 2)
    step("orphaned server killed: the fallback server starts", up, f"{time.time() - t0:.0f} s after desk")
    step("key login to the fallback server (boot 2)", wait_for(ssh_ok, 120, 10))

failed = []
try:
    for name, case in (("services", case_services), ("desk-exit", case_desk_exit)):
        boot()
        try: case()
        finally: halt(name)
finally:
    failed = [n for n, ok in results if not ok]
    note(f"{len(results) - len(failed)} of {len(results)} passed")
sys.exit(1 if failed or not results else 0)
