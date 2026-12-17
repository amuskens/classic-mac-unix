#!/usr/bin/env python3
"""Forged Standard File paths (sandbox review 3, docs/remote-toolbox.md).

macbox builds the Linux path that `macfile` prints and checks it, but that
check runs in the Mac's address space, so Mac code can skip it and send any
path. This test plays a hostile macbox: a fake Remote Toolbox socket that
answers `macfile open`/`save` with forged paths, and checks that mactool
itself refuses every one that is not a plain file in the shared folder.

Runs on any Linux with a C compiler (the build container, or the guest with
a prebuilt mactool):
    tools/toolbox/forge-test.py [--mactool PATH]
Without --mactool it compiles macbox/mactool.c with cc into a temp folder.
"""
import argparse
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading

MAGIC = 0x4D544258
T_REPLY = 64
F_PATH, F_MACPATH, F_BUTTONIDX = 0x0B, 0x0C, 0x40


def field(tag, data):
    return struct.pack(">HH", tag, len(data)) + data


def reply(path):
    p = field(F_BUTTONIDX, struct.pack(">H", 0)) + field(F_MACPATH, b"Unix:x") + field(F_PATH, path)
    return struct.pack(">IHHIiI", MAGIC, 1, T_REPLY, 0, 0, len(p)) + p


def serve(sock_path, answer):
    srv = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    srv.bind(sock_path)
    srv.listen(1)

    def run():
        c, _ = srv.accept()
        hdr = b""
        while len(hdr) < 20:
            hdr += c.recv(20 - len(hdr))
        n = struct.unpack(">I", hdr[16:20])[0]
        while n:
            n -= len(c.recv(n))
        c.sendall(reply(answer))
        c.close()
        srv.close()

    t = threading.Thread(target=run, daemon=True)
    t.start()
    return t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mactool")
    a = ap.parse_args()
    here = os.path.dirname(os.path.abspath(__file__))
    top = tempfile.mkdtemp(prefix="rtb-forge.")
    try:
        mt = a.mactool
        if not mt:
            mt = os.path.join(top, "mactool")
            src = os.path.join(here, "..", "..", "macbox")
            subprocess.check_call(["cc", "-O1", "-Wall", "-I", src, "-o", mt, os.path.join(src, "mactool.c")])
        share = os.path.join(top, "home", "Mac")
        home = os.path.join(top, "home")
        os.makedirs(os.path.join(share, "sub"))
        open(os.path.join(home, ".profile"), "w").close()
        open(os.path.join(share, "ok.txt"), "w").close()
        open(os.path.join(share, "sub", "doc"), "w").close()
        os.symlink("../.profile", os.path.join(share, "link"))
        os.symlink(home, os.path.join(share, "dirlink"))
        os.makedirs(top + "/home/Macevil")
        open(top + "/home/Macevil/x", "w").close()
        run = os.path.join(top, "run")
        os.makedirs(run)
        sock = os.path.join(run, "toolbox")
        rec = sock + ".share"

        def write_rec(text, mode=0o644):
            if os.path.exists(rec):
                os.unlink(rec)
            with open(rec, "w") as f:
                f.write(text)
            os.chmod(rec, mode)

        cases = [
            # (name, forged path, record (None: none), record mode, command, expected exit)
            ("a file in the share", share + "/ok.txt", share + "\n", 0o644, "open", 0),
            ("a file in a folder of the share", share + "/sub/doc", share + "\n", 0o644, "open", 0),
            ("a new file (Save)", share + "/new.txt", share + "\n", 0o644, "save", 0),
            ("~/.profile", home + "/.profile", share + "\n", 0o644, "open", 2),
            ("/etc/passwd", "/etc/passwd", share + "\n", 0o644, "open", 2),
            ("share/../.profile", share + "/../.profile", share + "\n", 0o644, "save", 2),
            ("share/./ok.txt", share + "/./ok.txt", share + "\n", 0o644, "open", 2),
            ("share//ok.txt", share + "//ok.txt", share + "\n", 0o644, "open", 2),
            ("a link in the share", share + "/link", share + "\n", 0o644, "save", 2),
            ("through a folder link", share + "/dirlink/.profile", share + "\n", 0o644, "save", 2),
            ("a sibling folder with the share as prefix", top + "/home/Macevil/x", share + "\n", 0o644, "open", 2),
            ("the share itself", share, share + "\n", 0o644, "open", 2),
            ("a newline in the path", share + "/ok.txt\n" + home + "/.profile", share + "\n", 0o644, "open", 2),
            ("no record of the share", share + "/ok.txt", None, 0, "open", 2),
            ("a record others can write", share + "/ok.txt", share + "\n", 0o666, "open", 2),
            ("a record naming another folder", home + "/.profile", home + "\n", 0o644, "save", 0),
        ]
        # The last case documents the trust: the record is what macbox wrote
        # before the Mac ran (root's, in a folder the box cannot write); a
        # record that names the home is believed, which is why the record
        # must never be writable from the box.
        fails = 0
        for name, forged, rtext, rmode, cmd, want in cases:
            if os.path.exists(sock):
                os.unlink(sock)
            if rtext is None:
                if os.path.exists(rec):
                    os.unlink(rec)
            else:
                write_rec(rtext, rmode)
            t = serve(sock, forged.encode())
            env = dict(os.environ, MACBOX_TOOLBOX=sock)
            argv = [mt, "file", cmd] + (["--name", "x"] if cmd == "save" else [])
            p = subprocess.run(argv, env=env, capture_output=True, timeout=20)
            t.join(5)
            out = p.stdout.decode(errors="replace").strip()
            ok = p.returncode == want and (want != 0 or out == forged)
            fails += not ok
            print("%s  %-44s exit %d (want %d)%s" % ("PASS" if ok else "FAIL", name, p.returncode, want,
                  "" if want == 0 else "  " + p.stderr.decode(errors="replace").strip()[:110]))
        print("%d/%d passed" % (len(cases) - fails, len(cases)))
        return 1 if fails else 0
    finally:
        shutil.rmtree(top, ignore_errors=True)


if __name__ == "__main__":
    sys.exit(main())
