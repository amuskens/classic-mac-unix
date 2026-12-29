#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Host test of the update repository (docs/update-repo.md): Ed25519
against RFC 8032 (and OpenSSL when it has Ed25519), a repository made from
a small synthetic Copland image, and every way the client's "accept" must
refuse an index. Needs cc, hfsutils and mke2fs (Homebrew e2fsprogs or
Debian e2fsprogs). No ROM, no Mac OS: the image holds only made-up files.

  python3 tools/update/test-repo.py [--keep]
"""
import gzip
import hashlib
import os
import shutil
import struct
import subprocess
import sys
import tarfile
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
TOOL = [sys.executable, "-I", str(HERE / "copland-repo")]
SIG = str(ROOT / "out/update/copland-sig")
failures = []


def step(name, ok, detail=""):
    print(f"{'ok  ' if ok else 'FAIL'} {name}{(': ' + detail) if detail and not ok else ''}")
    if not ok:
        failures.append(name)


def run(cmd, ok=True, **kw):
    r = subprocess.run([str(c) for c in cmd], capture_output=True, text=True, **kw)
    if ok and r.returncode:
        print(r.stdout, r.stderr)
        raise SystemExit(f"command failed: {' '.join(map(str, cmd))}")
    return r


def repo(*args, ok=True):
    return run([*TOOL, *args], ok=ok)


# ----------------------------------------------------------- RFC 8032

RFC8032 = [
    ("9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60",
     "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a", "",
     "e5564300c360ac729086e2cc806e828a84877f1eb8e5d974d873e065224901555fb8821590a33bacc61e39701cf9b46bd25bf5f0595bbe24655141438e7a100b"),
    ("4ccd089b28ff96da9db6c346ec114e0f5b8a319f35aba624da8cf6ed4fb8a6fb",
     "3d4017c3e843895a92b70aa74d1b7ebc9c982ccf2ec4968cc0cd55f12af4660c", "72",
     "92a009a9f0d4cab8720e820b5f642540a2b27b5416503f8fb3762223ebdb69da085ac1e43e15996e458f3613d0f11d8c387b2eaeb4302aeeb00d291612bb0c00"),
    ("c5aa8df43f9f837bedb7442f31dcb7b166d38535076f094b85ce3a2e0b4458f7",
     "fc51cd8e6218a1a38da47ed00230f0580816ed13ba3303ac5deb911548908025", "af82",
     "6291d657deec24024827e69c3abe01a30ce548a284743a445e3680d7db5ac3ac18ff9b538d16f290ae67f760984dc6594a7c15e9716ed28dc027beceea1ec40a"),
]


def openssl_ed25519():
    for exe in ("/opt/homebrew/opt/openssl@3/bin/openssl", "openssl"):
        r = subprocess.run([exe, "list", "-public-key-algorithms"], capture_output=True, text=True)
        if r.returncode == 0 and "ED25519" in r.stdout.upper():
            return exe
    return None


def test_vectors(w):
    for n, (seed, pub, msg, want) in enumerate(RFC8032, 1):
        sec = w / f"rfc{n}.sec"
        sec.write_text(f"copland-update-secret 1\nseed {seed}\n")
        m = w / f"rfc{n}.msg"
        m.write_bytes(bytes.fromhex(msg))
        got_pub = run([SIG, "pubkey", sec]).stdout.strip()
        got = run([SIG, "sign", sec, m]).stdout.split()
        step(f"RFC 8032 test {n}: public key and signature", got_pub == pub and got[2] == want,
             f"{got_pub} {got[2]}")
        ring = w / f"rfc{n}.ring"
        ring.write_text(f"key {pub} 99999999999\n")
        s = w / f"rfc{n}.sig"
        s.write_text(f"sig {pub[:16]} {want}\n")
        step(f"RFC 8032 test {n}: verify", run([SIG, "verify", ring, s, m], ok=False).returncode == 0)
        bad = bytearray(bytes.fromhex(want)); bad[5] ^= 1
        s.write_text(f"sig {pub[:16]} {bad.hex()}\n")
        step(f"RFC 8032 test {n}: a changed signature fails", run([SIG, "verify", ring, s, m], ok=False).returncode != 0)
    exe = openssl_ed25519()
    if not exe:
        print("skip OpenSSL cross-check: no OpenSSL with Ed25519")
        return
    # a key made by copland-sig, a signature checked by OpenSSL
    run([SIG, "keygen", w / "x.sec", w / "x.pub", "--days", "1"])
    seed = (w / "x.sec").read_text().split()[-1]
    der = bytes.fromhex("302e020100300506032b657004220420" + seed)
    (w / "x.der").write_bytes(der)
    msg = w / "x.msg"
    msg.write_bytes(os.urandom(3000))
    mine = run([SIG, "sign", w / "x.sec", msg]).stdout.split()[2]
    run([exe, "pkeyutl", "-sign", "-rawin", "-inkey", w / "x.der", "-keyform", "DER",
         "-in", msg, "-out", w / "x.osig"])
    step("OpenSSL makes the same Ed25519 signature", (w / "x.osig").read_bytes().hex() == mine)


# ------------------------------------------------- a synthetic image

def hfs_volume(path, label, files, mb=2):
    with open(path, "wb") as f:
        f.truncate(mb << 20)
    home = path.parent / "hfshome"
    home.mkdir(exist_ok=True)
    env = dict(os.environ, HOME=str(home))
    run(["hformat", "-l", label, path], env=env)
    run(["hmount", path], env=env)
    for name, src in files:
        run(["hcopy", "-r", src, f":{name}"], env=env)
    run(["humount"], env=env)


def ext2_volume(path, tree, label, mb=8):
    exe = shutil.which("mke2fs") or "/opt/homebrew/opt/e2fsprogs/sbin/mke2fs"
    run([exe, "-q", "-F", "-t", "ext2", "-b", "1024", "-m", "0", "-L", label, "-d", tree, path, f"{mb}M"])


def assemble(out, parts, drivers=1):
    """A minimal Apple partition map: block 0, the map, then each part
    on a 1 MB boundary. The driver partition is zeros, not Apple's."""
    entries = [("Apple_partition_map", "Apple", None, 63)]
    entries += [("Apple_Driver43", "Macintosh", None, 32)]
    entries += parts
    pos = 64
    layout = []
    for typ, name, img, blocks in entries:
        if img is not None:
            pos = (pos + 2047) // 2048 * 2048
            blocks = os.path.getsize(img) // 512
        layout.append((typ, name, img, pos if typ != "Apple_partition_map" else 1, blocks))
        if typ != "Apple_partition_map":
            pos += blocks
    total = pos
    with open(out, "wb") as f:
        f.truncate(total * 512)
        drv = layout[1]
        b0 = bytearray(512)
        b0[:2] = b"ER"
        struct.pack_into(">HI", b0, 2, 512, total)
        struct.pack_into(">H", b0, 16, drivers)
        struct.pack_into(">IHH", b0, 18, drv[3], drv[4], 1)
        f.seek(0); f.write(b0)
        for i, (typ, name, img, start, blocks) in enumerate(layout, 1):
            e = bytearray(512)
            e[:2] = b"PM"
            struct.pack_into(">III", e, 4, len(layout), start, blocks)
            e[16:16 + len(name)] = name.encode()
            e[48:48 + len(typ)] = typ.encode()
            f.seek(512 * i); f.write(e)
            if img:
                f.seek(512 * start)
                f.write(Path(img).read_bytes())
    return out


def make_tree(t, apple_volume_in_system=False):
    for d in ("bin", "sbin", "etc/copland", "etc/macbox/apps/.rsrc", "etc/remote", "usr/bin",
              "home/mac", "var/lib/macbox", "var/log", "tmp", "usr/share/desktop"):
        (t / d).mkdir(parents=True, exist_ok=True)
    (t / "bin/busybox").write_bytes(b"\x7fELF fake busybox\n" + os.urandom(20000))
    os.chmod(t / "bin/busybox", 0o755)
    os.symlink("busybox", t / "bin/sh")
    os.symlink("../../" + "x" * 80, t / "usr/bin/longlink")      # a slow symlink
    (t / "usr/bin/doas").write_bytes(b"\x7fELF fake doas\n")
    os.chmod(t / "usr/bin/doas", 0o4755)
    os.link(t / "bin/busybox", t / "sbin/init")
    (t / "etc/passwd").write_text("root:x:0:0::/root:/bin/sh\nmac:x:501:20::/home/mac:/bin/sh\n")
    (t / "etc/boot-cmdline").write_text("root=PARTLABEL=Copland-0123456789abcdef\n")
    (t / "etc/copland/build").write_text("test-build 20261229T0000Z\n")
    (t / "etc/remote/authorized_keys").write_text("ssh-ed25519 AAAA test\n")
    (t / "etc/macbox/ROM").write_bytes(b"\0" * 4096)                  # stands for the owner's ROM
    (t / "etc/macbox/apps/.rsrc/SimpleText").write_bytes(b"icon")
    vol = bytearray(4096); vol[1024:1026] = b"BD"                       # stands for a Mac OS disk
    (t / "var/lib/macbox/appbase.dsk").write_bytes(vol)
    if apple_volume_in_system:
        (t / "usr/share/desktop/extra.dsk").write_bytes(vol)
    (t / "home/mac/notes.txt").write_text("private\n")
    (t / "var/log/boots.log").write_text("boot\n")
    with open(t / "usr/bin/sparse", "wb") as f:                        # holes and indirect blocks
        f.seek(300_000); f.write(b"end")


def make_image(w, name, apple_volume_in_system=False, rom_in_initrd=False):
    t = w / f"{name}-tree"
    make_tree(t, apple_volume_in_system)
    ext2_volume(w / f"{name}.ext2", t, "aux68root")
    k = w / "vmlinux"
    k.write_bytes(b"\x7fELF fake kernel\n" + os.urandom(50000))
    pen = w / "Penguin"
    pen.write_bytes(b"fake penguin")
    cp = w / f"{name}-cpio"
    cp.mkdir()
    (cp / "init").write_text("#!/bin/sh\n")
    if rom_in_initrd:
        (cp / "etc/macbox").mkdir(parents=True)
        (cp / "etc/macbox/ROM").write_bytes(b"\0" * 64)
    lst = subprocess.run(["find", "."], cwd=cp, capture_output=True, text=True).stdout
    cpio = subprocess.run(["cpio", "-o", "-H", "newc"], cwd=cp, input=lst.encode(), capture_output=True).stdout
    (w / "initrd.gz").write_bytes(gzip.compress(cpio))
    hfs_volume(w / f"{name}-boot.hfs", "Linux Boot 0123", [("vmlinux", k), ("Penguin", pen), ("initrd.gz", w / "initrd.gz")])
    hfs_volume(w / f"{name}-macos.hfs", "MacOS", [])
    return assemble(w / f"{name}.hda", [
        ("Apple_HFS", "MacOS", w / f"{name}-macos.hfs", 0),
        ("Apple_HFS", "Linux Boot", w / f"{name}-boot.hfs", 0),
        ("Apple_UNIX_SVR2", "Copland-0123456789abcdef", w / f"{name}.ext2", 0),
    ]), k


# ------------------------------------------------------------- tests

def accept(w, idx, sigf, keys, state, channel="quadra", now=None, ok_expected=True):
    cmd = [SIG, "accept", "--keys", keys, "--channel", channel, "--state", state, idx, sigf]
    if now is not None:
        cmd[2:2] = ["--now", str(now)]
    r = run(cmd, ok=False)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def main():
    keep = "--keep" in sys.argv
    run(["sh", HERE / "build.sh", SIG])
    base = ROOT / "out"
    base.mkdir(exist_ok=True)
    w = Path(tempfile.mkdtemp(prefix="update-test.", dir=base))
    try:
        test_vectors(w)
        keys = w / "keys"
        repo("keygen", keys, "alpha")
        repo("keygen", keys, "beta")
        step("secret key is private", (keys / "alpha.sec").stat().st_mode & 0o077 == 0)
        r = repo("keygen", ROOT / "tools", "nope", ok=False)
        step("keygen refuses a folder inside the git tree", r.returncode != 0)

        hda, kernel = make_image(w, "a")
        R = w / "repo"
        repo("init", R, "--name", "test")
        repo("channel", R, "quadra", "--profile", "quadra", "--machines", "q610 q800")
        out = repo("add-system", R, "--channel", "quadra", "--image", hda).stdout
        step("add-system from an image", "system " in out, out)
        r = repo("publish", R, "--channel", "quadra", "--key", keys / "alpha.sec")
        step("publish", r.returncode == 0)
        r = repo("check", R, "--keys", keys / "alpha.pub", "--deep")
        step("check --deep passes", r.returncode == 0, r.stdout + r.stderr)

        # what the system set carries
        idx = (R / "channels/quadra/index").read_text()
        sysline = next(l for l in idx.splitlines() if l.startswith("system "))
        man = (R / "objects/sha256" / sysline.split()[2][:2] / sysline.split()[2]).read_text()
        part = {l.split()[1]: l.split() for l in man.splitlines() if l.startswith("part ")}
        obj = lambda d: R / "objects/sha256" / d[:2] / d
        names = {}
        with tarfile.open(obj(part["root"][2]), "r:gz") as tar:
            for ti in tar:
                names[ti.name] = ti
        step("root carries system files", {"bin/busybox", "usr/bin/doas", "etc/copland/build"} <= set(names))
        for p in ("etc/passwd", "etc/boot-cmdline", "etc/macbox/ROM", "var/lib/macbox/appbase.dsk",
                  "home/mac/notes.txt", "etc/remote/authorized_keys", "etc/macbox/apps/.rsrc/SimpleText",
                  "var/log/boots.log"):
            step(f"root leaves out {p}", p not in names)
        step("set-user-ID bit kept", names["usr/bin/doas"].mode == 0o4755)
        step("fast symlink", names["bin/sh"].issym() and names["bin/sh"].linkname == "busybox")
        step("slow symlink", names["usr/bin/longlink"].linkname == "../../" + "x" * 80)
        step("hard link", names["sbin/init"].islnk() or names["bin/busybox"].islnk())
        with tarfile.open(obj(part["root"][2]), "r:gz") as tar:
            data = tar.extractfile("usr/bin/sparse").read()
        step("sparse file", len(data) == 300_003 and data[-3:] == b"end" and data[:10] == bytes(10))
        k = gzip.open(obj(part["kernel"][2])).read()
        step("kernel object is the kernel", k == kernel.read_bytes() and part["kernel"][5] == hashlib.sha256(k).hexdigest())
        rows = gzip.open(obj(part["files"][2]), "rt").read().splitlines()
        row = next(r.split("\t") for r in rows if r.split("\t")[6:7] == ["bin/busybox"])
        step("file list has the SHA-256 of each file",
             row[5] == hashlib.sha256((w / "a-tree/bin/busybox").read_bytes()).hexdigest())

        # refuse Apple content
        bad, _ = make_image(w / "bad" if (w / "bad").mkdir() is None else w, "bad", apple_volume_in_system=True)
        r = repo("add-system", R, "--channel", "quadra", "--image", bad, ok=False)
        step("an HFS volume outside the local class is refused", r.returncode != 0 and "Mac OS volume" in r.stderr, r.stderr)

        # client acceptance
        pin = w / "pinned"
        pin.write_text((keys / "alpha.pub").read_text())
        st = w / "state"
        I, S = R / "channels/quadra/index", R / "channels/quadra/index.sig"
        ok, msg = accept(w, I, S, pin, st)
        step("accept a fresh index", ok, msg)
        ok, msg = accept(w, I, S, pin, st)
        step("accept the same index again", ok, msg)
        old_i, old_s = w / "old.index", w / "old.sig"
        shutil.copy(I, old_i); shutil.copy(S, old_s)
        time.sleep(1.1)
        repo("publish", R, "--channel", "quadra", "--key", keys / "alpha.sec")
        ok, msg = accept(w, I, S, pin, st)
        step("accept a newer index", ok, msg)
        ok, msg = accept(w, old_i, old_s, pin, st)
        step("refuse the older index (replay)", not ok and "replay" in msg, msg)
        ok, msg = accept(w, I, S, pin, st, channel="iicx")
        step("refuse an index for another channel", not ok and "another channel" in msg, msg)
        t = w / "t.index"
        t.write_bytes(I.read_bytes().replace(b"profile quadra", b"profile quadrb"))
        ok, msg = accept(w, t, S, pin, st)
        step("refuse a changed index", not ok and "no valid signature" in msg, msg)
        ok, msg = accept(w, I, S, pin, w / "fresh-state", now=int(time.time()) + 40 * 86400)
        step("refuse an expired index", not ok and "expired" in msg, msg)
        ok, msg = accept(w, I, S, pin, w / "clock-state", now=725846400)   # 1993
        step("accept with a clock in 1993, then remember the date", ok and "date " in (w / "clock-state").read_text(), msg)
        ok, msg = accept(w, old_i, old_s, pin, w / "clock-state", now=725846400)
        step("the remembered date and serial still refuse a replay", not ok, msg)
        other = w / "other.pub"
        other.write_text((keys / "beta.pub").read_text())
        ok, msg = accept(w, I, S, other, w / "s2")
        step("refuse an index signed by an unknown key", not ok, msg)

        # a different index with the same serial, signed by the real key
        same = w / "same.index"
        txt = I.read_text().replace("profile quadra", "profile quadra\nsummary changed")
        same.write_text(txt)
        (w / "same.sig").write_text(run([SIG, "sign", keys / "alpha.sec", same]).stdout)
        ok, msg = accept(w, same, w / "same.sig", pin, st)
        step("refuse a second index under one serial", not ok and "reuses the serial" in msg, msg)

        # key expiry
        repo("keygen", keys, "short", "--days", "1")
        pin_s = w / "pin-short"
        pin_s.write_text((keys / "short.pub").read_text())
        time.sleep(1.1)
        repo("publish", R, "--channel", "quadra", "--key", keys / "short.sec", "--days", "30")
        ok, msg = accept(w, I, S, pin_s, w / "s3", now=int(time.time()) + 2 * 86400)
        step("refuse a signature by an expired key", not ok and "expired key" in msg, msg)

        # rotation: alpha endorses beta, then beta signs alone, then alpha is revoked
        repo("endorse", R, "--channel", "quadra", keys / "beta.pub")
        time.sleep(1.1)
        repo("publish", R, "--channel", "quadra", "--key", keys / "alpha.sec")
        ok, msg = accept(w, I, S, pin, st)
        step("accept an index that carries a new key", ok and "key " in st.read_text(), msg)
        repo("revoke", R, "--channel", "quadra", (keys / "alpha.pub").read_text().split()[1][:16])
        time.sleep(1.1)
        repo("publish", R, "--channel", "quadra", "--key", keys / "beta.sec")
        ok, msg = accept(w, I, S, pin, st)
        step("accept an index signed only by the new key", ok, msg)
        step("the old key is revoked in the state", "revoke " in st.read_text())
        time.sleep(1.1)
        (w / "late.index").write_text(I.read_text().replace(I.read_text().split("serial ")[1].split()[0],
                                                             str(int(time.time()) + 100)))
        (w / "late.sig").write_text(run([SIG, "sign", keys / "alpha.sec", w / "late.index"]).stdout)
        ok, msg = accept(w, w / "late.index", w / "late.sig", pin, st)
        step("refuse a newer index signed by the revoked key", not ok and "no valid signature" in msg, msg)
        ok, msg = accept(w, I, S, pin, w / "s4")
        step("a new client with only the old pinned key cannot follow a revocation it never saw",
             not ok, msg)
        r = repo("check", R, "--keys", keys / "beta.pub")
        step("check with the new key", r.returncode == 0, r.stdout + r.stderr)

        # damage an object
        victim = obj(part["kernel"][2])
        data = bytearray(victim.read_bytes()); data[100] ^= 0xff
        victim.write_bytes(bytes(data))
        r = repo("check", R, "--keys", keys / "beta.pub", ok=False)
        step("check finds a damaged object", r.returncode != 0 and "damaged" in r.stdout, r.stdout)
        data[100] ^= 0xff
        victim.write_bytes(bytes(data))

        # packages and whole images
        pkg = w / "lua"
        pkg.write_bytes(b"\x7fELF fake lua\n")
        r = repo("add-package", R, "--channel", "quadra", "--name", "lua", "--version", "5.4.8-1",
                 "--file", pkg, "--path", "usr/bin/lua", "--summary", "Lua interpreter")
        step("add-package", r.returncode == 0, r.stderr)
        r = repo("add-package", R, "--channel", "quadra", "--name", "evil", "--version", "1",
                 "--file", pkg, "--path", "etc/passwd", ok=False)
        step("a package may not replace kept files", r.returncode != 0)
        r = repo("add-image", R, "--channel", "quadra", "--image", hda, "--name", "quadra610")
        step("add-image", r.returncode == 0, r.stderr)
        (w / "romimg").mkdir()
        romimg, _ = make_image(w / "romimg", "rom", rom_in_initrd=True)
        r = repo("add-image", R, "--channel", "quadra", "--image", romimg, "--name", "rom", ok=False)
        step("add-image refuses an initrd that holds a ROM", r.returncode != 0 and "NO_ROM" in r.stderr, r.stderr)
        time.sleep(1.1)
        repo("publish", R, "--channel", "quadra", "--key", keys / "beta.sec")
        r = repo("check", R, "--keys", keys / "beta.pub", "--deep")
        step("check --deep with a package and an image", r.returncode == 0, r.stdout + r.stderr)
        r = repo("gc", R, "--dry-run")
        step("gc", r.returncode == 0 and "would remove" in r.stdout, r.stdout)
        secrets = [p for p in R.rglob("*") if p.is_file() and b"copland-update-secret" in p.read_bytes()]
        step("no secret key in the repository folder", not secrets)
    finally:
        if keep:
            print(f"kept {w}")
        else:
            shutil.rmtree(w, ignore_errors=True)
    print(f"{len(failures)} failures" if failures else "all passed")
    sys.exit(1 if failures else 0)


if __name__ == "__main__":
    main()
