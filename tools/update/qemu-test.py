#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""copland-update in QEMU q800 with two Copland slots on one SCSI bus
(docs/update-client.md, "Tested"): a signed repository on a local HTTP
server that drops connections and answers slowly, an install into the
other slot, a trial boot that is not committed and falls back, a second
install that is committed.

Boots with -kernel, not the Mac ROM: the "ROM" here is this script, which
starts the disk that PRAM names. What the real ROM does with a hidden slot
is in docs/wifi-update.md ("Two Copland disks on one bus"). No Apple
software: the Mac OS partitions are empty HFS volumes with a blessed empty
folder, the driver partition is zeros.

  python3 tools/update/qemu-test.py [--inputs DIR] [--ram MB] [--out DIR]

DIR holds vmlinux (CONFIG_NVRAM=y), initramfs.cpio.gz and e2fsck from a
scripts/build.sh run; this branch's client files are laid over them.
"""
import argparse
import hashlib
import os
import re
import shutil
import socket
import struct
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import importlib.util  # noqa: E402
spec = importlib.util.spec_from_file_location("trepo", HERE / "test-repo.py")
trepo = importlib.util.module_from_spec(spec)
spec.loader.exec_module(trepo)

failures = []


def step(name, ok, detail=""):
    print(f"{'ok  ' if ok else 'FAIL'} {name}{(': ' + detail[-600:]) if detail and not ok else ''}", flush=True)
    if not ok:
        failures.append(name)
    return ok


def run(cmd, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    if r.returncode:
        print(r.stdout[-2000:], r.stderr[-2000:])
        raise SystemExit(f"failed: {' '.join(map(str, cmd))}")
    return r.stdout


LABELS = {"A": "Copland-aaaaaaaaaaaaaaaa", "B": "Copland-bbbbbbbbbbbbbbbb", "N": "Copland-nnnnnnnnnnnnnnnn"}


def cmdline(label):
    return f"root=PARTLABEL={label} rootfstype=ext2 ro rootwait init=/init console=ttyS0 rootshell"


ROOT_SCRIPT = r'''
set -e
command -v mke2fs >/dev/null || { apt-get update -qq && apt-get install -y -qq e2fsprogs; } >/dev/null 2>&1
mkdir /r && cd /r && gzip -dc /w/initramfs.cpio.gz | cpio -idm --quiet
mkdir -p proc sys dev tmp run mnt root var/log
cp -a /w/overlay/. /r/
printf '%s\n' "$CMDLINE" > etc/boot-cmdline
echo /dev/copland-boot > etc/macbox/bootvol
printf "/dev/root\t/\text2\trw,noatime\t0 1\n" > etc/fstab
ln -sf /proc/mounts etc/mtab
install -d -m 0755 etc/copland
printf '%s\n' "$BUILD" > etc/copland/build
install -d -m 0755 etc/copland-update
cp /w/keys etc/copland-update/keys
echo "$REPO" > etc/copland-update/repo
echo test > etc/copland-update/channel
echo portable > etc/copland-update/profile
printf 'deadline 90\ntimeout 20\n' > etc/copland-update/conf
chmod 0644 etc/copland-update/*
chown -R 0:0 etc/copland-update usr/sbin/copland-update usr/sbin/copland-sig usr/sbin/copland-slot etc/init.d sbin/e2fsck
if [ "$SLOT" = A ]; then echo "tester:x:600:20::/home/tester:/bin/sh" >> etc/passwd; fi
if [ "$SLOT" = B ]; then
  mkdir -p usr/share/update-test var/lib/copland-update
  echo old > usr/share/update-test/obsolete
  printf 'f\t0644\t0\t0\t4\t-\tusr/share/update-test/obsolete\t\n' > var/lib/copland-update/files
fi
if [ "$SLOT" = N ]; then mkdir -p usr/share/update-test; echo new > usr/share/update-test/marker; fi
# build inside the container: a bind mount from macOS is slow to write
mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /tmp/root.ext2 80M
cp /tmp/root.ext2 /w/root-$SLOT.ext2
chown $HUID:$HGID /w/root-$SLOT.ext2
'''


def build_overlay(w, inputs):
    ov = w / "overlay"
    (ov / "usr/sbin").mkdir(parents=True)
    (ov / "etc/init.d").mkdir(parents=True)
    (ov / "sbin").mkdir(parents=True)
    shutil.copy(ROOT / "rootfs/usr/sbin/copland-update", ov / "usr/sbin/")
    for f in ("S03update", "S48volumes"):
        shutil.copy(ROOT / "rootfs/etc/init.d" / f, ov / "etc/init.d/")
    shutil.copy(inputs / "e2fsck", ov / "sbin/e2fsck")
    tools = w / "m68k"
    run(["docker", "run", "--rm", "-v", f"{ROOT}:/src:ro", "-v", f"{tools}:/o",
         "apple-linux-build", "sh", "/src/tools/update/build.sh", "--mac", "/o"])
    for t in ("copland-sig", "copland-slot"):
        shutil.copy(tools / t, ov / "usr/sbin/")
    for p in ov.rglob("*"):
        if p.is_file():
            os.chmod(p, 0o755)


def make_root(w, slot, repo_url):
    run(["docker", "run", "--rm", "-v", f"{w}:/w", "-e", f"SLOT={slot}", "-e", f"CMDLINE={cmdline(LABELS[slot])}",
         "-e", f"BUILD=update-test {slot}", "-e", f"REPO={repo_url}", "-e", f"HUID={os.getuid()}",
         "-e", f"HGID={os.getgid()}", "apple-linux-build", "sh", "-c", ROOT_SCRIPT])
    return w / f"root-{slot}.ext2"


def hfs(path, label, files, mb, bless=False):
    with open(path, "wb") as f:
        f.truncate(mb << 20)
    home = path.parent / "hfshome"
    home.mkdir(exist_ok=True)
    env = dict(os.environ, HOME=str(home))
    run(["hformat", "-l", label, path], env=env)
    run(["hmount", path], env=env)
    for name, src in files:
        run(["hcopy", "-r", src, f":{name}"], env=env)
    if bless:
        run(["hmkdir", ":System Folder"], env=env)
        run(["hattrib", "-b", ":System Folder"], env=env)
    run(["humount"], env=env)
    return path


def make_disk(w, slot, kernel):
    macos = hfs(w / f"macos-{slot}.hfs", "MacOS", [], 2, bless=True)
    boot = hfs(w / f"boot-{slot}.hfs", f"Linux Boot {LABELS[slot][8:]}", [("vmlinux", kernel)], 16)
    mac = w / f"mac-{slot}.img"
    with open(mac, "wb") as f:
        f.truncate(1 << 20)
    return trepo.assemble(w / f"{slot}.hda", [
        ("Apple_HFS", "MacOS", macos, 0),
        ("Apple_HFS", "Linux Boot", boot, 0),
        ("Apple_UNIX_SVR2", LABELS[slot], w / f"root-{slot}.ext2", 0),
        ("Linux_macbox", "Mac", mac, 0),
    ])


def drivers(hda):
    with open(hda, "rb") as f:
        return struct.unpack(">H", f.read(18)[16:18])[0]


def pram_id(pram):
    b = Path(pram).read_bytes()[0x78:0x7c]
    if b[:2] != b"\xff\xff":
        return None
    return 0xffdf - struct.unpack(">H", b[2:])[0]


def boot_vmlinux(hda, w):
    import ext2read
    with open(hda, "rb") as f:
        p = next(x for x in ext2read.partitions(f) if x["name"].startswith("Linux Boot"))
        f.seek(p["start"] * 512)
        (w / "peek.hfs").write_bytes(f.read(p["blocks"] * 512))
    home = w / "hfshome"
    env = dict(os.environ, HOME=str(home))
    run(["hmount", w / "peek.hfs"], env=env)
    run(["hcopy", "-r", ":vmlinux", w / "peek-vmlinux"], env=env)
    run(["humount"], env=env)
    return hashlib.sha256((w / "peek-vmlinux").read_bytes()).hexdigest()


class Mac:
    """One QEMU boot. The disk at the SCSI ID PRAM names is the root."""

    def __init__(self, w, disks, pram, kernel, ram, name):
        self.w, self.log = w, w / f"serial-{name}.log"
        pid = pram_id(pram)
        if pid not in disks:
            raise SystemExit(f"PRAM names SCSI ID {pid}, which has no disk")
        self.root_id = pid
        label = disks[pid][1]
        self.sock = str(w / f"s-{name}.sock")
        args = ["qemu-system-m68k", "-M", "q800", "-m", str(ram), "-kernel", kernel,
                "-append", cmdline(label), "-display", "none", "-no-reboot",
                "-chardev", f"socket,id=s0,path={self.sock},server=on,wait=off,logfile={self.log}",
                "-serial", "chardev:s0", "-nic", "user,model=dp83932",
                "-drive", f"file={pram},format=raw,if=mtd"]
        for i, (img, _) in sorted(disks.items()):
            args += ["-drive", f"file={img},format=raw,if=none,id=d{i}", "-device", f"scsi-hd,drive=d{i},scsi-id={i}"]
        self.p = subprocess.Popen(args, stdout=subprocess.DEVNULL, stderr=open(w / f"qemu-{name}.err", "w"))
        for _ in range(100):
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(self.sock)
                break
            except OSError:
                time.sleep(0.1)
        self.s.settimeout(0.5)
        self.buf = ""

    def read(self):
        try:
            d = self.s.recv(65536)
            if d:
                self.buf += d.decode("latin-1")
            return bool(d)
        except socket.timeout:
            return False
        except OSError:
            return False

    def wait(self, pattern, timeout, start=0):
        end = time.time() + timeout
        while time.time() < end:
            m = re.search(pattern, self.buf[start:])
            if m:
                return m
            if self.p.poll() is not None and not self.read():
                return None
            self.read()
        return None

    def ready(self, timeout=900):
        end = time.time() + timeout
        while time.time() < end:
            if not self.wait(r"rcS: done", 5):
                if self.p.poll() is not None:
                    return False
                continue
            self.s.sendall(b"\necho READY-$((6*7))\n")
            if self.wait(r"READY-42", 20):
                return True
        return False

    def sh(self, cmd, timeout=600):
        start = len(self.buf)
        self.s.sendall((cmd + '; echo "@@RC=$?@@"\n').encode())
        m = self.wait(r"@@RC=(\d+)@@", timeout, start)
        out = self.buf[start:start + (m.start() if m else len(self.buf))]
        return (int(m.group(1)) if m else None), out

    def gone(self, timeout):
        try:
            self.p.wait(timeout)
            return True
        except subprocess.TimeoutExpired:
            return False

    def kill(self):
        if self.p.poll() is None:
            self.p.kill()
            self.p.wait()


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--inputs", type=Path, default=ROOT / "out/qemu-inputs")
    ap.add_argument("--out", type=Path, default=ROOT / "out/update-qemu")
    ap.add_argument("--ram", type=int, default=32)
    ap.add_argument("--drop-every", type=int, default=300000)
    ap.add_argument("--delay", type=float, default=1.0)
    a = ap.parse_args()
    w = a.out.resolve()
    shutil.rmtree(w, ignore_errors=True)
    w.mkdir(parents=True)
    inputs = a.inputs.resolve()
    shutil.copy(inputs / "initramfs.cpio.gz", w / "initramfs.cpio.gz")
    kernel = str(inputs / "vmlinux")
    port = 18000 + os.getpid() % 1000
    url = f"http://10.0.2.2:{port}"

    # keys, slots, the new build and its repository
    T = [sys.executable, "-I", str(HERE / "copland-repo")]
    run([*T, "keygen", w / "keydir", "test"])
    shutil.copy(w / "keydir/test.pub", w / "keys")      # the pinned keyring
    build_overlay(w, inputs)
    for s in "ABN":
        make_root(w, s, url)
    newk = w / "vmlinux-new"
    newk.write_bytes(Path(kernel).read_bytes() + b"\0" * 4096)
    disks = {"A": make_disk(w, "A", kernel), "B": make_disk(w, "B", kernel), "N": make_disk(w, "N", newk)}
    R = w / "repo"
    run([*T, "init", R])
    run([*T, "channel", R, "test", "--profile", "portable"])
    print(run([*T, "add-system", R, "--channel", "test", "--image", disks["N"],
               "--kernel-config", inputs / "kernel.config"]).strip())
    run([*T, "publish", R, "--channel", "test", "--key", w / "keydir/test.sec"])
    # a copy whose root object is damaged (same size)
    bad = w / "repo-bad"
    shutil.copytree(R, bad)
    idx = (R / "channels/test/index").read_text()
    man_sha = next(l.split()[2] for l in idx.splitlines() if l.startswith("system "))
    man = (R / "objects/sha256" / man_sha[:2] / man_sha).read_text()
    root_sha = next(l.split()[2] for l in man.splitlines() if l.startswith("part root "))
    victim = bad / "objects/sha256" / root_sha[:2] / root_sha
    data = bytearray(victim.read_bytes()); data[len(data) // 2] ^= 0x55
    victim.write_bytes(bytes(data))

    def serve(repo):
        return subprocess.Popen([sys.executable, str(HERE / "serve.py"), str(repo), "--port", str(port),
                                 "--drop-every", str(a.drop_every), "--delay", str(a.delay),
                                 "--log", str(w / "http.log")], stdout=subprocess.DEVNULL)

    pram = w / "test.pram"
    data = bytearray(range(256))
    data[12:16] = b"NuMc"
    data[0x78:0x7c] = bytes.fromhex("ffffffdf")      # SCSI ID 0
    pram.write_bytes(bytes(data))
    bus = {0: (disks["A"], LABELS["A"]), 3: (disks["B"], LABELS["B"])}
    new_kernel_sha = hashlib.sha256(newk.read_bytes()).hexdigest()
    srv = serve(bad)
    time.sleep(1)
    try:
        # ---- boot 1: A. A damaged object is refused, then the install
        m = Mac(w, bus, pram, kernel, a.ram, "1")
        step("boot 1 from SCSI ID 0 (slot A)", m.ready(), m.buf[-1500:])
        rc, out = m.sh("copland-update status")
        step("status names both slots", rc == 0 and LABELS["B"] in out and "shown" in out, out)
        rc, out = m.sh("copland-update fetch", timeout=1800)
        step("a damaged root object is refused", rc != 0 and "SHA-256 differs" in out, out)
        rc, out = m.sh("copland-slot list")
        step("the other slot was not touched", rc == 0 and re.search(r"3 sd\w 1 5 " + LABELS["B"], out) is not None, out)
        srv.terminate(); srv.wait()
        srv = serve(R)
        time.sleep(1)
        t0 = time.time()
        rc, out = m.sh("copland-update install", timeout=3600)
        step("install into slot B", rc == 0 and "checked" in out, out)
        print(f"     install took {time.time() - t0:.0f} s in QEMU under load (not a Mac figure)")
        step("downloads were continued after dropped connections", "continuing" in out, out)
        rc, out = m.sh("free -k; copland-update status")
        print("     " + out.strip().replace("\n", "\n     ")[-800:])
        m.sh("reboot")
        step("boot 1 ends", m.gone(300))
        m.kill()
        step("PRAM names SCSI ID 3", pram_id(pram) == 3)
        step("slot B is shown again", drivers(disks["A"]) == 1 and drivers(bus[3][0]) == 1)
        step("slot B's kernel is the new one", boot_vmlinux(bus[3][0], w) == new_kernel_sha)

        # ---- boot 2: B on trial, no commit: back to A after the deadline
        m = Mac(w, bus, pram, kernel, a.ram, "2")
        step("boot 2 from SCSI ID 3 (slot B, on trial)", m.ready(), m.buf[-1500:])
        step("the trial is announced", "Trial boot of slot " + LABELS["B"] in m.buf, m.buf[-2000:])
        rc, out = m.sh("cat /etc/copland/build /usr/share/update-test/marker")
        step("slot B runs the new build", rc == 0 and "update-test N" in out and "new" in out, out)
        rc, out = m.sh("[ ! -e /usr/share/update-test/obsolete ]")
        step("the file the old set had and the new one lacks is gone", rc == 0, out)
        rc, out = m.sh("grep -q '^tester:' /etc/passwd")
        step("machine state came from slot A", rc == 0, out)
        rc, out = m.sh("ls -l /usr/bin/doas")
        step("set-user-ID kept", "-rwsr-xr-x" in out, out)
        rc, out = m.sh("grep -q " + LABELS["B"] + " /etc/boot-cmdline")
        step("slot identity kept", rc == 0, out)
        rc, out = m.sh("copland-slot startup")
        step("PRAM points back at slot A during the trial", re.search(r"^0\s*$", out, re.M) is not None, out)
        step("no commit: the Mac restarts by itself", m.gone(400), m.buf[-1000:])
        m.kill()
        step("PRAM names SCSI ID 0 after the failed trial", pram_id(pram) == 0)

        # ---- boot 3: A again: hides B; install again
        m = Mac(w, bus, pram, kernel, a.ram, "3")
        step("boot 3 from SCSI ID 0 (slot A)", m.ready(), m.buf[-1500:])
        step("slot A hides the slot that failed its trial", "failed its trial; hidden" in m.buf, m.buf[-2000:])
        rc, out = m.sh("copland-slot list")
        step("slot B's driver count is zero", re.search(r"3 sd\w 0 5 " + LABELS["B"], out) is not None, out)
        rc, out = m.sh("copland-update install", timeout=3600)
        step("install again into the hidden slot", rc == 0 and "checked" in out, out)
        m.sh("reboot")
        m.gone(300); m.kill()

        # ---- boot 4: B on trial, committed
        m = Mac(w, bus, pram, kernel, a.ram, "4")
        step("boot 4 from SCSI ID 3 (slot B, on trial)", m.ready(), m.buf[-1500:])
        rc, out = m.sh("copland-update commit; copland-slot startup; cat /var/lib/copland-update/current")
        step("commit", rc == 0 and "is committed (counter 1)" in out and re.search(r"^3\s*$", out, re.M), out)
        time.sleep(100)       # past the deadline
        step("no restart after the commit", m.p.poll() is None)
        m.sh("reboot")
        m.gone(300); m.kill()

        # ---- boot 5: B is the committed slot
        m = Mac(w, bus, pram, kernel, a.ram, "5")
        step("boot 5 from SCSI ID 3 (slot B, committed)", m.ready(), m.buf[-1500:])
        step("no trial this time", "Trial boot" not in m.buf)
        rc, out = m.sh("copland-update check")
        step("up to date", rc == 0 and "up to date" in out, out)
        m.sh("poweroff")
        m.gone(120); m.kill()
    finally:
        srv.terminate()
        try:
            m.kill()
        except Exception:
            pass
    print(f"logs in {w}")
    print(f"{len(failures)} failures" if failures else "all passed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
