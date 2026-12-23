"""Expedition on a QEMU Quadra 800 (docs/expedition.md).

    python3 tools/expedition/qemu-test.py [--online]

Boots the native desktop from out/vmlinux and out/initramfs.cpio.gz (or
KERNEL and INITRD), starts Expedition from the Apple menu and opens pages
from two servers on this computer: plain HTTP, and HTTPS with a certificate
nobody vouches for, which must be refused. --online also fetches
https://example.com/, which needs the Internet. Screenshots and the report
go to out/expedition. Uses no Mac system disk and no ROM.
"""
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import os
import shutil
import ssl
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/expedition")
out.mkdir(parents=True, exist_ok=True)
site = out / "site"
site.mkdir(exist_ok=True)
shutil.copy("desktop/tests/web/basic.html", site / "page.html")
shutil.copy("desktop/tests/pics/smooth.rgb.png", site / "pic.png")
(site / "index.html").write_text("<title>Secret</title><p>This page must not be shown.</p>")

seen = []


class Handler(SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        seen.append((self.server.server_port, self.path, self.headers.get("User-Agent", "")))


def serve(tls):
    server = ThreadingHTTPServer(("127.0.0.1", 0), partial(Handler, directory=str(site)))
    if tls:
        key, cert = out / "test.key", out / "test.crt"
        subprocess.run(["openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "2", "-subj", "/CN=10.0.2.2",
                        "-addext", "subjectAltName=IP:10.0.2.2", "-keyout", str(key), "-out", str(cert)],
                       check=True, capture_output=True)
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        ctx.load_cert_chain(cert, key)
        server.socket = ctx.wrap_socket(server.socket, server_side=True)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server.server_port


plain, secure = serve(False), serve(True)
d = Desk(str(out), [], ram=64, geometry="640x480x8", kernel=os.environ.get("KERNEL", "out/vmlinux"),
         initrd=os.environ.get("INITRD", "out/initramfs.cpio.gz"), append="desktop rootshell")
web = "pidof deskweb >/dev/null && echo running || echo none"
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1), "no boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "yes" in d.sh("pidof deskfinder >/dev/null && echo yes"), 60, 2), "no Finder"
    time.sleep(5)
    d.step("the fetch helper is installed", "ok" in d.sh("test -x /usr/libexec/expedition-fetch && echo ok"))
    d.note(d.sh("ls -l /usr/bin/deskweb /usr/libexec/expedition-fetch; free"))

    # Apple menu > Expedition: the row after Terminal.
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(40, 30)
    d.screen("0-apple-menu")
    d.ptr_to(60, 20 + 7 * 16 + 8)
    d.screen("0-apple-menu-item")
    d.release()
    started = d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    d.step("Apple menu > Expedition starts the browser", started)
    if not started:
        user = d.sh("head -1 /etc/autologin").strip()
        d.sh(f"su {user} -c 'deskweb >/dev/null 2>&1 &'")
        assert d.wait_for(lambda: "running" in d.sh(web), 20, 2), "deskweb does not start"
    time.sleep(3)
    d.screen("1-home")

    # A name typed without a scheme: https first, then plain http.
    t0 = time.time()
    d.key("meta_l-l")
    d.type(f"10.0.2.2:{plain}/page.html")
    d.key("ret")
    got = d.wait_for(lambda: any(p == plain and path == "/pic.png" for p, path, _ in seen), 120, 1)
    d.step("the page and its picture are fetched over http", got, f"{time.time() - t0:.0f} s, {seen}")
    d.step("the helper names itself", any("Expedition/" in ua for _, _, ua in seen))
    time.sleep(4)
    d.screen("2-page")
    for _ in range(3): d.key("spc", 0.8)
    d.screen("3-scrolled")

    # A certificate that no authority signed: nothing is asked of the server.
    before = len(seen)
    d.key("meta_l-l")
    d.type(f"https://10.0.2.2:{secure}/")
    d.key("ret")
    time.sleep(25)
    d.screen("4-refused")
    d.step("a server with an unknown certificate is asked nothing", len(seen) == before, str(seen[before:]))
    reply = d.sh(f"/usr/libexec/expedition-fetch https://10.0.2.2:{secure}/ | head -c 400", 120)
    d.note(reply)
    d.step("the helper explains the refusal", reply.startswith("stage") and "error" in reply and "could not be checked" in reply)

    d.key("meta_l-bracket_left")
    time.sleep(3)
    d.screen("5-back")
    d.note(d.sh("for p in $(pidof deskweb); do grep -E 'VmRSS|VmHWM' /proc/$p/status; done; free"))

    if "--online" in sys.argv:
        t0 = time.time()
        reply = d.sh("/usr/libexec/expedition-fetch https://example.com/ | head -c 300", 240)
        d.note(reply)
        d.step("https://example.com/ with the system's certificates", "status 200" in reply, f"{time.time() - t0:.0f} s in QEMU")
        d.key("meta_l-l")
        d.type("en.wikipedia.org/wiki/Macintosh")
        d.key("ret")
        time.sleep(90)
        d.screen("6-wikipedia")
        d.note(d.sh("for p in $(pidof deskweb); do grep -E 'VmRSS|VmHWM' /proc/$p/status; done"))

    d.key("meta_l-w")
    d.step("Command-W closes it", d.wait_for(lambda: "none" in d.sh(web), 20, 2))
    d.screen("7-closed")
finally:
    d.qemu.kill()
bad = [name for name, ok in d.results if not ok]
print(f"{len(d.results) - len(bad)} of {len(d.results)} steps passed")
sys.exit(1 if bad else 0)
