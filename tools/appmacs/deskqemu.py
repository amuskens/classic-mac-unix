"""QEMU helpers for the desktop tests of app Macs (tools/appmacs/across-test.py).

The same driving as tools/appmacs/desktop-test.py: a q800 booted with
`desktop macbox rootshell`, a root shell on the serial console (QEMU logs it
to OUT/serial.log), the QEMU monitor for screenshots, keys and the pointer
(relative moves after pinning it to the top-left corner), and desk's log
(desk runs verbose) for the windows on the screen.
"""
import os, re, socket, subprocess, sys, threading, time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "accounts"))
from testpassword import TEST_PASSWORD, initrd_with_password  # noqa: E402


class Desk:
    def __init__(self, out, disks, geometry="1152x870x8", ram=512, kernel="out/vmlinux",
                 initrd="out/initramfs.cpio.gz", append="desktop macbox rootshell", interactive=False, hfs=None, downloads=(), cdrom=None, audio_socket=None, ethernet=None, audio_wav=None,
                 icount=None, pram=None, test_password=True, qemu_args=()):
        self.out = os.path.abspath(out)
        os.makedirs(self.out, exist_ok=True)
        # mac has no password in the image, and the desktop asks for one
        # before anything runs as mac. Unless the test is about that step,
        # boot a copy of the initramfs that gives mac the test password
        # (tools/accounts/testpassword.py; docs/accounts.md, "Tests").
        self.password = TEST_PASSWORD if initrd and test_password else None
        if self.password:
            initrd = initrd_with_password(initrd, self.out)
        # A disk (no initramfs) keeps its own /etc/shadow: if the desktop
        # shows the step, type the test password into it, as a person at
        # the keyboard would (pass_first_password below).
        self.step_password = TEST_PASSWORD if test_password and not initrd and "desktop" in append.split() else None
        self.sw, self.sh_ = (int(v) for v in geometry.split("x")[:2])
        # (Unix socket paths must stay under 104 bytes: not in OUT)
        self.mon = f"/tmp/amx-mon-{os.getpid()}.sock"
        self.ser_path = f"/tmp/amx-ser-{os.getpid()}.sock"
        for p in (self.mon, self.ser_path, f"{self.out}/serial.log"):
            if os.path.exists(p): os.unlink(p)
        self.results = []
        self.report = open(f"{self.out}/report.txt", "w")
        self.ovls = []
        drives = []
        if pram is not None:
            if not isinstance(pram, bytes) or len(pram) != 256:
                raise ValueError("expected 256 bytes of test PRAM")
            self.pram = os.path.join(self.out, "test.pram")
            with open(self.pram, "wb") as f:
                f.write(pram)
            drives += ["-drive", f"file={self.pram},format=raw,if=mtd"]
        for i, d in enumerate(disks):
            if d is None:  # Leave a gap in the SCSI target numbers.
                continue
            ovl = f"{self.out}/disk{i}-overlay.qcow2"
            subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(d), ovl],
                           check=True)
            self.ovls.append(ovl)
            drives += ["-drive", f"file={ovl},format=qcow2,if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
        if hfs:
            # The console writes a private qcow2 overlay. Linux only sees its
            # immutable backing image through this separate read-only disk.
            if len(disks) != 2:
                raise ValueError("the HFS browser expects two other disks")
            append += " finder-hfs"
            drives += ["-drive", f"file={os.path.abspath(hfs)},format=raw,if=none,id=hfssnap,readonly=on",
                       "-device", "scsi-hd,drive=hfssnap,scsi-id=2"]
        if downloads:
            if not hfs:
                raise ValueError("File import requires the Finder demo")
            from inbox import prepare
            tar = prepare(self.out, downloads).replace(",", ",,")
            drives += ["-drive", f"file={tar},format=raw,if=none,id=inbox,readonly=on",
                       "-device", "scsi-hd,drive=inbox,scsi-id=3"]
        if cdrom:
            image = os.path.abspath(cdrom).replace(",", ",,")
            drives += ["-drive", f"file={image},format=raw,if=none,id=disc,media=cdrom,readonly=on",
                       "-device", "scsi-cd,drive=disc,scsi-id=4"]
        # Keep kernel and init output on serial until the desktop owns tty1.
        consoles = "console=tty0 console=ttyS0 "
        if "desktop" in append.split() and "nosplash" not in append.split():
            consoles = "console=ttyS0 logo.nologo vt.global_cursor_default=0 "
        if any(arg.startswith("console=") for arg in append.split()):
            consoles = ""
        network = ethernet or "user,model=dp83932"
        if audio_socket:
            append += " copland-audio"
            network += ",guestfwd=tcp:10.0.2.100:19071-unix:" + os.path.abspath(audio_socket).replace(",", ",,")
        title = f"Copland OS - Linux Finder ({geometry})" if hfs else "Copland OS - Integrated desktop"
        if audio_socket:
            title += " - Audio"
        # Silent unless a test records the sound to a file: QEMU on macOS
        # would otherwise play the guest's sound through CoreAudio.
        audio = ["-audio", "none"]
        if audio_wav:
            audio = ["-audiodev", "wav,id=asc,path=" + os.path.abspath(audio_wav).replace(",", ",,")]
        self.qemu = subprocess.Popen(
            ["qemu-system-m68k", "-M", "q800,audiodev=asc" if audio_wav else "q800", *audio, "-m", str(ram), "-kernel", kernel, *(["-initrd", initrd] if initrd else []),
             "-append", consoles + append, "-g", geometry,
             *(["-icount", icount] if icount else []),
             "-chardev", f"socket,id=s0,path={self.ser_path},server=on,wait=off,logfile={self.out}/serial.log",
             "-serial", "chardev:s0", "-monitor", f"unix:{self.mon},server,nowait", "-nic", network] + drives + list(qemu_args) +
            (["-name", title] if interactive else ["-display", "none"]),
            stdin=subprocess.DEVNULL, stdout=open(f"{self.out}/qemu.out", "wb"), stderr=subprocess.STDOUT)
        self.ser = None
        self.ptr = [0, 0]
        self.step_done = threading.Event()
        if self.step_password:
            threading.Thread(target=self.pass_first_password, daemon=True).start()
        else:
            self.step_done.set()

    # ------------------------------------------------------------ report
    def note(self, text):
        print(text, flush=True)
        self.report.write(text + "\n"); self.report.flush()

    def step(self, name, ok, detail=""):
        self.results.append((name, bool(ok)))
        self.note(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}")

    # ------------------------------------------------------------ QEMU
    def monitor(self, cmd, wait=0.1):
        for _ in range(50):
            try:
                s = socket.socket(socket.AF_UNIX); s.connect(self.mon); break
            except OSError: time.sleep(0.2)
        s.sendall(cmd.encode() + b"\n"); time.sleep(wait)
        s.settimeout(0.03); out = b""
        try:
            while True:
                d = s.recv(65536)
                if not d: break
                out += d
        except OSError: pass
        s.close()
        return out.decode(errors="replace")

    def serial(self):
        if self.ser is None:
            for _ in range(100):
                try:
                    self.ser = socket.socket(socket.AF_UNIX); self.ser.connect(self.ser_path); break
                except OSError: self.ser = None; time.sleep(0.2)
            def drain(sk):	# (QEMU logs to serial.log; an unread socket stalls the port)
                while True:
                    try:
                        if not sk.recv(65536): break
                    except OSError: break
            threading.Thread(target=drain, args=(self.ser,), daemon=True).start()
        return self.ser

    def import_files(self):
        # The guest receives only selected files. Extract without privilege.
        result = self.sh("test $(cat /sys/block/sdd/ro) = 1 && chown mac /dev/sdd && chmod 400 /dev/sdd && "
                         "su mac -c 'mkdir -p ~/Mac/Downloads && cd ~/Mac/Downloads && tar xf /dev/sdd' && echo imported")
        if "imported" not in result:
            raise RuntimeError(result)
        self.note("Downloads are available in Mac > Downloads")

    def log_text(self, start=0):
        try:
            with open(f"{self.out}/serial.log", "rb") as f:
                f.seek(start)
                return f.read().decode(errors="replace")
        except OSError: return ""

    def sh(self, cmd, timeout=120):
        """Run a shell command on the root serial console; return its output."""
        tag = f"@@{time.time_ns() % 10**9}"
        p = f"{self.out}/serial.log"
        start = os.path.getsize(p) if os.path.exists(p) else 0
        self.serial().sendall(f"echo {tag}B; {cmd}; echo {tag}E\n".encode())
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(re.escape(tag) + r"B\r?\n(.*?)" + re.escape(tag) + "E", self.log_text(start), re.S)
            if m: return re.sub(r"\x1b\[[0-9;]*m", "", m.group(1).replace("\r", ""))
            time.sleep(0.5)
        return ""

    def screen(self, name=None, ppm=None):
        ppm = ppm or f"{self.out}/cur.ppm"
        if os.path.exists(ppm): os.unlink(ppm)
        self.monitor(f"screendump {ppm}", 0.5)
        for _ in range(20):
            # A busy guest can still be writing the frame when the monitor
            # returns. Never compare a partial frame with a finished PNG.
            if os.path.exists(ppm):
                with open(ppm, "rb") as f:
                    m = re.match(rb"P6\s+(\d+)\s+(\d+)\s+255\s", f.read(80))
                    if m:
                        w, h = int(m.group(1)), int(m.group(2))
                        if os.fstat(f.fileno()).st_size == m.end() + 3*w*h:
                            f.seek(m.end())
                            pixels = f.read()
                            break
            time.sleep(0.2)
        else:
            raise RuntimeError(f"QEMU did not finish writing {ppm}")
        if name:
            subprocess.run(["sips", "-s", "format", "png", ppm, "--out", f"{self.out}/{name}.png"], capture_output=True)
        os.unlink(ppm)
        return w, h, pixels

    def key(self, k, wait=0.3):
        self.monitor(f"sendkey {k}", wait)

    def type(self, text):
        names = {" ": "spc", ".": "dot", ",": "comma", "-": "minus", "/": "slash", ":": "shift-semicolon"}
        for ch in text:
            if ch.isupper(): self.key(f"shift-{ch.lower()}", 0.15)
            else: self.key(names.get(ch, ch), 0.15)

    # ------------------------------------------------------------ first password
    def first_step_shown(self):
        """The first-password step is on the screen: desk's panel, 412 x 254
        in the middle (users.h user_bounds), with its double frame and the
        striped title bar (first_password.h user_frame)."""
        try:
            img = self.screen(ppm=f"{self.out}/step.ppm")
        except RuntimeError:
            return False
        w, h, _ = img
        x0, y0 = (w - 412) // 2, (h - 254) // 2
        if x0 < 0 or y0 < 0:
            return False
        stripes = all(dark(img, x0 + 12, x0 + 60, y, y + 1) == 48 for y in range(y0 + 9, y0 + 21, 2))
        gaps = all(dark(img, x0 + 12, x0 + 60, y, y + 1) == 0 for y in range(y0 + 10, y0 + 20, 2))
        frame = (dark(img, x0, x0 + 1, y0, y0 + 254) == 254 and dark(img, x0 + 3, x0 + 4, y0 + 3, y0 + 251) == 248
                 and dark(img, x0 + 1, x0 + 3, y0 + 30, y0 + 220) == 0)
        return stripes and gaps and frame and white(img, x0 + 10, x0 + 400, y0 + 25, y0 + 32) > .9

    def pass_first_password(self, timeout=900):
        """For a disk whose account has no password: when S49desktop says
        desk asks for it first, type TEST_PASSWORD twice into the step
        (tools/accounts/testpassword.py, docs/accounts.md "Tests"). A test
        aid only: it is what someone at the keyboard does, and it needs
        nothing on the kernel command line."""
        end = time.time() + timeout
        try:
            while time.time() < end and self.qemu.poll() is None:
                m = re.search(r"desk: desktop started for \S+( \(first it asks for a password\))?", self.log_text())
                if m:
                    break
                time.sleep(1)
            else:
                return
            if not m.group(1):
                return
            self.note(f"first-password step: typing the test password ({TEST_PASSWORD})")
            for attempt in range(4):
                if not self.wait_for(self.first_step_shown, max(0, end - time.time()), 1):
                    self.note("first-password step: not seen on the screen")
                    return
                time.sleep(1)
                # The step asks for a user name first (keep "mac"), except
                # on older disks and after an error: then no Tab.
                if attempt % 2 == 0:
                    self.key("tab", .3)
                self.type(self.step_password)
                self.key("ret", .3)
                self.type(self.step_password)
                self.key("ret", 2)
                if self.wait_for(lambda: not self.first_step_shown(), 20, 1):
                    self.note("first-password step: done")
                    return
                self.note(f"first-password step: still shown after attempt {attempt + 1}")
        except Exception as e:  # (never take the harness down from here)
            self.note(f"first-password step: {e!r}")
        finally:
            self.step_done.set()

    # ------------------------------------------------------------ pointer
    def ptr_home(self):
        for _ in range(int(max(self.sw, self.sh_) / 100) + 4): self.monitor("mouse_move -120 -120", 0.05)
        time.sleep(0.5)
        self.ptr[0] = self.ptr[1] = 0

    def ptr_to(self, x, y):
        dx, dy = x - self.ptr[0], y - self.ptr[1]
        while dx or dy:
            sx = max(-60, min(60, dx)); sy = max(-60, min(60, dy))
            self.monitor(f"mouse_move {sx} {sy}", 0.05)
            dx -= sx; dy -= sy
        self.ptr[0], self.ptr[1] = x, y
        time.sleep(0.5)

    def press(self): self.monitor("mouse_button 1", 0.3)
    def release(self): self.monitor("mouse_button 0", 0.3)

    def click(self, x, y, double=False):
        self.ptr_to(x, y)
        for _ in range(2 if double else 1):
            self.monitor("mouse_button 1", 0.05); self.monitor("mouse_button 0", 0.1)
        time.sleep(0.5)

    # ------------------------------------------------------------ the desktop
    def point_to_panel(self, name):
        """Hold the Apple menu open over a native Finder panel until release()."""
        # The whole alphabetical list, native panels included, as wm.c
        # build_panels() sorts it with the Finder desktop running.
        panels = ("Accessibility", "Appearance", "Apple Menu Options", "Date & Time",
                  "Desktop Patterns", "Displays", "Dock", "Energy Saver", "General Controls",
                  "Keyboard", "Labels", "MacBox", "Memory", "Mission Control", "Mouse",
                  "Network", "Printers", "Region", "Remote Access", "Sharing", "Snapshots",
                  "Sound", "Startup Disk", "Users", "Views")
        row = panels.index(name)
        self.ptr_to(15, 10)
        self.press()
        self.ptr_to(90, 60)
        self.ptr_to(205, 60)
        self.ptr_to(245, 60 + row * 16)

    def desk_log(self): return self.sh("cat /run/desk/desk.log")

    def windows(self):
        """{id: (title, x0, y0, w, h, closebox)} of the Mac windows still open (desk's log)"""
        log = self.desk_log()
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

    def window(self, title):
        return next((w for i, w in sorted(self.windows().items()) if w[0] == title), None)

    def front(self):
        """The front window's title: desk's stats (SIGUSR1) mark it"""
        self.sh("kill -USR1 $(ps -o pid,args | awk '$2 == \"/usr/bin/desk\" { print $1; exit }'); sleep 0.5")
        out = self.sh("grep -E 'window [0-9]+ \".*\" at .* front' /run/desk/desk.log | tail -1")
        m = re.search(r'window \d+ "(.*?)" at', out)
        return m.group(1) if m else None

    def wait_for(self, pred, timeout, every=5):
        end = time.time() + timeout
        while time.time() < end:
            r = pred()
            if r: return r
            time.sleep(every)
        return None

    def wait_log(self, log, pattern, timeout, every=3, count=1):
        end = time.time() + timeout
        while time.time() < end:
            n = self.sh(f"grep -c -E '{pattern}' {log} 2>/dev/null").strip()
            if n.isdigit() and int(n) >= count:
                return True
            time.sleep(every)
        return False

    def finish(self):
        if self.qemu.poll() is not None:
            self.cleanup()
            return
        try: self.note("== desk.log (tail):\n" + "\n".join(self.desk_log().splitlines()[-40:]))
        except Exception: pass
        try: self.monitor("quit")
        except Exception: pass
        try: self.qemu.wait(15)
        except Exception: self.qemu.kill()
        self.cleanup()

    def cleanup(self):
        for p in (self.mon, self.ser_path):
            if os.path.exists(p): os.unlink(p)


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


def leftmost_dark(img, x0, x1, y0, y1):
    """the leftmost column with a dark pixel in the area, or None"""
    w, h, px = img
    for x in range(max(x0, 0), min(x1, w)):
        for y in range(max(y0, 0), min(y1, h)):
            i = (y * w + x) * 3
            if px[i] + px[i + 1] + px[i + 2] < 200: return x
    return None


def finder_in(img, x0, y0, w):
    """The Finder's menu bar at the top of a Mac screen whose top-left is x0,y0"""
    return dark(img, x0 + 30, x0 + w - 30, y0 + 1, y0 + 2) < 40 and 40 < dark(img, x0 + 205, x0 + 260, y0 + 3, y0 + 16) < 400
