"""Small QEMU q800 driver for the app Mac tests (tools/appmacs/qemu-test.py).

One QEMU with a root shell on the serial console ("rootshell"), the QEMU
monitor on a Unix socket for screenshots and keys, and helpers to run shell
commands and copy files out of the guest (gzip + base64 over the serial
console). Same approach as tools/snapshot/snaptest.py.
"""
import base64, gzip, os, re, socket, subprocess, sys, time


class Qemu:
    def __init__(self, out, disks, ram=256, append="", icount=None, kernel="out/vmlinux",
                 initrd="out/initramfs.cpio.gz"):
        self.out = os.path.abspath(out)
        os.makedirs(self.out, exist_ok=True)
        # (a Unix socket path must stay under 104 bytes: not in OUT, which
        # can be deep in a worktree)
        self.mon = f"/tmp/appmacs-mon-{os.getpid()}.sock"
        if os.path.exists(self.mon):
            os.unlink(self.mon)
        cmd = ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(ram), "-kernel", kernel, "-initrd", initrd,
               "-append", ("console=tty0 console=ttyS0 rootshell " + append).strip(),
               "-display", "none", "-serial", "stdio", "-g", "800x600x8",
               "-monitor", f"unix:{self.mon},server,nowait", "-nic", "user,model=dp83932"]
        for i, d in enumerate(disks):
            # disks: (path, format) in SCSI id order: sda, sdb, ...
            path, fmt = d
            cmd += ["-drive", f"file={path},format={fmt},if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
        if icount is not None:
            cmd += ["-icount", f"shift={icount}"]
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
        os.set_blocking(self.p.stdout.fileno(), False)
        self.log = open(f"{self.out}/serial.log", "wb")
        self.buf = b""
        self.t0 = time.time()
        self.monsock = None
        self.last = ""

    def note(self, s):
        line = f"\n*** [{time.time() - self.t0:7.1f}s] {s}\n"
        sys.stdout.write(line); sys.stdout.flush()
        self.log.write(line.encode()); self.log.flush()

    def pump(self, marker=None, timeout=0.0):
        end = time.time() + timeout
        while True:
            try:
                chunk = self.p.stdout.read(65536)
            except BlockingIOError:
                chunk = None
            if chunk:
                self.log.write(chunk); self.log.flush()
                sys.stdout.buffer.write(chunk); sys.stdout.flush()
                self.buf += chunk
                if marker is not None:
                    i = self.buf.find(marker)
                    if i >= 0:
                        self.last = self.buf[:i].decode(errors="replace")
                        self.buf = self.buf[i + len(marker):]
                        return True
                continue
            if self.p.poll() is not None:
                return False
            if time.time() >= end:
                return marker is None
            time.sleep(0.05)

    def sh(self, c, timeout=600):
        """Type a command and wait for its end tag; returns its output (str) or None on timeout."""
        tag = f"@@done{int(time.time() * 1000) % 100000}@@"
        self.buf = b""
        self.p.stdin.write((c + f"; echo {tag[:6]}''{tag[6:]}\n").encode())
        if not self.pump(tag.encode(), timeout):
            self.note(f"TIMEOUT: {c}")
            return None
        out = self.last
        # drop the echoed command line (up to the echoed tag pieces)
        j = out.find(f"{tag[:6]}''{tag[6:]}")
        if j >= 0:
            nl = out.find("\n", j)
            out = out[nl + 1:] if nl >= 0 else ""
        return out.replace("\r", "")

    def monitor(self, c):
        def until_prompt():
            out = b""
            end = time.time() + 10
            while not out.endswith(b"(qemu) ") and time.time() < end:
                try:
                    d = self.monsock.recv(65536)
                except socket.timeout:
                    break
                if not d:
                    break
                out += d
            return out.decode(errors="replace")
        if self.monsock is None:
            self.monsock = socket.socket(socket.AF_UNIX)
            self.monsock.connect(self.mon)
            self.monsock.settimeout(10)
            until_prompt()
        self.monsock.sendall(c.encode() + b"\n")
        return until_prompt()

    def shot(self, name):
        """Screenshot of QEMU's frame buffer (the console Mac's screen)."""
        p = f"{self.out}/{name}"
        self.monitor(f"screendump {p}.ppm")
        time.sleep(1)
        topng(f"{p}.ppm")
        self.note(f"screenshot {p}.png")
        return f"{p}.ppm"

    def fetch(self, guest, host, timeout=900):
        """Copy a guest file to the host (gzip + base64 over the serial console)."""
        out = self.sh(f"echo FBEGIN; gzip -c {guest} | base64; echo FEND", timeout)
        m = re.findall(r"FBEGIN\n(.*?)FEND", out or "", re.S)
        if not m:
            self.note(f"fetch {guest}: nothing")
            return False
        try:
            data = gzip.decompress(base64.b64decode(re.sub(r"[^A-Za-z0-9+/=]", "", m[-1])))
        except Exception as e:
            self.note(f"fetch {guest}: {e}")
            return False
        open(host, "wb").write(data)
        if host.endswith(".ppm"):
            topng(host)
        return True

    def quit(self):
        try:
            self.monitor("quit")
        except OSError:
            pass
        try:
            self.p.wait(10)
        except subprocess.TimeoutExpired:
            self.p.kill()
        if os.path.exists(self.mon):
            os.unlink(self.mon)


def topng(ppm_path):
    subprocess.run(["sips", "-s", "format", "png", ppm_path, "--out", ppm_path[:-4] + ".png"], capture_output=True)


def ppm(path):
    d = open(path, "rb").read()
    parts = d.split(b"\n", 3)
    w, h = map(int, parts[1].split())
    return w, h, parts[3]
