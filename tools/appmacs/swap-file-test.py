"""The swap file of the small memory tier (S07swap, docs/low-ram.md) over
three boots of one disk in QEMU q800.

  python3 tools/appmacs/swap-file-test.py ROOT.ext2 [--kernel K] [--ram 20]
      [--icount 8] [--disk-kbps 256] [--fg S] [--kill-after S]
      [--cut kill|poweroff] [--staged] [--out DIR]

ROOT.ext2 is an ext2 root with /etc/rootshell (a root shell on the serial
console) whose /etc/macbox/bootvol is not /dev/copland-boot (/init then
takes root=/dev/sda as it is); it is copied first and only the copy is
written. --ram 20 gives the IIcx's tier, "small", with a 16 MB swap file.

Without --staged (the file is made on the Mac):
  1. first boot (COPLAND_SWAP_FG=--fg on the command line, if given): cut
     --kill-after seconds after S05machine's line, before the file is
     finished: QEMU killed (a power cut), or with --cut poweroff a clean
     shutdown while the background dd runs.
  2. the same disk (after the reboot of /init's e2fsck, if any): S07swap
     says it goes on with the part file, and the swap file is made and on.
  3. the same disk: the finished file is only swapon'd (same inode).
With --staged (the image brings swapfile.new, scripts/make-hda.sh SWAP_MB):
  1. first boot: no dd, only mkswap; the swap file is on before rcS ends.
  2. the same disk: reused.

--icount 8 makes the 68040 about 3.9 MIPS (256 ns an instruction); with
sleep=off the guest's clock jumps while it waits for the disk, so its 15 s
in the foreground pass sooner than on the host (--icount "" for none).
--disk-kbps throttles QEMU's writes, so the dd takes long enough to be
cut. Neither says anything about a IIcx's polled 5380.
"""
import argparse
import os
import re
import shutil
import socket
import subprocess
import threading
import time

ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
ap.add_argument("root")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--ram", type=int, default=20)
ap.add_argument("--icount", default="8")
ap.add_argument("--kill-after", type=float, default=20,
                help="host seconds after S05machine's line (just before S07swap) to cut the first boot")
ap.add_argument("--fg", type=int, help="COPLAND_SWAP_FG for the first boot (seconds S07swap writes in the foreground)")
ap.add_argument("--cut", choices=("kill", "poweroff"), default="kill",
                help="end the first boot with a power cut (kill QEMU) or a clean poweroff")
ap.add_argument("--staged", action="store_true")
ap.add_argument("--disk-kbps", type=int, default=256,
                help="QEMU write throttle in KB/s (0: none); a polled 5380 is slow, QEMU's ESP is not")
ap.add_argument("--out", default="out/swap-file-test")
args = ap.parse_args()
out = os.path.abspath(args.out)
os.makedirs(out, exist_ok=True)
disk = os.path.join(out, "disk.ext2")
subprocess.run(["cp", "-c", args.root, disk]) if os.uname().sysname == "Darwin" else None
if not os.path.exists(disk):
    shutil.copyfile(args.root, disk)
report = open(os.path.join(out, "report.txt"), "w")
results = []


def note(t):
    print(t, flush=True)
    report.write(t + "\n")
    report.flush()


def step(name, ok, detail=""):
    results.append(ok)
    note(f"{'PASS' if ok else 'FAIL'}: {name}{' - ' + detail if detail else ''}")


class Boot:
    def __init__(self, n, extra=""):
        self.log = os.path.join(out, f"serial-{n}.log")
        self.sock = f"/tmp/swaptest-{os.getpid()}-{n}.sock"
        for p in (self.log, self.sock):
            if os.path.exists(p):
                os.unlink(p)
        cmd = ["qemu-system-m68k", "-M", "q800", "-m", str(args.ram), "-kernel", args.kernel,
               "-append", "root=/dev/sda ro init=/init console=ttyS0 rootshell" + extra,
               "-display", "none", "-audio", "none", "-nic", "none",
               "-chardev", f"socket,id=s0,path={self.sock},server=on,wait=off,logfile={self.log}",
               "-serial", "chardev:s0",
               "-drive", f"file={disk},format=raw,if=none,id=d0", "-device", "scsi-hd,drive=d0,scsi-id=0"]
        if args.disk_kbps:
            cmd[cmd.index(f"file={disk},format=raw,if=none,id=d0")] += f",throttling.bps-write={args.disk_kbps * 1024}"
        if args.icount:
            cmd += ["-icount", f"shift={args.icount},sleep=off"]
        note(f"== boot {n}: {' '.join(cmd)}")
        self.t0 = time.time()
        self.q = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=open(self.log + ".qemu", "wb"),
                                  stderr=subprocess.STDOUT)
        self.s = None

    def text(self):
        try:
            with open(self.log, "rb") as f:
                return f.read().decode(errors="replace").replace("\r", "")
        except OSError:
            return ""

    def wait(self, pattern, timeout):
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(pattern, self.text())
            if m:
                return m
            if self.q.poll() is not None:
                return None
            time.sleep(0.5)
        return None

    def sh(self, cmd, timeout=120):
        if self.s is None:
            self.s = socket.socket(socket.AF_UNIX)
            self.s.connect(self.sock)

            def drain(sk):
                while True:
                    try:
                        if not sk.recv(65536):
                            break
                    except OSError:
                        break
            threading.Thread(target=drain, args=(self.s,), daemon=True).start()
        tag = f"@@{time.time_ns() % 10**9}"
        start = len(self.text())
        self.s.sendall(f"echo {tag}B; {cmd}; echo {tag}E\n".encode())
        m = None
        end = time.time() + timeout
        while time.time() < end and not m:
            m = re.search(re.escape(tag) + r"B\n(.*?)" + re.escape(tag) + "E", self.text()[start:], re.S)
            time.sleep(0.5)
        return m.group(1) if m else ""

    def kill(self):
        self.q.kill()
        self.q.wait()

    def stop(self):
        # a clean shutdown: the shutdown script stops the writer, swapoff, read-only root
        if self.q.poll() is None:
            try:
                self.s.sendall(b"poweroff\n")
            except Exception:
                pass
            try:
                self.q.wait(300)
            except subprocess.TimeoutExpired:
                self.kill()


def start(n, extra=""):
    """A boot; again if /init's e2fsck repaired the root and rebooted (QEMU
    q800 ends on a reboot), as after a power cut."""
    b = Boot(n, extra)
    while b.wait(r"rcS: starting|init: e2fsck repaired the mounted root filesystem; rebooting", 1200) and \
            "rebooting" in b.text() and "rcS: starting" not in b.text():
        b.q.wait(60)
        note(f"   e2fsck repaired the root and rebooted: " + " | ".join(
            l.strip() for l in b.text().splitlines() if l.startswith("aux68root:")))
        n = f"{n}b"
        b = Boot(n, extra)
    return b


def swap_lines(t):
    return "\n".join(l.strip() for l in t.splitlines() if "swap" in l.lower() and "@@" not in l)


def times(t):
    """Guest uptime when the root went read-write and when the swap went on."""
    rw = re.search(r"\[\s*(\d+\.\d+)\] ext2 filesystem being remounted", t)
    on = re.search(r"\[\s*(\d+\.\d+)\] Adding \d+k swap on /var/lib/copland/swapfile", t)
    return f"root read-write at {rw.group(1) if rw else '?'} s, swap on at {on.group(1) if on else '?'} s (guest uptime)"


STATE = "cat /proc/swaps; ls -li /var/lib/copland/ | grep swap; dmesg | grep -i swap"
try:
    if args.staged:
        b = Boot(1)
        ok = b.wait(r"swap: 16 MB \(/var/lib/copland/swapfile, made\)", 900)
        step("first boot: the staged file is mkswap'd and on in the foreground", ok, swap_lines(b.text()))
        step("no dd: nothing written in the foreground or background", "going on" not in b.text() and "background" not in b.text())
        b.wait(r"rcS: done", 300)
        time.sleep(3)
        st = b.sh(STATE)
        note(st)
        note("   " + times(b.text()))
        step("swap on after rcS", "/var/lib/copland/swapfile" in st.split("\n")[1] if "\n" in st else False)
        ino = re.search(r"^\s*(\d+) .*swapfile$", st, re.M)
        b.stop()
        b = Boot(2)
        ok = b.wait(r"swap: 16 MB \(/var/lib/copland/swapfile\)\n", 900)
        step("second boot: the finished file is reused", ok, swap_lines(b.text()))
        b.wait(r"rcS: done", 300)
        time.sleep(3)
        st = b.sh(STATE)
        note(st)
        ino2 = re.search(r"^\s*(\d+) .*swapfile$", st, re.M)
        step("same inode, on", ino and ino2 and ino.group(1) == ino2.group(1) and "swapfile" in st.split("\n")[1])
        b.stop()
    else:
        b = Boot(1, f" COPLAND_SWAP_FG={args.fg}" if args.fg is not None else "")
        assert b.wait(r"machine: ", 1200), "no S05machine line"
        t = time.time()
        m = b.wait(r"swap: 16 MB \(/var/lib/copland/swapfile, made\)", args.kill_after)
        bg = re.search(r"swap: (\d+) of 16 MB written, the rest in the background", b.text())
        if args.cut == "poweroff":
            b.wait(r"rcS: done", 600)
            time.sleep(2)
            note("   before poweroff: " + b.sh("cat /run/copland/swap.pid; pidof dd; ls -l /var/lib/copland/swapfile.new").strip().replace("\n", " | "))
            b.stop()
            note("   shutdown: " + " | ".join(l.strip() for l in b.text()[-4000:].splitlines() if "shutdown" in l or "read-only" in l))
            step("clean shutdown with the writer running: the root went read-only", "/ is read-only (clean)" in b.text())
        else:
            b.kill()
        note(f"   first boot ended ({args.cut}) {time.time() - t:.0f} s after S05machine's line; S07swap had said: "
             + (swap_lines(b.text()) or "nothing yet (still in its foreground part)"))
        step("first boot: cut before the swap file was finished", not m)
        b = start(2)
        m2 = b.wait(r"swap: 16 MB \(/var/lib/copland/swapfile, made\)|the rest in the background|swap: none", 1200)
        m = re.search(r"swap: going on with the swap file at (\d+) of 16 MB", b.text())
        step("second boot: goes on with the part file", m and (not bg or int(m.group(1)) >= int(bg.group(1))),
             m.group(0) if m else swap_lines(b.text()))
        note("   " + (m2.group(0) if m2 else "?"))
        b.wait(r"rcS: done", 600)
        time.sleep(3)
        st = ""
        for _ in range(120):
            st = b.sh(STATE)
            if re.search(r"^/var/lib/copland/swapfile ", st, re.M):
                break
            time.sleep(10)
        note(st)
        note("   " + times(b.text()))
        step("the swap file is made and on", re.search(r"^/var/lib/copland/swapfile\s+file\s+\d+", st, re.M))
        ino = re.search(r"^\s*(\d+) .*swapfile$", st, re.M)
        step("no swapfile.new left", "swapfile.new" not in st)
        b.stop()
        note("   boot 2 shut down: " + " | ".join(l.strip() for l in b.text()[-4000:].splitlines() if "shutdown" in l or "read-only" in l))
        b = start(3)
        ok = b.wait(r"swap: 16 MB \(/var/lib/copland/swapfile\)\n", 1200)
        step("third boot: the finished file is reused", ok, swap_lines(b.text()))
        b.wait(r"rcS: done", 600)
        time.sleep(3)
        st = b.sh(STATE)
        note(st)
        note("   " + times(b.text()))
        ino2 = re.search(r"^\s*(\d+) .*swapfile$", st, re.M)
        step("same inode, on, nothing written again", ino and ino2 and ino.group(1) == ino2.group(1)
             and re.search(r"^/var/lib/copland/swapfile ", st, re.M) and "going on" not in b.text())
        b.stop()
finally:
    for p in subprocess.run(["pgrep", "-f", f"swaptest-{os.getpid()}-"], capture_output=True, text=True).stdout.split():
        subprocess.run(["kill", p])
note(f"{sum(1 for r in results if r)} of {len(results)} passed")
raise SystemExit(0 if results and all(results) else 1)
