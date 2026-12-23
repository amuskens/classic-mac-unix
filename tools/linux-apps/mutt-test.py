#!/usr/bin/env python3
"""Mutt on a QEMU Quadra 800 (docs/mail.md).

    python3 tools/linux-apps/mutt-test.py [--terminal]

Needs out/apps/mutt (or MUTT=path) and a boot image: KERNEL (out/vmlinux) and
INITRD (out/initramfs.cpio.gz). A newc archive with /etc/Muttrc, the catalog
digest of mutt and a test ~/.muttrc is appended to a copy of the image, so
no full image build is needed. Starts tools/linux-apps/mail-test-server.py
on this computer (IMAPS, SMTPS and SMTP+STARTTLS with a self-signed
certificate, reached from the guest at 10.0.2.2), installs mutt with
copland-app, then reads, replies to and sends mail with it on the serial
console's pty and (--terminal) in the desktop's Terminal window.
Screenshots and the report go to out/mutt. Uses no real mail account, no
Mac system disk and no ROM.
"""
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import gzip
import hashlib
import os
import subprocess
import sys
import threading
import time

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tools" / "appmacs"))
from deskqemu import Desk

out = Path("out/mutt").resolve()
out.mkdir(parents=True, exist_ok=True)
mutt = Path(os.environ.get("MUTT", "out/apps/mutt")).resolve()
base_initrd = Path(os.environ.get("INITRD", "out/initramfs.cpio.gz")).resolve()


def newc(name, data, mode=0o100644, uid=0, gid=0):
    name = name.encode() + b"\0"
    hdr = "070701" + "".join(f"{v:08x}" for v in (0, mode, uid, gid, 1, 0, len(data), 0, 0, 0, 0, len(name), 0))
    blob = hdr.encode() + name
    blob += b"\0" * (-len(blob) % 4) + data
    return blob + b"\0" * (-len(blob) % 4)


# --- the mail server ------------------------------------------------------
srv_dir = out / "server"
srv = subprocess.Popen([sys.executable, str(root / "tools/linux-apps/mail-test-server.py"), str(srv_dir)],
                       stderr=open(out / "server.log", "wb"))
for _ in range(50):
    if (srv_dir / "test.crt").exists() and "ready" in (out / "server.log").read_text():
        break
    time.sleep(0.2)
cert = (srv_dir / "test.crt").read_bytes()

# --- the initramfs: the shipped one plus what this build adds ---------------
index = subprocess.run(["gzip", "-dc", str(base_initrd)], capture_output=True, check=True).stdout

def member(archive, wanted):
    """The contents of one file in a newc archive."""
    i = 0
    while True:
        if archive[i:i + 6] != b"070701":
            return b""
        f = [int(archive[i + 6 + 8 * k:i + 14 + 8 * k], 16) for k in range(13)]
        size, namesize = f[6], f[11]
        name = archive[i + 110:i + 110 + namesize - 1].decode()
        start = (i + 110 + namesize + 3) & ~3
        if name == wanted:
            return archive[start:start + size]
        if name == "TRAILER!!!":
            return b""
        i = (start + size + 3) & ~3


catalog = member(index, "etc/copland-apps.sha256") + f"{hashlib.sha256(mutt.read_bytes()).hexdigest()}  mutt\n".encode()
muttrc = (root / "tools/linux-apps/Muttrc").read_bytes()
user = b"""set imap_user = copland
set imap_pass = macintosh
set folder = "imaps://10.0.2.2:9993/"
set spoolfile = "+INBOX"
set smtp_url = "smtps://copland:macintosh@10.0.2.2:9465"
set from = "copland@example.org"
set realname = "Copland Tester"
set certificate_file = "~/.mutt_certs"
set copy = no
"""
extra = b"".join([
    newc("etc/Muttrc", muttrc),
    newc("etc/copland-apps.sha256", catalog),
    newc("home/mac/.muttrc", user, uid=501, gid=20),
    newc("home/mac/.mutt_certs", cert, uid=501, gid=20),
    newc("TRAILER!!!", b"", 0),
])
initrd = out / "initrd.cpio.gz"
initrd.write_bytes(base_initrd.read_bytes() + gzip.compress(extra))

# --- the repository the guest installs from -------------------------------
repo = out / "repo"
repo.mkdir(exist_ok=True)
(repo / "mutt").write_bytes(mutt.read_bytes())
http = ThreadingHTTPServer(("127.0.0.1", 0), partial(SimpleHTTPRequestHandler, directory=str(repo)))
threading.Thread(target=http.serve_forever, daemon=True).start()

d = Desk(str(out / "q"), [], ram=64, geometry="640x480x8", kernel=os.environ.get("KERNEL", "out/vmlinux"),
         initrd=str(initrd), append="desktop rootshell")
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 180, 1), "no boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "yes" in d.sh("pidof deskfinder >/dev/null && echo yes"), 60, 2), "no Finder"
    time.sleep(3)
    url = f"http://10.0.2.2:{http.server_port}"
    inst = d.sh(f"su mac -c 'COPLAND_REPO={url} copland-app install mutt' 2>&1 | tail -3", 240)
    d.note(inst)
    d.step("copland-app install mutt", "Installed /home/mac/.local/bin/mutt" in inst, inst.strip())
    ver = d.sh("su mac -c 'TERM=xterm-color ~/.local/bin/mutt -v' 2>&1 | head -40")
    d.note(ver)
    d.step("mutt -v: IMAP, POP, SMTP, OpenSSL, GNU SASL", all(s in ver for s in ("+USE_IMAP", "+USE_POP", "+USE_SMTP", "+USE_SSL_OPENSSL", "+USE_GSASL")))
    d.note(d.sh("ls -l ~mac/.local/bin/mutt; free"))

    # Non-interactive: send a message with -s from stdin, over SMTPS.
    r = d.sh("su mac -c \"echo 'Sent by mutt -s on a 68k Mac.' | TERM=xterm-color ~/.local/bin/mutt -s 'Batch hello' grace@example.org\" 2>&1; echo rc=$?", 240)
    d.note(r)
    sent = list((srv_dir / "sent").glob("*.eml"))
    d.step("mutt -s sends a message over SMTPS", any(b"Batch hello" in p.read_bytes() for p in sent), r.strip())

    r = d.sh("su mac -c \"echo 'Sent over STARTTLS.' | TERM=xterm-color ~/.local/bin/mutt -e 'set smtp_url=smtp://copland:macintosh@10.0.2.2:9587' -s 'Starttls hello' grace@example.org\" 2>&1; echo rc=$?", 240)
    d.note(r)
    d.step("mutt -s sends a message over SMTP with STARTTLS",
           any(b"Starttls hello" in p.read_bytes() for p in (srv_dir / "sent").glob("*.eml")), r.strip())

    if "--terminal" in sys.argv:
        # Apple menu > Terminal.
        d.ptr_home()
        d.ptr_to(15, 10)
        d.press()
        d.ptr_to(40, 30)
        d.ptr_to(60, 91)
        d.release()
        time.sleep(5)
        d.screen("0-terminal")
        d.type("mutt")
        d.key("ret")
        time.sleep(40)
        d.screen("1-index")
        d.key("down")
        time.sleep(1)
        d.key("ret")
        time.sleep(10)
        d.screen("2-message")
        d.key("q")
        time.sleep(3)
        d.key("r")  # reply: To and Subject are confirmed with Return
        time.sleep(4)
        d.key("ret")
        time.sleep(3)
        d.key("ret")
        time.sleep(15)
        d.screen("3-editor")
        d.key("meta_l-slash")  # nano: end of the file
        d.type("Reply from a 68k Mac.")
        time.sleep(3)
        d.screen("4-typed")
        d.key("ctrl-x")
        time.sleep(2)
        d.key("y")
        time.sleep(2)
        d.key("ret")
        time.sleep(10)
        d.screen("5-compose")
        d.key("y")  # send
        time.sleep(30)
        d.screen("6-sent")
        replies = [p for p in (srv_dir / "sent").glob("*.eml") if b"Re: Second message" in p.read_bytes()]
        d.step("a reply typed in the Terminal reaches the SMTP server", bool(replies),
               replies[0].read_text() if replies else "")
        d.key("q")
        time.sleep(3)
        d.key("y")
        time.sleep(3)
        d.screen("7-quit")
finally:
    d.qemu.kill()
    srv.kill()
bad = [name for name, ok in d.results if not ok]
print(f"{len(d.results) - len(bad)} of {len(d.results)} steps passed")
sys.exit(1 if bad else 0)
