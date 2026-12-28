#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Diagnostic command lines that rcS still trusts, in QEMU q800.

  python3 tools/accounts/trusted-cmdline-qemu.py [--out out/trusted-cmdline]
      [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]
      [--disk images/system753.dsk] [--file /etc/x=path/to/x ...]

A QEMU -kernel boot has no /etc/boot-cmdline, so the script appends a small
cpio archive to the initramfs that adds one (the kernel unpacks
concatenated archives in order, later files replacing earlier ones). It
records RECORDED below, the line a make-hda.sh disk would record, then boots
that line with each diagnostic addition from docs/cards-runbook.md,
section 5, and with lines rcS must not trust. --file adds more files to
the same archive (owner root, the source file's mode), for testing a
rootfs change without a rebuild.

Checks per boot, from the serial console:
  trusted:   no "is not the one" banner; "rootshell" gives a root shell
             (autologin refuses it on an untrusted line); no
             /run/cmdline-untrusted; desk started (S49desktop) unless
             copland.safe; with --disk, macbox started by the tty1 login
  safe mode: also desk and macbox-start say "safe mode" and stay off
  untrusted: the banner, /run/cmdline-untrusted (seen as the login
             prompt on ttyS0, since rootshell is refused), no desk
"""
import argparse, gzip, os, re, socket, stat, subprocess, sys, tempfile, threading, time

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/trusted-cmdline")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", help="Mac disk for sda (qcow2 overlay, never written)")
ap.add_argument("--ram", type=int, default=128)
ap.add_argument("--file", action="append", default=[], help="DEST=SRC, added to the appended archive")
ap.add_argument("--only", help="run only the cases whose name contains this")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)

RECORDED = "console=tty0 console=ttyS0 desktop macbox showmac rootshell"
CASES = [  # name, words added to RECORDED (or a whole line), expected
    ("recorded line", "", "trusted"),
    ("card report", "nubus.populate_procfs=1 cardreport", "trusted"),
    ("pseudo-DMA off", "mac5380=-1,-1,-1,-1,-1,0", "trusted"),
    ("macfb vidtest", "video=macfb:vidtest", "trusted"),
    ("serial speed", "=console=tty0 console=ttyS0,38400 desktop macbox showmac rootshell", "trusted"),
    ("greys", "copland.grays", "trusted"),
    ("safe mode", "copland.safe", "safe"),
    ("card report and init=", "nubus.populate_procfs=1 cardreport init=/bin/sh", "untrusted"),
    ("unlisted word", "nomacfont", "untrusted"),
    ("other mac5380 value", "mac5380=-1,-1,-1,7,-1,0", "untrusted"),
]

def newc(entries):
    """entries: (path, mode, data or None for a directory) -> newc cpio bytes"""
    out = bytearray()
    def rec(name, mode, data, ino):
        nb = name.encode() + b"\0"
        hdr = "070701" + "".join(f"{v:08X}" for v in (
            ino, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(nb), 0))
        out.extend(hdr.encode() + nb)
        out.extend(b"\0" * (-len(out) % 4))
        out.extend(data)
        out.extend(b"\0" * (-len(out) % 4))
    for i, (path, mode, data) in enumerate(entries, 1):
        rec(path.lstrip("/"), mode, data if data is not None else b"", 0x7000 + i)
    rec("TRAILER!!!", 0, b"", 0)
    return bytes(out)

entries = [("etc", stat.S_IFDIR | 0o755, None), ("etc/boot-cmdline", stat.S_IFREG | 0o644, (RECORDED + "\n").encode())]
for f in a.file:
    dest, src = f.split("=", 1)
    entries.append((dest, stat.S_IFREG | (os.stat(src).st_mode & 0o7777), open(src, "rb").read()))
initrd = f"{OUT}/initramfs-recorded.cpio.gz"
with open(initrd, "wb") as w:
    w.write(open(a.initrd, "rb").read())
    w.write(gzip.compress(newc(entries)))

results = []
report = open(f"{OUT}/report.txt", "w")
def step(name, ok, detail=""):
    results.append((name, bool(ok)))
    line = f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}"
    print(line, flush=True); report.write(line + "\n"); report.flush()

def boot(tag, line):
    d = f"{OUT}/{tag}"
    os.makedirs(d, exist_ok=True)
    # A Unix socket path must fit in 104 bytes on macOS (sun_path), which a
    # deep worktree's out/ can exceed: keep the socket in a short temp dir.
    ser, log = os.path.join(tempfile.mkdtemp(prefix="tcq"), "ser.sock"), f"{d}/serial.log"
    for p in (ser, log):
        if os.path.exists(p): os.unlink(p)
    drives = []
    if a.disk:
        ovl = f"{d}/disk.qcow2"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.disk), ovl], check=True)
        drives = ["-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"]
    q = subprocess.Popen(
        ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel,
         "-initrd", initrd, "-append", line, "-display", "none", "-g", "800x600x8",
         "-chardev", f"socket,id=s0,path={ser},server=on,wait=off,logfile={log}",
         "-serial", "chardev:s0", "-monitor", "none", "-nic", "none"] + drives,
        stdin=subprocess.DEVNULL, stdout=open(f"{d}/qemu.out", "wb"), stderr=subprocess.STDOUT,
        env=dict(os.environ, SDL_AUDIODRIVER="dummy"))
    sk = None
    for _ in range(100):
        try:
            sk = socket.socket(socket.AF_UNIX); sk.connect(ser); break
        except OSError: sk = None; time.sleep(0.2)
    if sk is None:
        q.kill(); q.wait()
        sys.exit(f"{tag}: cannot connect to QEMU's serial socket {ser}")
    def drain():
        while True:
            try:
                if not sk.recv(65536): break
            except OSError: break
    threading.Thread(target=drain, daemon=True).start()
    def text(start=0):
        try:
            with open(log, "rb") as f:
                f.seek(start); return f.read().decode(errors="replace").replace("\r", "")
        except OSError: return ""
    def wait(pattern, secs):
        end = time.time() + secs
        while time.time() < end:
            if re.search(pattern, text()): return True
            if q.poll() is not None: return False
            time.sleep(0.5)
        return False
    def sh(cmd, secs=60):
        t = f"@@{time.time_ns() % 10**9}"
        start = os.path.getsize(log)
        sk.sendall(f"echo {t}B; {cmd}; echo {t}E\n".encode())
        end = time.time() + secs
        while time.time() < end:
            m = re.search(re.escape(t) + r"B\n(.*?)" + re.escape(t) + "E", text(start), re.S)
            if m: return m.group(1)
            time.sleep(0.5)
        return ""
    return q, text, wait, sh

for name, words, expect in CASES:
    if a.only and a.only not in name: continue
    line = words[1:] if words.startswith("=") else f"{RECORDED} {words}".strip()
    tag = re.sub(r"[^a-z0-9]+", "-", name.lower()).strip("-")
    print(f"== {name}: {line}", flush=True)
    q, text, wait, sh = boot(tag, line)
    try:
        done = wait(r"rcS: done", 300)
        step(f"{name}: rcS finished", done)
        banner = "is not the one this system was set up with" in text()
        if expect in ("trusted", "safe"):
            step(f"{name}: no untrusted banner", not banner)
            root = wait(r"root@\S+# ", 60)
            step(f"{name}: rootshell on ttyS0 (trusted)", root)
            if not root: continue
            out = sh("test -e /run/cmdline-untrusted && echo UNTRUSTED || echo TRUSTED; boot-cmdline")
            step(f"{name}: /run/cmdline-untrusted absent", "TRUSTED" in out, out.strip().replace("\n", " | "))
            if words:
                step(f"{name}: rcS listed the words", "diagnostic words on the command line (trusted)" in text())
            if expect == "trusted":
                step(f"{name}: desk started", wait(r"desk: desktop started for", 120))
                if a.disk:
                    out = sh("for i in $(seq 120); do pidof macbox >/dev/null && break; sleep 1; done; pidof macbox && echo MACBOX-UP", 150)
                    step(f"{name}: macbox started from the tty1 login", "MACBOX-UP" in out)
            else:
                step(f"{name}: desk says safe mode", "desk: safe mode; not starting" in text())
                out = sh("pidof desk || echo NO-DESK; macbox-start mac; echo rc=$?; pidof macbox || echo NO-MACBOX")
                step(f"{name}: no desk, macbox-start refuses in safe mode",
                     "NO-DESK" in out and "safe mode" in out and "rc=0" in out and "NO-MACBOX" in out,
                     out.strip().replace("\n", " | "))
        else:
            step(f"{name}: untrusted banner", banner)
            step(f"{name}: autologin refuses (log in by name)",
                 wait(r"the kernel command line was changed; log in by name", 60))
            step(f"{name}: desk not started", "an untrusted command line; not starting" in text()
                 and "desk: desktop started" not in text())
    finally:
        q.kill(); q.wait()

fails = [n for n, ok in results if not ok]
print(f"{len(results) - len(fails)}/{len(results)} passed", flush=True)
report.write(f"{len(results) - len(fails)}/{len(results)} passed\n")
sys.exit(1 if fails else 0)
