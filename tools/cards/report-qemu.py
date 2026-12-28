#!/usr/bin/env python3
"""QEMU q800 test of copland-report on a real card image, boot volume included.

    python3 tools/cards/report-qemu.py CARD.hda [--kernel out/vmlinux] [--out DIR] [--ram 32]

CARD.hda is a card from scripts/make-universal.sh built with a root shell
and the report on its own command line, so rcS trusts the line:

    ROOTSHELL=1 CMDLINE_EXTRA="rootshell nubus.populate_procfs=1 cardreport" \\
        scripts/make-universal.sh --cards r --out out/report-test

It boots the card twice through a qcow2 overlay (the image is never
written) with the card's command line from cards.txt:
  1. checks S06bootlog's /var/log/dmesg.boot and boots.log, and S11report's
     copies at boot; runs copland-report as root; then poweroff, which must
     add the "shutdown" line;
  2. checks boots.log reads boot, shutdown, boot; runs copland-report as the
     user mac, which saves only into ~/Mac;
then reads "Copland Report" and "Copland Boot Log" off the overlay's Mac
boot volume (partition 3, the HFS volume Penguin lives on) with hfsutils,
and checks their type, creator, CR line ends and size, and that the volume
is still a clean HFS volume. QEMU's q800 is a 68040: this checks the
scripts, not a 68030 Mac.
"""
import argparse
import os
import re
import struct
import subprocess
import sys
import tempfile
import time

ap = argparse.ArgumentParser()
ap.add_argument("hda")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--out", default="out/report-qemu")
ap.add_argument("--ram", type=int, default=32)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
card_dir = os.path.dirname(os.path.abspath(a.hda))
card = os.path.basename(card_dir)[len("card-"):]
cmdline = None
for line in open(os.path.join(os.path.dirname(card_dir), "cards.txt")):
    f = line.rstrip("\n").split("\t")
    if len(f) == 4 and f[0] == card:
        cmdline = f[3]
if not cmdline or " rootshell" not in cmdline or " cardreport" not in cmdline:
    sys.exit(f"card {card}: its command line needs rootshell and cardreport ({cmdline!r})")

fails = 0
def check(name, ok, detail=""):
    global fails
    fails += 0 if ok else 1
    print(f"{'PASS' if ok else 'FAIL'}: {name}{' - ' + detail if detail and not ok else ''}", flush=True)

ovl = os.path.abspath(os.path.join(a.out, "disk.qcow2"))
if os.path.exists(ovl):
    os.unlink(ovl)
subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(a.hda), ovl], check=True)


class Guest:
    def __init__(self, n):
        self.log = open(os.path.join(a.out, f"serial-{n}.log"), "wb")
        self.q = subprocess.Popen(
            ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel,
             "-append", cmdline, "-display", "none", "-g", "640x480x8", "-serial", "stdio", "-nic", "none",
             "-drive", f"file={ovl},format=qcow2,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
        os.set_blocking(self.q.stdout.fileno(), False)
        self.buf = b""
        self.n = 0

    def pump(self):
        try:
            d = self.q.stdout.read(65536)
        except BlockingIOError:
            d = None
        if d:
            self.buf += d
            self.log.write(d)
            self.log.flush()
        return d

    def wait(self, pat, timeout):
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(pat, self.buf)
            if m:
                return m
            if not self.pump():
                if self.q.poll() is not None:
                    return None
                time.sleep(0.1)
        return None

    def run(self, cmd, timeout=300):
        """Type cmd on the root shell; return its output."""
        self.n += 1
        mark = f"__END{self.n}__"
        start = len(self.buf)
        # The marker is built by the shell, so the echoed command line never matches it
        self.q.stdin.write(f"{cmd}; echo __END$((0+{self.n}))__\n".encode())
        if not self.wait(re.escape(mark.encode()) + rb"\r?\n", timeout):
            return None
        out = self.buf[start:].decode("utf-8", "replace").replace("\r", "")
        # Drop the echoed command, which the terminal may have wrapped
        echo = f"echo __END$((0+{self.n}))__"
        out = out[out.find(echo) + len(echo):] if echo in out else out
        out = out.split("\n", 1)[1] if "\n" in out else ""
        return out[:out.rfind(mark)]

    def ready(self):
        """Wait for the root shell on ttyS0; getty starts only after rcS has
        run every S* script, S11report included."""
        for _ in range(90):
            self.q.stdin.write(b"echo READY$((40+2))\n")
            if self.wait(rb"READY42", 10):
                time.sleep(2)
                self.pump()
                return True
            if self.q.poll() is not None:
                return False
        return False

    def stop(self, timeout=180):
        self.q.stdin.write(b"poweroff\n")
        ok = self.wait(rb"reboot: Power down|System halted|safe to turn off", timeout)
        time.sleep(3)
        self.q.terminate()
        self.q.wait()
        return bool(ok)


def cnids(path):
    """The MDB's next free catalog ID (drNxtCNID) and the highest ID of a
    file, folder or thread record in the catalog B-tree's leaf nodes."""
    v = open(path, "rb")
    v.seek(1024)
    mdb = v.read(512)
    alsz, = struct.unpack(">I", mdb[0x14:0x18])
    alst, = struct.unpack(">H", mdb[0x1C:0x1E])
    nxt, = struct.unpack(">I", mdb[0x1E:0x22])
    cat = b""
    for i in range(3):
        start, n = struct.unpack(">HH", mdb[0x96 + 4 * i:0x9A + 4 * i])
        v.seek(alst * 512 + start * alsz)
        cat += v.read(n * alsz)
    nodesz, = struct.unpack(">H", cat[32:34])
    node_id, = struct.unpack(">I", cat[24:28])     # first leaf node
    top = 0
    while node_id:
        node = cat[node_id * nodesz:(node_id + 1) * nodesz]
        nrec, = struct.unpack(">H", node[10:12])
        for i in range(nrec):
            o, = struct.unpack(">H", node[nodesz - 2 * (i + 1):nodesz - 2 * i])
            d = o + 1 + node[o]
            d += d & 1
            t = node[d]
            if t == 1:
                top = max(top, struct.unpack(">I", node[d + 6:d + 10])[0])
            elif t == 2:
                top = max(top, struct.unpack(">I", node[d + 20:d + 24])[0])
            elif t in (3, 4):
                top = max(top, struct.unpack(">I", node[o + 2:o + 6])[0])
        node_id, = struct.unpack(">I", node[0:4])
    return nxt, top


# ---- boot 1: as root
g = Guest(1)
check("boot 1: root shell on ttyS0", g.ready())
out = g.run("cat /var/log/boots.log") or ""
check("boots.log has one boot line", out.count("boot ") == 1 and "shutdown" not in out, out)
out = g.run("wc -c < /var/log/dmesg.boot; stat -c %a /var/log/dmesg.boot") or ""
check("dmesg.boot saved, 0644", out.split()[1:2] == ["644"], out)
out = g.run("head -1 /var/log/dmesg.boot") or ""
check("the kernel log had not wrapped by S06", "Linux version" in out, out[:200])
out = g.run("grep -c . /var/log/copland-report.txt; stat -c %U:%a /home/mac/Mac/copland-report.txt") or ""
check("S11report wrote /var/log and ~mac/Mac at boot", re.search(r"^\d+\n.*mac:600", out, re.M) is not None, out)
out = g.run("copland-report") or ""
open(os.path.join(a.out, "root-run.txt"), "w").write(out)
check("root run: /var/log copy", "saved /var/log/copland-report.txt" in out, out)
check("root run: ~mac/Mac copy", "saved /home/mac/Mac/copland-report.txt" in out, out)
check("root run: Mac boot volume", '"Copland Report" on the Mac boot volume' in out
      and '"Copland Boot Log" on the Mac boot volume' in out, out)
check("boot volume unmounted again", "copland-report-vol" not in (g.run("cat /proc/mounts") or "x"))
rep = g.run("copland-report -o -", 600) or ""
open(os.path.join(a.out, "report-1.txt"), "w").write(rep)
for want in ("Gestalt model ID 35: Quadra 800 (WGS 80)", "Model:", "Mac OS reported (Penguin):",
             "macfb: mode is 640x480x8", "fb0:", "Backend: via-macii", "host0:", "Running (/proc/cmdline):",
             "Set up with the image", "Penguin passed the running line", "Linux booted at:",
             "NuBus and PDS cards", "Tester's notes", "Kernel log at boot"):
    check(f"report has {want!r}", want in rep)
check("boot 1: poweroff", g.stop())

# ---- boot 2: the shutdown was recorded; a user's run
g = Guest(2)
check("boot 2: root shell on ttyS0", g.ready())
out = g.run("cat /var/log/boots.log") or ""
lines = [l.split()[0] for l in out.strip().split("\n") if l.strip()]
check("boots.log: boot, shutdown, boot", lines[-3:] == ["boot", "shutdown", "boot"], out)
check("dmesg.boot.0 kept from boot 1", "Linux version" in (g.run("head -1 /var/log/dmesg.boot.0") or ""))
out = g.run("rm -f /home/mac/Mac/copland-report.txt; su -s /bin/sh mac -c copland-report 2>&1") or ""
open(os.path.join(a.out, "user-run.txt"), "w").write(out)
check("user run saves into ~/Mac", "saved /home/mac/Mac/copland-report.txt" in out, out)
check("user run says doas for the boot volume", "run it with doas" in out, out)
check("user run writes no /var/log copy", "/var/log/copland-report.txt" not in out, out)
rep = g.run("copland-report -o - | sed -n '/== Boots and shutdowns/,/^==/p'") or ""
check("report shows the shutdown line", "shutdown " in rep, rep)
g.stop()

# ---- the Mac boot volume on the overlay
raw = open(a.hda, "rb")
raw.seek(512)
nparts = struct.unpack(">I", raw.read(8)[4:8])[0]
part = None
for i in range(1, nparts + 1):
    raw.seek(512 * i)
    e = raw.read(512)
    start, count = struct.unpack(">II", e[8:16])
    ptype = e[48:80].split(b"\0")[0]
    if i == 3:
        part = (start, count, ptype)
check("partition 3 is Apple_HFS", part and part[2] == b"Apple_HFS", repr(part))
with tempfile.TemporaryDirectory(dir=a.out) as tmp:
    vol = os.path.join(tmp, "boot.hfs")
    # The largest block (up to 1 MB) that divides the start and the length:
    # 512-byte blocks take minutes for a 224 MB volume
    bs = 512
    while bs < 1 << 20 and (part[0] * 512) % (bs * 2) == 0 and (part[1] * 512) % (bs * 2) == 0:
        bs *= 2
    subprocess.run(["qemu-img", "dd", "-f", "qcow2", "-O", "raw", f"bs={bs}", f"skip={part[0] * 512 // bs}",
                    f"count={part[1] * 512 // bs}", f"if={ovl}", f"of={vol}"], check=True)
    env = dict(os.environ, HOME=tmp)
    subprocess.run(["hmount", vol], env=env, check=True, capture_output=True)
    listing = subprocess.run(["hls", "-l", ":"], env=env, capture_output=True, text=True).stdout
    open(os.path.join(a.out, "bootvol-ls.txt"), "w").write(listing)
    for name in ("Copland Report", "Copland Boot Log"):
        row = [l for l in listing.split("\n") if l.endswith(" " + name)]
        check(f"{name}: on the volume, TEXT/ttxt", bool(row) and "TEXT/ttxt" in row[0], listing)
        dst = os.path.join(a.out, name.replace(" ", "-") + ".txt")
        if os.path.exists(dst):
            os.unlink(dst)
        subprocess.run(["hcopy", "-r", f":{name}", dst], env=env, capture_output=True)
        data = open(dst, "rb").read() if os.path.exists(dst) else b""
        check(f"{name}: CR line ends, no LF, under 32 KB", data.count(b"\r") > 10 and b"\n" not in data
              and len(data) <= 30000, f"{len(data)} bytes")
    rp = os.path.join(a.out, "Copland-Report.txt")
    data = open(rp, "rb").read() if os.path.exists(rp) else b""
    check("Copland Report is the summary (no kernel log)", b"Gestalt model ID" in data and b"Kernel log at boot" not in data)
    subprocess.run(["humount"], env=env, capture_output=True)
    nxt, top = cnids(vol)
    check("the volume's next free catalog ID is above every ID in use", nxt > top, f"next {nxt}, highest {top}")
    # hfsutils' own check: the volume must still mount cleanly and read its catalog
    fsck = subprocess.run(["hmount", vol], env=env, capture_output=True, text=True)
    check("boot volume mounts again in hfsutils", fsck.returncode == 0, fsck.stderr)
    prefs = subprocess.run(["hls", ":System Folder:Preferences"], env=env, capture_output=True, text=True).stdout
    check("Penguin Prefs still on the volume", "Penguin Prefs" in prefs, prefs)
    subprocess.run(["humount"], env=env, capture_output=True)
print(f"{'all passed' if not fails else str(fails) + ' failed'}; logs in {a.out}")
sys.exit(1 if fails else 0)
