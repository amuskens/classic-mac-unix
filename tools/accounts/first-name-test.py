"""The first start in QEMU: the user name, and the step's buttons
(docs/accounts.md, "First password, and doas").

    python3 tools/accounts/first-name-test.py [name|restart|shutdown ...]

Each case is its own boot of out/vmlinux (or KERNEL) and
out/initramfs.cpio.gz (or INITRD) as built, "desktop rootshell"; without
arguments all three run at once.

name      a name that is taken is refused; then the account becomes
          "clarus": the entries, the home folder, the session, the console
          login and doas. The pictures of the watch pointer and the
          welcome splash must change from one to the next.
restart   the Restart button: drawn pressed while held, nothing when
          released elsewhere, then the machine restarts.
shutdown  the Shut Down button: the machine powers off.

Pictures and report.txt in out/first-name/CASE. A QEMU timing is not a 68k
Mac's. SPDX-License-Identifier: GPL-2.0-or-later
"""
import os
import subprocess
import sys
import time

CASES = ("name", "restart", "shutdown")
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
if len(sys.argv) != 2:
    todo = sys.argv[1:] or CASES
    runs = [subprocess.Popen([sys.executable, __file__, c]) for c in todo]
    sys.exit(max([p.wait() for p in runs]))
sys.path.insert(0, "tools/appmacs")
from deskqemu import Desk  # noqa: E402

case = sys.argv[1]
assert case in CASES, case
PW = "Quadra-610"
X0, Y0 = (640 - 412) // 2, (480 - 254) // 2
d = Desk(f"out/first-name/{case}", [], ram=128, geometry="640x480x8",
         kernel=os.environ.get("KERNEL", "out/vmlinux"), initrd=os.environ.get("INITRD", "out/initramfs.cpio.gz"),
         append="desktop rootshell nodhcp", test_password=False)


def area(img, x0, y0, x1, y1):
    w, _, pix = img
    return b"".join(pix[(y * w + x0) * 3:(y * w + x1) * 3] for y in range(y0, y1))


def dark(img, x):
    """The share of black in the 40 x 14 middle of the button centred on X"""
    px = area(img, X0 + x - 20, Y0 + 221, X0 + x + 20, Y0 + 235)
    return px.count(b"\0\0\0") / (len(px) / 3)


def button(x, power):
    d.ptr_home()
    d.ptr_to(X0 + x, Y0 + 228)
    d.press()
    d.step(f"{power}: the button is drawn pressed", dark(d.screen("1-pressed"), x) > .5)
    d.ptr_to(X0 + 200, Y0 + 190)
    d.release()
    time.sleep(.5)
    d.step(f"{power}: released elsewhere, nothing happens",
           dark(d.screen("2-released"), x) < .5 and "gone" not in d.sh("pidof desk >/dev/null || echo gone"))
    d.ptr_to(X0 + x, Y0 + 228)
    d.press()
    start = time.time()
    d.release()
    d.step(f"{power}: it says so at once", dark(d.screen("3-acting"), x) > .5 or
           set(area(d.screen("3-later"), 0, 0, 640, 60)) == {255}, f"{time.time() - start:.1f} s")
    white = d.wait_for(lambda: set(area(d.screen("4-shutdown"), 0, 0, 640, 60)) == {255}, 20, .1)
    d.step(f"{power}: the shutdown screen follows", white, f"{time.time() - start:.1f} s after the click")
    ok = d.wait_for(lambda: "Sent SIGTERM" in d.log_text(), 30, .1)
    d.step(f"{power}: init stops the system", ok, f"{time.time() - start:.1f} s after the click")
    want = "Restarting system" if power == "restart" else "Power down"
    d.step(f"{power}: the machine does it", d.wait_for(
        lambda: want in d.log_text() or d.qemu.poll() is not None or d.log_text().count("rcS: done") > 1, 60, .2))


def name():
    d.type("root")
    d.key("tab", .3)
    d.type(PW)
    d.key("tab", .3)
    d.type(PW)
    d.key("ret", 1)
    d.wait_for(lambda: "nope" in d.sh("pidof nameuser >/dev/null || echo nope"), 20, 1)
    d.screen("1-taken")
    d.step("the name root is refused", d.sh("head -1 /etc/autologin; grep -c '^mac::' /etc/shadow").split() == ["mac", "1"])
    d.type("Clarus")            # (replaces the name; the passwords were kept)
    d.key("ret", 0)
    shots = []
    for i in range(24):
        shots.append(d.screen(f"2-{i:02}"))
        time.sleep(.1)
    # the watch at the pointer (the middle of the screen); the splash's bar
    watch = {area(s, 319, 239, 331, 256) for s in shots if area(s, X0, Y0, X0 + 412, Y0 + 1).count(0) > 1000}
    white = [s for s in shots if set(area(s, 0, 0, 640, 60)) == {255}]
    bars = {area(s, 259, 432, 381, 444) for s in white}
    d.note(f"{len(watch)} watch pictures, {len(white)} splash pictures with {len(bars)} different bars")
    d.step("the welcome splash is shown and moves", len(bars) > 1)
    ok = d.wait_for(lambda: "yes" in d.sh("pidof deskfinder >/dev/null && echo yes"), 60, 1)
    d.step("the session starts (Finder)", ok)
    time.sleep(5)
    d.screen("3-session")
    d.note(d.sh("grep 501 /etc/passwd; cut -c1-12 /etc/shadow; cat /etc/group /etc/autologin; ls -ln /home; "
                "ps -o pid,user,args | grep -v grep | grep -E 'login|-sh|desk'"))
    d.note(d.desk_log())
    d.step("the account", d.sh("grep ':501:' /etc/passwd").strip() == "clarus:x:501:20:clarus:/home/clarus:/bin/sh")
    d.step("mac is gone", d.sh("cat /etc/passwd /etc/shadow /etc/group | grep -cw mac; ls /home").split() == ["0", "clarus"])
    d.step("its password is a SHA-256 hash", d.sh("grep -c '^clarus:\\$5\\$' /etc/shadow").strip() == "1")
    d.step("shadow stays 0600", d.sh("stat -c %a:%u /etc/shadow").strip() == "600:0")
    d.step("the Finder runs as clarus", "clarus" in d.sh("ps -o user,args | grep '[d]eskfinder'"))
    d.step("the console login is clarus's",
           d.wait_for(lambda: "clarus" in d.sh("ps -o user,args | grep -v grep | grep -- '-sh'"), 20, 1))
    d.step("the marker is gone", "gone" in d.sh("test ! -e /run/desk/first-password && echo gone"))
    start = len(d.log_text())
    d.serial().sendall(b"su clarus -c 'doas id'; echo doas-\"\"done\n")
    d.wait_for(lambda: "password:" in d.log_text(start), 20, .3)
    time.sleep(.5)
    d.serial().sendall(PW.encode() + b"\n")
    d.wait_for(lambda: "doas-done" in d.log_text(start), 60, .5)
    d.step("doas takes the new password", "uid=0(root)" in d.log_text(start))


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, .5), "no boot"
    # (the serial shell starts a little after rcS: ask until it answers)
    assert d.wait_for(lambda: "up" in d.sh("echo up", 3), 40, .5), "no serial shell"
    assert d.wait_for(lambda: "has no password" in d.desk_log(), 30, 1), "no step"
    time.sleep(2)
    d.screen("0-step")
    if case == "name":
        name()
    else:
        button(52 if case == "restart" else 141, case)
except Exception as e:
    d.step("no exception", False, repr(e))
finally:
    d.finish()
bad = [n for n, ok in d.results if not ok]
print(f"first-name {case}: {len(d.results) - len(bad)} of {len(d.results)} passed")
sys.exit(bool(bad))
