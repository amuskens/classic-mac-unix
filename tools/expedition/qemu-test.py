"""Expedition on a QEMU Quadra 800 (docs/expedition.md).

    python3 tools/expedition/qemu-test.py [--online]
    python3 tools/expedition/qemu-test.py --no-landlock

Boots the native desktop from out/vmlinux and out/initramfs.cpio.gz (or
KERNEL and INITRD), starts Expedition from the Apple menu and opens pages
from two servers on this computer: plain HTTP, and HTTPS with a certificate
nobody vouches for, which must be refused. --online also fetches
https://example.com/, which needs the Internet. Screenshots and the report
go to out/expedition. Uses no Mac system disk and no ROM.

Expedition confines itself (docs/expedition.md, "Confinement"). The test
first asks the kernel for Landlock and seccomp, then runs the self-tests
of deskweb and of the helper as the logged-in user, with both layers and
with each alone, and asks the running desktop what it still takes from a
connection that restricted itself. After the pages above it clicks the
Dock's Expedition tile (which must start Expedition, and bring its window
forward when there is one), then starts Expedition again from the shell,
with its standard error in a file, and checks that a bookmark is kept, a
page is saved in Expedition's own folder, a local file opens only where it
may (also one named by its whole path, as Finder starts Expedition for a
page that is double-clicked), an address on this computer is refused, the
limits are set, descriptors it was handed are closed, the home page it
starts with lists the bookmark, and that no system call was refused on the
way. Last it reads the desktop's log: nothing may
have been refused to Expedition's restricted connection.

--no-landlock runs another test in place of all that: the same kernel is
booted with Landlock switched off (lsm=capability), and Expedition must
then fetch nothing from the network and say why, unless it is started with
EXPEDITION_NOSANDBOX=1. Its report goes to out/expedition-no-landlock.
"""
from functools import partial
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import os
import re
import shutil
import ssl
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

no_landlock = "--no-landlock" in sys.argv
out = Path("out/expedition-no-landlock" if no_landlock else "out/expedition")
out.mkdir(parents=True, exist_ok=True)
site = out / "site"
site.mkdir(exist_ok=True)
shutil.copy("desktop/tests/web/basic.html", site / "page.html")
shutil.copy("desktop/tests/pics/smooth.rgb.png", site / "pic.png")
(site / "index.html").write_text("<title>Secret</title><p>This page must not be shown.</p>")

seen = []
cookies = []    # the Cookie header of each request
# The middle of the Dock's Expedition tile on a 640x480 screen with the one
# launcher this image pins: the Dock is centred, its tiles 42 apart.
DOCK_X, DOCK_Y = 337, 457


class Handler(SimpleHTTPRequestHandler):
    def log_message(self, fmt, *args):
        seen.append((self.server.server_port, self.path, self.headers.get("User-Agent", "")))
        cookies.append((self.path, self.headers.get("Cookie", "")))

    def end_headers(self):
        if self.path == "/page.html":
            self.send_header("Set-Cookie", "visit=expedition; Max-Age=3600")
        super().end_headers()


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
         initrd=os.environ.get("INITRD", "out/initramfs.cpio.gz"),
         append="desktop rootshell" + (" lsm=capability" if no_landlock else ""))
web = "pidof deskweb >/dev/null && echo running || echo none"


def fail_closed():
    """A kernel that cannot confine Expedition: nothing is fetched, and it says why."""
    user = d.sh("head -1 /etc/autologin").strip()
    kernel = d.sh("uname -r; cat /proc/cmdline; dmesg | grep -i -E 'landlock|LSM:'")
    d.note(kernel)
    d.step("this kernel was started without Landlock", "landlock: Up and running" not in kernel and "lsm=capability" in kernel)
    page = f"http://10.0.2.2:{plain}/page.html"
    reply = d.sh(f"su {user} -c '/usr/libexec/expedition-fetch {page}' 2>&1 | head -c 600")
    d.note(reply)
    d.step("the helper fetches nothing and says why", "error The part of Expedition" in reply and "could not confine itself" in reply and "status " not in reply and not seen, str(seen))
    test = d.sh(f"su {user} -c 'deskweb --confine-test' 2>&1; echo status=$?")
    d.note(test)
    d.step("the self-test fails", "status=0" not in test and "FAIL" in test)
    d.sh(f"su {user} -c 'deskweb {page} >/dev/null 2>&1 &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(15)
    d.screen("1-page-refused")
    d.step("Expedition asks the network for nothing", not seen, str(seen))
    status = d.sh("for p in $(pidof deskweb); do grep -E '^(Name|Seccomp)' /proc/$p/status; done")
    d.note(status)
    d.step("it runs alone: no starter", status.count("Name:") == 1)
    d.step("it still filters its system calls, the layer this kernel has", "Seccomp:\t2" in status)
    d.sh(f"su {user} -c 'echo \"<p>local</p>\" > /tmp/local.html'")
    d.key("meta_l-l")
    d.type("/tmp/local.html")
    d.key("ret")
    time.sleep(4)
    d.screen("1b-local-file")
    d.key("meta_l-d")
    time.sleep(2)
    marks = d.sh(f"su {user} -c 'cat ~/.config/expedition/bookmarks' 2>&1")
    d.step("no bookmark is kept while it is not confined", "local.html" not in marks, marks.strip()[:200])
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    d.sh(f"su {user} -c 'deskweb >/dev/null 2>&1 &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("2-home-says-so")
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    # The user's way out.
    reply = d.sh(f"su {user} -c 'EXPEDITION_NOSANDBOX=1 /usr/libexec/expedition-fetch {page}' 2>&1 | head -c 200")
    d.note(reply)
    d.step("with EXPEDITION_NOSANDBOX=1 the helper fetches", "status 200" in reply)
    before = len(seen)
    d.sh(f"su {user} -c 'EXPEDITION_NOSANDBOX=1 deskweb {page} >/dev/null 2>&1 &'")
    got = d.wait_for(lambda: any(path == "/pic.png" for _, path, _ in seen[before:]), 60, 1)
    d.step("and so does Expedition", got, str(seen[before:]))
    time.sleep(3)
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    d.sh(f"su {user} -c 'EXPEDITION_NOSANDBOX=1 deskweb >/dev/null 2>&1 &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("3-home-unconfined")
    d.key("meta_l-w")


class Done(Exception):
    pass


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1), "no boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "yes" in d.sh("pidof deskfinder >/dev/null && echo yes"), 60, 2), "no Finder"
    time.sleep(5)
    d.step("the fetch helper is installed", "ok" in d.sh("test -x /usr/libexec/expedition-fetch && echo ok"))
    if no_landlock:
        fail_closed()
        raise Done
    d.note(d.sh("ls -l /usr/bin/deskweb /usr/libexec/expedition-fetch; free"))
    user = d.sh("head -1 /etc/autologin").strip()
    home = d.sh(f"su {user} -c 'echo $HOME'").strip()

    # The kernel: Landlock and seccomp filters, before anything relies on them.
    kernel = d.sh("uname -r; dmesg | grep -i landlock; grep -E '^(Seccomp|Seccomp_filters|NoNewPrivs)' /proc/self/status; "
                  "cat /proc/sys/kernel/seccomp/actions_avail")
    d.note(kernel)
    d.step("the kernel has Landlock", "landlock: Up and running" in kernel, kernel.splitlines()[0] if kernel else "")
    d.step("the kernel has seccomp filters", "trap" in kernel and "Seccomp_filters" in kernel)

    # The self-tests: the real confinement, then what must fail and what must work.
    def selftest(command):
        text = d.sh(f"su {user} -c '{command}' 2>&1; echo status=$?", 400)
        d.note(text)
        lines = [l for l in text.splitlines() if l.startswith(("PASS", "FAIL"))]
        good = [l for l in lines if l.startswith("PASS")]
        info = "; ".join(l for l in text.splitlines() if l.startswith("INFO: ") and "confined" in l)
        d.step(command, "status=0" in text and "RESULT: all passed" in text and lines and len(good) == len(lines),
               f"{len(good)} of {len(lines)} lines PASS; {info}")

    for layer in ("", " landlock", " seccomp"):
        selftest(f"deskweb --confine-test{layer}")
        selftest(f"/usr/libexec/expedition-fetch --confine-test{layer}")
    # The desktop's side: what it takes from a connection that restricted itself.
    selftest("deskweb --confine-test desk")
    left = d.sh(f"ls -a {home} {home}/.ssh {home}/Documents {home}/Downloads {home}/Downloads/Expedition 2>&1 | grep -c confine-test")
    d.step("the self-tests leave nothing behind", left.strip() == "0", left.strip())
    # A cookie jar where an earlier Expedition kept it, beside the bookmarks.
    d.sh(f"su {user} -c 'rm -rf ~/.config/expedition-cookies; mkdir -p ~/.config/expedition && "
         f"printf \"10.0.2.2\\tFALSE\\t/\\tFALSE\\t0\\told\\tjar\\n\" > ~/.config/expedition/cookies'")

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
    status = d.sh("for p in $(pidof deskweb); do echo pid $p; grep -E '^(Name|Seccomp|NoNewPrivs)' /proc/$p/status; done")
    d.note(status)
    d.step("Expedition and its starter run confined", status.count("Seccomp:\t2") == 2 and status.count("NoNewPrivs:\t1") == 2
           and "expedition-run" in status)
    # Limits, the kernel's choice when memory runs out, and what is left of
    # standard input, output and error.
    limits = d.sh("for p in $(pidof deskweb); do echo pid $p; grep -E '^(Name|VmSize)' /proc/$p/status; "
                  "grep -E 'address space|file size|core file' /proc/$p/limits; echo oom $(cat /proc/$p/oom_score_adj); "
                  "ls -l /proc/$p/fd | grep -E ' [012] ->'; done")
    d.note(limits)
    d.step("both have limits on memory and file size, and no core file",
           limits.count("Max address space") == 2 and "unlimited" not in limits and
           len(re.findall(r"Max core file size\s+0\s+0", limits)) == 2)
    d.step("the kernel ends them first when memory runs out", limits.count("oom 1000") == 2)
    d.step("neither holds a terminal", limits.count("/dev/null") == 6)
    log = d.sh("grep -E 'Expedition.*restricted its connection' /run/desk/desk.log | tail -1")
    d.step("the desktop was told to restrict Expedition's connection", "restricted its connection" in log, log.strip())

    # A name typed without a scheme: https first, then plain http.
    t0 = time.time()
    d.key("meta_l-l")
    d.type(f"10.0.2.2:{plain}/page.html")
    d.key("ret")
    got = d.wait_for(lambda: any(p == plain and path == "/pic.png" for p, path, _ in seen), 120, 1)
    d.step("the page and its picture are fetched over http", got, f"{time.time() - t0:.0f} s, {seen}")
    d.step("the helper names itself", any("Expedition/" in ua for _, _, ua in seen))
    time.sleep(2)
    jar = d.sh(f"ls {home}/.config/expedition; cat {home}/.config/expedition-cookies/cookies")
    d.note(jar)
    d.note(str(cookies))
    d.step("the old cookie jar was moved to its own folder and is used",
           "cookies" not in jar.split("#")[0] and any("old=jar" in c for path, c in cookies if path == "/page.html"))
    d.step("a cookie is kept and sent with the next request",
           "visit" in jar and any("visit=expedition" in c for path, c in cookies if path == "/pic.png"))
    time.sleep(4)
    d.screen("2-page")
    # The clipboard, through the restricted connection: Command-V in the
    # front window pastes what another program copied, Command-C sets it.
    before = len(seen)
    d.note(d.sh(f"maccopy --desk 10.0.2.2:{plain}/pasted.html 2>&1"))
    d.key("meta_l-l")
    d.key("meta_l-v")
    time.sleep(1)
    d.screen("2b-pasted")
    d.key("ret")
    got = d.wait_for(lambda: any(path == "/pasted.html" for _, path, _ in seen[before:]), 30, 1)
    d.step("Command-V pastes what another program copied", got, str(seen[before:]))
    time.sleep(3)
    d.key("meta_l-bracket_left")
    time.sleep(3)
    d.note(d.sh("maccopy --desk nothing-yet 2>&1"))
    d.key("meta_l-l")
    d.key("meta_l-c")
    time.sleep(1)
    pasted = d.sh("macpaste --desk 2>&1")
    d.step("Command-C in the address field sets the clipboard", f"10.0.2.2:{plain}/page.html" in pasted, pasted.strip()[:120])
    d.key("esc")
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
    d.step("no system call of the helper was refused", "refused system call" not in reply)

    d.key("meta_l-bracket_left")
    time.sleep(3)
    d.screen("5-back")
    d.note(d.sh("for p in $(pidof deskweb); do grep -E 'VmRSS|VmHWM' /proc/$p/status; done; free"))

    if "--online" in sys.argv:
        t0 = time.time()
        reply = d.sh("/usr/libexec/expedition-fetch https://example.com/ | head -c 300", 240)
        d.note(reply)
        d.step("https://example.com/ with the system's certificates", "status 200" in reply and "refused system call" not in reply,
               f"{time.time() - t0:.0f} s in QEMU")
        d.key("meta_l-l")
        d.type("en.wikipedia.org/wiki/Macintosh")
        d.key("ret")
        time.sleep(90)
        d.screen("6-wikipedia")
        d.note(d.sh("for p in $(pidof deskweb); do grep -E 'VmRSS|VmHWM' /proc/$p/status; done"))

    d.key("meta_l-w")
    d.step("Command-W closes it", d.wait_for(lambda: "none" in d.sh(web), 20, 2))
    d.screen("7-closed")

    # The Dock's Expedition tile, the fourth (Finder, Window Overview,
    # Terminal, Expedition): it starts Expedition, and while a window of
    # Expedition's is open it brings that one forward. It finds the window
    # by a flag that the restricted connection must be let to set.
    def tile():
        d.ptr_to(DOCK_X, d.sh_ - 1)     # the bottom row brings a hidden Dock up
        time.sleep(1.5)
        d.ptr_to(DOCK_X, DOCK_Y)
        time.sleep(0.5)
        d.press()
        d.release()

    def running():
        return len(d.sh("pidof deskweb").split())

    tile()
    d.step("the Dock's Expedition tile starts the browser", d.wait_for(lambda: "running" in d.sh(web), 20, 2))
    time.sleep(4)
    d.screen("7b-from-the-dock")
    one = running()
    # Terminal comes in front of it; then the tile again.
    d.sh(f"su {user} -c 'deskterm >/dev/null 2>&1 &'")
    d.wait_for(lambda: "yes" in d.sh("pidof deskterm >/dev/null && echo yes"), 20, 2)
    time.sleep(4)
    d.screen("7c-terminal-in-front")
    tile()
    time.sleep(3)
    d.screen("7d-tile-again")
    before = len(seen)
    d.key("meta_l-l")
    d.type(f"10.0.2.2:{plain}/dock.html")
    d.key("ret")
    got = d.wait_for(lambda: any(path == "/dock.html" for _, path, _ in seen[before:]), 60, 1)
    d.step("with Expedition open the tile brings its window forward (the keys typed next reach it)", got, str(seen[before:]))
    d.step("and starts no second Expedition", running() == one, f"{one} processes before, {running()} after")
    d.sh("killall deskterm")
    time.sleep(2)
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)

    # Again, started from the shell with an address, so that what the
    # confinement refuses (it says so on standard error) can be read.
    err = "/tmp/expedition.err"
    saved = f"{home}/Downloads/Expedition"
    d.sh(f"su {user} -c 'mkdir -p ~/Documents /tmp/beside && cp /usr/share/doc/lua/readme.html ~/Documents/local.html && "
         f"echo \"<p>beside</p>\" > /tmp/beside/beside.html; echo \"<p>other</p>\" > /tmp/beside/other.html; "
         f"echo \"<title>odd</title><p>odd</p>\" > \"/tmp/beside/odd #1 50%.html\"; "
         f"echo \"<p>alone</p>\" > /tmp/alone.html; echo \"<p>near</p>\" > /tmp/near.html; "
         f"echo \"<p>another download</p>\" > ~/Downloads/theirs.html; rm -f {saved}/*; "
         # A jar where the confined deskweb could have left one: it must not become the jar.
         f"printf \"10.0.2.2\\tFALSE\\t/\\tFALSE\\t0\\tplanted\\tjar\\n\" > ~/.config/expedition/cookies'")
    before = len(seen)
    # (with two descriptors more than it should be given: a file open for
    # reading and one for writing)
    d.sh(f"su {user} -c 'deskweb http://10.0.2.2:{plain}/page.html >/dev/null 2>{err} 7</etc/passwd 9>/tmp/expedition.leak &'")
    got = d.wait_for(lambda: any(path == "/pic.png" for _, path, _ in seen[before:]), 120, 1)
    d.step("started with an address, it fetches the page and its picture", got, str(seen[before:]))
    time.sleep(4)
    held = d.sh("for p in $(pidof deskweb); do echo pid $p; ls -l /proc/$p/fd; done")
    d.note(held)
    d.step("descriptors left open by the program that started it are closed",
           held.count("pid ") == 2 and "passwd" not in held and "expedition.leak" not in held)
    d.key("meta_l-d")
    time.sleep(2)
    marks = d.sh(f"cat {home}/.config/expedition/bookmarks")
    d.step("Command-D keeps a bookmark", f"10.0.2.2:{plain}/page.html" in marks, marks.strip())
    d.key("meta_l-s")
    time.sleep(2)
    d.screen("8-saved")
    d.step("Command-S saves the page in its own folder in Downloads", "page.html" in d.sh(f"ls {saved}"))
    planted = d.sh(f"cat {home}/.config/expedition-cookies/cookies; ls {home}/.config/expedition")
    d.step("a jar left beside the bookmarks later is not taken for the cookie jar",
           "planted" not in planted.split("bookmarks")[0] and not any("planted" in c for _, c in cookies), planted.strip()[-200:])

    def opens(address, name, wait=5):
        """Type an address and save what is shown: is a file of that name saved?"""
        d.key("meta_l-l")
        d.type(address)
        d.key("ret")
        time.sleep(wait)
        d.key("meta_l-s")
        time.sleep(2)
        return name in d.sh(f"ls {saved}")

    # Local files: where they may be, and where they may not.
    d.step("a file in /usr/share/doc opens (and can be saved)", opens("/usr/share/doc/lua/readme.html", "readme.html", 6))
    d.screen("9-local-file")
    d.step("the page it saved opens from its own folder", opens(f"{saved}/page.html", "page 2.html"))
    d.step("a file in ~/Documents does not open", not opens(f"{home}/Documents/local.html", "local.html"))
    d.screen("10-file-refused")
    d.step("another program's download in ~/Downloads does not open", not opens(f"{home}/Downloads/theirs.html", "theirs.html"))
    d.step("/etc/passwd does not open (nothing of it can be saved)", not opens("/etc/passwd", "passwd"))
    # An address on this computer: the helper refuses it before it makes a socket.
    d.sh("(echo -e 'HTTP/1.0 200 OK\\r\\nContent-Type: text/html\\r\\n\\r\\n<p>loopback</p>' | nc -l -p 8099 >/tmp/loopback.got 2>&1 &) ; sleep 1")
    d.step("an address on this computer does not open", not opens("http://127.0.0.1:8099/loop.html", "loop.html", 6))
    d.screen("10b-loopback-refused")
    got = d.sh("cat /tmp/loopback.got")
    d.step("and nothing was sent to the program listening there", "GET" not in got, got.strip()[:200])
    # (the same address with the user's switch: the program was listening)
    reply = d.sh("EXPEDITION_LOCAL=1 /usr/libexec/expedition-fetch http://127.0.0.1:8099/loop.html | head -c 300; killall nc 2>/dev/null")
    d.note(reply)
    d.step("with EXPEDITION_LOCAL=1 the helper reaches it", "status 200" in reply and "loopback" in reply)
    if "--online" in sys.argv:
        d.key("meta_l-l")
        d.type("https://example.com/")
        d.key("ret")
        time.sleep(40)
        d.screen("11-example")
        d.key("meta_l-s")
        time.sleep(2)
        listing = d.sh(f"ls {saved}; grep -c -i 'example domain' {saved}/example.com.html")
        d.note(listing)
        d.step("https://example.com/ in the confined browser", "example.com.html" in listing and listing.strip().splitlines()[-1] != "0")
    d.note(d.sh(f"ls -la {home}/.config/expedition-cookies {home}/.config/expedition"))
    d.key("meta_l-w")
    d.step("it closes, and its starter with it", d.wait_for(lambda: "none" in d.sh(web), 20, 2))

    # A file named on the command line, outside the usual folders: its
    # folder is allowed for that run.
    d.sh(f"su {user} -c 'cd /tmp/beside && deskweb beside.html >/dev/null 2>>{err} &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("12-named-file")
    d.key("meta_l-s")
    time.sleep(2)
    d.step("a file named on the command line opens", "beside.html" in d.sh(f"ls {saved}"))
    d.step("and so does another file of its folder", opens("/tmp/beside/other.html", "other.html"))
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    # As Finder starts it for a web page that is double-clicked: the whole
    # path, here one with a '#', a blank and a '%' in the name, which are
    # part of the name and not of an address.
    d.sh(f"su {user} -c 'cd / && deskweb \"/tmp/beside/odd #1 50%.html\" >/dev/null 2>>{err} &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("12b-odd-name")
    d.key("meta_l-s")
    time.sleep(2)
    listing = d.sh(f"ls {saved}")
    d.step("a file with '#', a blank and '%' in its name opens by its whole path, as Finder gives it", "odd" in listing, listing.strip()[-200:])
    d.step("and so does another file of its folder", opens("/tmp/beside/other.html", "other 2.html"))
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    # A file in /tmp itself: that file, and nothing else of /tmp.
    d.sh(f"su {user} -c 'deskweb /tmp/alone.html >/dev/null 2>>{err} &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.key("meta_l-s")
    time.sleep(2)
    d.step("a file in /tmp named on the command line opens", "alone.html" in d.sh(f"ls {saved}"))
    d.step("but no other file of /tmp", not opens("/tmp/near.html", "near.html"))
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    # A hidden file is not opened even when it is named: the cookie jar.
    d.sh(f"su {user} -c 'deskweb ~/.config/expedition-cookies/cookies >/dev/null 2>>{err} &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("13-hidden-file")
    d.key("meta_l-s")
    time.sleep(2)
    d.step("the cookie jar named on the command line does not open", "cookies" not in d.sh(f"ls {saved}"))
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    # Started with nothing: the home page it opens with lists the bookmark
    # kept above. The bookmarks are read after the window and its first
    # page are made (only a confined Expedition reads them), so that page
    # is made a second time; saved, it shows what the window shows.
    d.sh(f"su {user} -c 'deskweb >/dev/null 2>>{err} &'")
    d.wait_for(lambda: "running" in d.sh(web), 20, 2)
    time.sleep(5)
    d.screen("14-first-home-page")
    d.key("meta_l-s")
    time.sleep(2)
    listed = d.sh(f"ls {saved}; grep -c 'page.html' {saved}/home.html")
    d.step("the first home page lists the bookmarks, without Home being pressed",
           "home.html" in listed and listed.strip().splitlines()[-1] not in ("", "0"), listed.strip()[-200:])
    d.key("meta_l-w")
    d.wait_for(lambda: "none" in d.sh(web), 20, 2)
    said = d.sh(f"cat {err}")
    d.note(said)
    d.step("no system call was refused while browsing", "refused system call" not in said, said.strip()[:300])
    # The desktop's side of the same question: through all of the above
    # Expedition asked for nothing that its restricted connection refuses,
    # the clipboard included. (The self-test did, under its own name, which
    # shows that the log has such lines to find.)
    desk_log = "/run/desk/desk.log"
    counts = d.sh(f"grep -c -E 'client Expedition \\(pid [0-9]+\\) restricted its connection' {desk_log}; "
                  f"grep -c -E '(refused|closed) .*Expedition \\(pid' {desk_log}; "
                  f"grep -c -E 'refused message [0-9]+ from confine-test \\(pid' {desk_log}; "
                  f"grep -c -E 'closed the connection of confine-test \\(pid' {desk_log}").split()
    d.note(d.sh(f"grep -E 'refused|closed the connection|restricted its connection' {desk_log} | tail -60"))
    d.step("the desktop's log shows what it refused the self-test, and that it closed the connection that kept asking",
           len(counts) == 4 and int(counts[2]) > 20 and counts[3] == "1", " ".join(counts))
    d.step("the desktop refused nothing that Expedition asked while browsing",
           len(counts) == 4 and int(counts[0]) >= 6 and counts[1] == "0", f"{counts[0] if counts else '?'} connections, {counts[1] if len(counts) > 1 else '?'} refusals")

    # What confining costs one fetch, in this emulator: ten fetches each way.
    for name, env in (("confined", ""), ("unconfined", "EXPEDITION_NOSANDBOX=1 ")):
        took = d.sh(f"time sh -c 'for i in 1 2 3 4 5 6 7 8 9 10; do {env}/usr/libexec/expedition-fetch "
                    f"http://10.0.2.2:{plain}/page.html >/dev/null; done' 2>&1", 300)
        d.note(f"ten fetches, {name} (QEMU; not a measurement of a 68k Mac): " + " ".join(took.split()))
except Done:
    pass
finally:
    d.qemu.kill()
bad = [name for name, ok in d.results if not ok]
print(f"{len(d.results) - len(bad)} of {len(d.results)} steps passed")
sys.exit(1 if bad else 0)
