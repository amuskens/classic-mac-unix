#!/usr/bin/env python3
"""Boot steps (rcS.log) of a root on disk, in QEMU q800, twice from one disk.

  python3 tools/overnight/qemu-boot-steps.py --initrd IMG.cpio.gz \\
      [--overlay-rev REV | --overlay-tree] --out out/DIR [--icount 8] [--ram 20]

Makes an ext2 root (as scripts/make-hda.sh does, without the Mac
partitions) from an initramfs, with the boot scripts of git revision REV
(--overlay-rev) or of this worktree (--overlay-tree) put over it:
rootfs/init, rootfs/etc/init.d/*, rootfs/usr/sbin/mac-localtime,
rootfs/usr/share/copland/*. /etc/boot-cmdline is the line QEMU passes, so
rcS checks it as on a real disk; accounts without a password get the
test password (tools/accounts/testpassword.py) and e2fsck is
out/e2fsck/e2fsck (--e2fsck). The kernel boots that root with
"root=/dev/sda ro init=/init console=ttyS0 desktop rootshell".

Each boot waits for the root shell on the serial console, waits until
desk has logged "running", saves rcS.log, the desk log's first lines and
the kernel's init lines, then powers off through init (the shutdown
script remounts / read-only, so the next boot finds it clean). Boot 1 is
a card's first boot; boot 2 has what boot 1 left (swap file, kept card
report, ROM checksum).

--forks adds "forks=N" (/proc/stat's processes counter, read with the
shell's read) to every rcS.log line, in both variants alike: the number
of programs each step started is the cost that matters on a 16 MHz IIcx,
where each one takes about 0.4 s. QEMU's times are not a real Mac's;
--icount 8 (about 4 MIPS, 68030 class) only makes them independent of
the host's load.
"""
import argparse, gzip, os, re, shutil, socket, subprocess, sys, tempfile, time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "accounts"))
from testpassword import TEST_HASH, _entries  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--initrd", required=True)
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--e2fsck", default="out/e2fsck/e2fsck")
g = ap.add_mutually_exclusive_group()
g.add_argument("--overlay-rev")
g.add_argument("--overlay-tree", action="store_true")
ap.add_argument("--out", required=True)
ap.add_argument("--ram", type=int, default=20)
ap.add_argument("--icount", type=int)
ap.add_argument("--boots", type=int, default=2)
ap.add_argument("--forks", action="store_true")
ap.add_argument("--root-mb", type=int, default=96)
ap.add_argument("--timeout", type=float, default=1800)
ap.add_argument("--dirty", action="store_true", help="mark the new root not cleanly unmounted (ext2 state 0), "
                "as a power cut leaves it: /init must run e2fsck -p")
a = ap.parse_args()
os.chdir(ROOT)
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
CMDLINE = "root=/dev/sda ro init=/init console=ttyS0 desktop rootshell"
PATHS = ["rootfs/init", "rootfs/etc/init.d", "rootfs/usr/sbin/mac-localtime", "rootfs/usr/share/copland"]


def overlay(dst):
    """The boot scripts of the revision or the worktree, below dst"""
    if a.overlay_rev:
        tar = subprocess.run(["git", "archive", a.overlay_rev] + PATHS, check=True, capture_output=True).stdout
        subprocess.run(["tar", "-x", "-C", dst], input=tar, check=True)
    elif a.overlay_tree:
        for p in PATHS:
            d = os.path.join(dst, p)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            (shutil.copytree if os.path.isdir(p) else shutil.copy2)(p, d)
    rcs = os.path.join(dst, "rootfs/etc/init.d/rcS")
    if a.forks and os.path.exists(rcs):
        s = open(rcs).read()
        old = 'echo "$rcs_up $*" >> "$rcs_log"'
        assert old in s, "rcS: no rcs_note line to instrument"
        s = s.replace(old, 'rcs_p=; while read -r rcs_a rcs_b rcs_c; do [ "$rcs_a" = processes ] && { rcs_p=$rcs_b; break; }; '
                           'done < /proc/stat; echo "$rcs_up $* forks=$rcs_p" >> "$rcs_log"')
        open(rcs, "w").write(s)


def make_disk(path):
    work = tempfile.mkdtemp(prefix="bootsteps-", dir=OUT)
    try:
        ov = os.path.join(work, "ov")
        os.makedirs(ov)
        overlay(ov)
        data = gzip.decompress(open(a.initrd, "rb").read())
        for name, mode, uid, gid, content in _entries(data):
            if name.lstrip("./") == "etc/shadow":
                lines = []
                for line in content.decode().splitlines():
                    f = line.split(":")
                    if len(f) > 1 and f[0] and f[1] == "":
                        f[1] = TEST_HASH
                    lines.append(":".join(f))
                open(os.path.join(work, "shadow"), "w").write("\n".join(lines) + "\n")
                break
        open(os.path.join(work, "cmdline"), "w").write(CMDLINE + "\n")
        shutil.copy(a.initrd, os.path.join(work, "in.cpio.gz"))
        shutil.copy(a.e2fsck, os.path.join(work, "e2fsck"))
        script = f"""set -e
apk add -q e2fsprogs > /dev/null
mkdir /r && cd /r && gzip -dc /w/in.cpio.gz | cpio -idm 2> /dev/null
[ ! -d /w/ov/rootfs ] || cp -R /w/ov/rootfs/. /r/
install -m 0640 -o 0 -g 0 /w/shadow /r/etc/shadow
install -m 0644 -o 0 -g 0 /w/cmdline /r/etc/boot-cmdline
install -m 0755 -o 0 -g 0 /w/e2fsck /r/sbin/e2fsck
chown -R 0:0 /r/init /r/etc/init.d /r/usr/sbin/mac-localtime /r/usr/share/copland
mke2fs -q -t ext2 -b 1024 -m 0 -L aux68root -d /r /w/root.img {a.root_mb}M
""" + ("""apk add -q e2fsprogs-extra > /dev/null
debugfs -w -R "ssv state 0" /w/root.img
""" if a.dirty else "")
        subprocess.run(["docker", "run", "--rm", "-i", "-v", f"{work}:/w", "alpine", "sh", "-s"],
                       input=script.encode(), check=True)
        shutil.move(os.path.join(work, "root.img"), path)
    finally:
        shutil.rmtree(work, ignore_errors=True)


def boot(disk, n):
    q = subprocess.Popen(
        ["qemu-system-m68k", "-audio", "none", "-M", "q800", "-m", str(a.ram), "-kernel", a.kernel,
         "-append", CMDLINE, "-display", "none", "-serial", "stdio", "-g", "640x480x8",
         "-monitor", "none", "-nic", "user,model=dp83932",
         "-drive", f"file={disk},format=raw,if=none,id=root", "-device", "scsi-hd,drive=root,scsi-id=0"]
        + (["-icount", f"shift={a.icount}"] if a.icount is not None else []),
        stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, bufsize=0)
    os.set_blocking(q.stdout.fileno(), False)
    log = open(f"{OUT}/serial-{n}.log", "wb")
    buf = [b""]

    def until(marker, timeout):
        end = time.time() + timeout
        while time.time() < end:
            try:
                c = q.stdout.read(4096)
            except BlockingIOError:
                c = None
            if c:
                log.write(c); log.flush()
                buf[0] += c
                i = buf[0].find(marker)
                if i >= 0:
                    out = buf[0][:i]
                    buf[0] = buf[0][i + len(marker):]
                    return out
            elif q.poll() is not None:
                return None
            else:
                time.sleep(0.05)
        return None

    def sh(cmd, timeout=600):
        # (the end marker as the command line is typed, '@@"D"@@', never
        # matches the one echo prints: the console echoes the line, and
        # wraps it at 80 columns)
        q.stdin.write(cmd.encode() + b'; echo @@"D"@@\n')
        out = until(b"@@D@@", timeout)
        if out is None:
            return None
        out = out.decode(errors="replace").replace("\r", "")
        return out.split('@@"D"@@\n', 1)[-1]

    t0 = time.time()
    ok = until(b"# ", a.timeout) is not None
    res = {"wall_prompt_s": round(time.time() - t0, 1)}
    if ok:
        # desk "running": its socket is up and it said so in its log
        sh("i=0; while ! grep -q 'running, socket' /run/desk/desk.log 2>/dev/null && [ $i -lt 600 ]; do sleep 1; i=$((i+1)); done", 900)
        res["rcS.log"] = sh("cat /var/log/rcS.log")
        res["desk.log"] = sh("head -40 /run/desk/desk.log")
        res["kernel"] = sh("dmesg | grep -E 'Run /init|EXT2-fs|Adding .*swap'")
        res["uptime"] = sh("cat /proc/uptime")
        res["swaps"] = sh("cat /proc/swaps")
        res["cache"] = sh("ls -la /var/lib/copland/; cat /var/lib/copland/machine.txt")
        q.stdin.write(b"poweroff\n")
    try:
        q.wait(600)
    except subprocess.TimeoutExpired:
        q.kill()
    log.close()
    serial = open(f"{OUT}/serial-{n}.log", "rb").read().decode(errors="replace")
    res["init_lines"] = "\n".join(l for l in serial.splitlines() if l.startswith("init:"))
    res["clean_shutdown"] = "read-only (clean)" in serial
    res["e2fsck"] = "\n".join(l for l in serial.splitlines() if "aux68root" in l or "e2fsck" in l)
    return ok, res


disk = f"{OUT}/root.img"
make_disk(disk)
rc = 0
with open(f"{OUT}/report.txt", "w") as rep:
    rep.write(f"initrd {a.initrd}\nkernel {a.kernel}\noverlay {a.overlay_rev or ('worktree' if a.overlay_tree else 'none')}\n"
              f"ram {a.ram} MB, icount {a.icount}, cmdline {CMDLINE}\n")
    for n in range(1, a.boots + 1):
        ok, res = boot(disk, n)
        rep.write(f"\n===== boot {n}: {'prompt' if ok else 'NO PROMPT'}\n")
        for k, v in res.items():
            rep.write(f"--- {k}\n{v}\n")
        rep.flush()
        print(f"boot {n}: {'ok' if ok else 'no prompt'}; {res.get('wall_prompt_s')} s to the prompt; "
              f"clean shutdown {res.get('clean_shutdown')}", flush=True)
        if not ok:
            rc = 1
            break
os.unlink(disk)
print(f"report: {OUT}/report.txt")
sys.exit(rc)
