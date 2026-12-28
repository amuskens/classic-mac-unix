"""The first-password step and passwd's first-password rule in QEMU
(docs/accounts.md, "First password, and doas").

    python3 tools/accounts/first-password-test.py [--out out/first-password]

Two boots of out/vmlinux (or KERNEL) and out/initramfs.cpio.gz (or INITRD)
as built, so mac has no password, with a root shell on the serial port
("rootshell"):

1. "desktop rootshell", 640x480x8. The desktop shows the step and nothing
   runs as uid 501: no socket, no Finder, no session file, the console
   login on tty1 waits. passwd as mac from the serial port, from a new
   session, with tty1 as its standard input and under a pseudo-terminal
   is refused; doas says mac has no password yet. Then the test types into
   the step, with the user name "mac" kept (first-name-test.py changes
   it): an empty password, a mismatch, then a good one. The session
   starts (Finder as mac, the console login, the socket), and doas as mac
   takes that password. Then an account an administrator made without a
   password (bob): Log Out, Log In as bob with no password, the step for
   bob, bob's session.
2. "desktop rootshell" again, and desk ends during the step. First as in
   a shutdown (/run/desk/shutdown, then SIGTERM): the marker stays and
   nothing runs as uid 501. Then S49desktop again, and desk is killed
   (a crash): the text console asks for the password on tty1, as root;
   a mismatch is refused, the password typed twice on QEMU's keyboard
   is set, and only then does the console login go on.
3. "rootshell" only (no desktop, no Mac): tty1 is a text login as mac.
   passwd from the serial port is refused again; typed on tty1 (QEMU's
   keyboard), in its foreground, it sets the first password.

Screenshots and report.txt in OUT. A QEMU timing is not a 68k Mac's.
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk  # noqa: E402

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/first-password")
ap.add_argument("boots", nargs="*", help="desktop, desk-ends, console: only these (they may run side by side)")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
KERNEL = os.environ.get("KERNEL", "out/vmlinux")
INITRD = os.environ.get("INITRD", "out/initramfs.cpio.gz")
PW = "Quadra-610"
BOB = "Centris-650"
UID501 = ("for d in /proc/[0-9]*; do u=$(awk '/^Uid:/ {print $2; exit}' $d/status 2>/dev/null); "
          "[ \"$u\" = 501 ] && echo \"${d#/proc/} $(tr '\\0' ' ' < $d/cmdline)\"; done; echo uid501-end")
REFUSED = "this account has no password yet"


def enter(d, *fields):
    """Type FIELDS into the panel's fields, Tab between them, then Return."""
    for i, field in enumerate(fields):
        if i:
            d.key("tab", .14)
        d.type(field)
    d.key("ret", 1)


def serial_dialog(d, command, answers, done, timeout=60):
    """Type COMMAND on the root serial shell, then each answer once the
    serial log shows its prompt; return the output up to DONE."""
    start = len(d.log_text())
    d.serial().sendall(command.encode() + b"\n")
    for prompt, answer in answers:
        if not d.wait_for(lambda: prompt in d.log_text(start), 30, .5):
            return d.log_text(start)
        time.sleep(.5)
        d.serial().sendall(answer.encode() + b"\n")
    d.wait_for(lambda: done in d.log_text(start), timeout, .5)
    return d.log_text(start)


def refusals(d, tag):
    """passwd as mac anywhere but tty1's foreground: all refused"""
    # (setsid forks and returns at once, and script returns 0 whatever its
    # child does: each case writes passwd's own output and status to a file)
    o = "/tmp/fp-out"
    cases = {
        "the serial port (su)": f"su mac -c 'passwd </dev/null >{o} 2>&1; echo rc=$? >>{o}'",
        "a new session (setsid)": f"setsid su mac -c 'passwd </dev/null >{o} 2>&1; echo rc=$? >>{o}'",
        "tty1 as standard input": f"su mac -c 'passwd </dev/tty1 >{o} 2>&1; echo rc=$? >>{o}' 2>>{o}",
        "tty1 opened in a new session":
            f"setsid su mac -c 'exec 0<>/dev/tty1; passwd >{o} 2>&1; echo rc=$? >>{o}' 2>>{o}",
    }
    if "script" in d.sh("busybox --list | grep -x script"):
        cases["a pseudo-terminal it made (script)"] = \
            f"su mac -c 'script -q -c \"passwd; echo rc=\\$?\" /dev/null' </dev/null >{o} 2>&1"
    for name, cmd in cases.items():
        out = d.sh(f"rm -f {o}; touch {o}; chmod 666 {o}; ({cmd}) </dev/null; sleep 3; cat {o}", 30)
        # (tty1 is root's while its login waits: then the shell cannot even open it)
        ok = (REFUSED in out and re.search(r"rc=[1-9]", out)) or ("tty1" in name and "Permission denied" in out)
        ok = ok and "rc=0" not in out
        d.step(f"{tag}: passwd from {name} is refused", ok and "changed" not in out,
               out.strip().replace("\n", " | ")[:160])
    d.step(f"{tag}: mac still has no password", d.sh("grep -c '^mac::' /etc/shadow").strip() == "1")


def desktop_boot():
    d = Desk(os.path.join(a.out, "desktop"), [], ram=128, geometry="640x480x8", kernel=KERNEL, initrd=INITRD,
             append="desktop rootshell", test_password=False)
    try:
        assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1), "no boot"
        d.serial().sendall(b"\n")
        d.step("S49desktop says it asks first", "asks for a password" in d.log_text())
        d.step("desk asks for mac's first password",
               d.wait_for(lambda: "first password: mac has no password" in d.desk_log(), 30, 1))
        time.sleep(3)
        d.screen("1-step")
        # (b) nothing as uid 501
        procs = d.sh(UID501)
        d.note("uid 501 before the password:\n" + procs)
        d.step("no process runs as uid 501", procs.strip() == "uid501-end", procs.strip()[:200])
        state = d.sh("ls -l /run/desk; cat /run/desk/remote-mode; ps -o pid,user,args | grep -v grep | "
                     "grep -E 'autologin|login|getty|desk|macbox'")
        d.note(state)
        d.step("no desk socket", "socket" not in d.sh("ls /run/desk"))
        d.step("the marker is there", "first-password" in state)
        d.step("Remote Access is off", d.sh("cat /run/desk/remote-mode").strip() == "0")
        d.step("the console login on tty1 waits (root)",
               re.search(r"\d+\s+root\s+.*autologin", state) is not None and "-sh" not in state)
        # (c) passwd from elsewhere, and doas
        refusals(d, "desktop")
        doas = d.sh("su mac -c 'doas id' </dev/null 2>&1", 30)
        d.step("doas: mac has no password yet", "has no password yet" in doas, doas.strip())
        # (a) the step itself
        d.key("tab", .3)           # keep the user name, "mac"
        enter(d, "", "")
        time.sleep(1)
        d.screen("2-empty")
        enter(d, "Quadra-61", "Quadra-16")
        time.sleep(1)
        d.screen("3-mismatch")
        d.step("a mismatch keeps the step", d.sh(UID501).strip() == "uid501-end")
        enter(d, PW, PW)
        ok = d.wait_for(lambda: "yes" in d.sh("pidof deskfinder >/dev/null && echo yes"), 90, 2)
        d.step("after Save the session starts (Finder)", ok)
        log = d.desk_log()
        d.step("desk logged the password set at the screen", "first password: set for mac at the screen" in log)
        d.step("the shadow entry is a SHA-256 hash", d.sh("grep -c '^mac:\\$5\\$' /etc/shadow").strip() == "1")
        d.step("the socket is mac's", d.sh("stat -c %U /run/desk/socket").strip() == "mac")
        d.step("the marker is gone", "gone" in d.sh("test ! -e /run/desk/first-password && echo gone"))
        d.wait_for(lambda: "-sh" in d.sh("ps -o user,args | grep -v grep | grep -- '-sh'"), 20, 2)
        d.note(d.sh("ps -o pid,user,args | grep -v grep | grep -E 'mac|login|desk'"))
        d.step("the console login on tty1 went on", "-sh" in d.sh("ps -o user,args | grep -v grep | grep '^mac.*-sh'"))
        time.sleep(5)
        d.screen("4-session")
        # (the serial port echoes the command: its marker must not match)
        out = serial_dialog(d, "su mac -c 'doas id'; echo doas-\"\"done", [("password:", PW)], "doas-done")
        time.sleep(1)
        d.step("doas as mac with the new password", "uid=0(root)" in out, " | ".join(out.strip().splitlines()[-2:]))
        # 5. An account made without a password: its first login asks.
        d.sh("mkuser bob Bob --admin >/dev/null && passwd -d bob >/dev/null; grep '^bob:' /etc/shadow")
        d.step("bob has no password", d.sh("grep -c '^bob::' /etc/shadow").strip() == "1")
        d.ptr_home()
        d.ptr_to(266, 10)          # Special
        d.press()
        d.ptr_to(266, 28 + 7 * 16)  # Log Out... (Special: four items, a line, Lock Screen, Switch User)
        d.release()
        time.sleep(1)
        d.key("ret", 3)
        d.wait_for(lambda: "gone" in d.sh("test ! -S /run/desk/socket && echo gone"), 40, 2)
        time.sleep(3)
        d.screen("5-login")
        enter(d, "bob", "")
        ok = d.wait_for(lambda: "first password: bob has no password" in d.desk_log(), 30, 1)
        d.step("Log In as bob (no password) shows bob's step", ok)
        time.sleep(2)
        d.screen("6-bob-step")
        procs = d.sh(UID501.replace("501", "502"))
        d.step("nothing runs as bob before", procs.strip() == "uid502-end", procs.strip()[:200])
        enter(d, BOB, BOB)
        ok = d.wait_for(lambda: "bob" in d.sh("stat -c %U /run/desk/socket 2>/dev/null"), 60, 2)
        d.step("bob's session starts after the step", ok and "bob" in d.sh("ps -o user,args | grep '[d]eskfinder'"))
        time.sleep(3)
        d.screen("7-bob-session")
    except Exception as e:
        d.step("no exception", False, repr(e))
        d.screen("failure")
    finally:
        d.finish()
    return d.results


def desk_ends_boot():
    d = Desk(os.path.join(a.out, "desk-ends"), [], ram=128, geometry="640x480x8", kernel=KERNEL, initrd=INITRD,
             append="desktop rootshell", test_password=False)
    desk = "kill -{} $(pidof desk | tr ' ' '\\n' | sort -n | head -1)"
    waiting = r"\d+\s+root\s+.*autologin"
    try:
        assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1), "no boot"
        d.serial().sendall(b"\n")
        time.sleep(3)
        assert d.wait_for(lambda: "first password: mac has no password" in d.desk_log(), 60, 1), "no step"
        # A shutdown during the step (what /etc/init.d/shutdown does first)
        d.sh("touch /run/desk/shutdown; " + desk.format("TERM"))
        d.wait_for(lambda: "gone" in d.sh("pidof desk >/dev/null || echo gone"), 20, 1)
        time.sleep(6)
        state = d.sh("ls -l /run/desk; ps -o pid,user,args | grep -v grep | grep -E 'autologin|login|-sh|desk'")
        d.note("after desk ended in a shutdown:\n" + state)
        d.step("shutdown: the marker stays", "first-password" in state)
        d.step("shutdown: nothing runs as uid 501", d.sh(UID501).strip() == "uid501-end")
        d.step("shutdown: the console login only waits", re.search(waiting, state) is not None and "-sh" not in state)
        # desk again, then a crash during the step
        d.sh("rm -f /run/desk/shutdown; /etc/init.d/S49desktop")
        assert d.wait_for(lambda: "first password: mac has no password" in d.desk_log(), 30, 1), "no step again"
        time.sleep(2)
        d.sh(desk.format("KILL"))
        ok = d.wait_for(lambda: d.sh("cat /run/desk/first-password 2>/dev/null").strip() == "console", 30, 1)
        d.step("crash: S49desktop marks the console to ask", ok)
        time.sleep(5)
        d.screen("1-console-asks")
        d.step("crash: nothing runs as uid 501", d.sh(UID501).strip() == "uid501-end")
        state = d.sh("ps -o pid,user,args | grep -v grep | grep -E 'autologin|login|-sh'")
        d.step("crash: no login as mac yet", re.search(waiting, state) is not None and "-sh" not in state, state.strip())
        d.type("Quadra-610")
        d.key("ret", 1)
        d.type("Quadra-601")
        d.key("ret", 3)
        d.screen("2-console-mismatch")
        d.step("crash: a mismatch at the console is refused",
               d.sh("grep -c '^mac::' /etc/shadow").strip() == "1" and d.sh(UID501).strip() == "uid501-end")
        d.type("short")
        d.key("ret", 1)
        d.type("short")
        d.key("ret", 3)
        d.step("crash: a short password at the console is refused", d.sh("grep -c '^mac::' /etc/shadow").strip() == "1")
        d.type(PW)
        d.key("ret", 1)
        d.type(PW)
        d.key("ret", 3)
        ok = d.wait_for(lambda: "-sh" in d.sh("ps -o user,args | grep -v grep | grep '^mac.*-sh'"), 30, 2)
        d.screen("3-console-done")
        d.step("crash: the password typed at the console is set", d.sh("grep -c '^mac:\\$5\\$' /etc/shadow").strip() == "1")
        d.step("crash: then the console login goes on", ok)
        d.step("crash: the marker is gone", "gone" in d.sh("test ! -e /run/desk/first-password && echo gone"))
    except Exception as e:
        d.step("no exception", False, repr(e))
        d.screen("failure")
    finally:
        d.finish()
    return d.results


def console_boot():
    d = Desk(os.path.join(a.out, "console"), [], ram=64, geometry="640x480x8", kernel=KERNEL, initrd=INITRD,
             append="rootshell", test_password=False)
    try:
        assert d.wait_for(lambda: "rcS: done" in d.log_text(), 120, 1), "no boot"
        d.serial().sendall(b"\n")
        d.wait_for(lambda: "-sh" in d.sh("ps -o user,args | grep -v grep | grep -- '-sh'"), 30, 2)
        d.note(d.sh("ps -o pid,user,args | grep -v grep | grep -E 'sh|login'; ls -l /dev/tty1"))
        d.step("tty1 belongs to mac after login -f", d.sh("stat -c %U /dev/tty1").strip() == "mac")
        refusals(d, "console")
        time.sleep(2)
        d.type("passwd")
        d.key("ret", 3)
        d.screen("1-tty1-passwd")
        d.type(PW)
        d.key("ret", 3)
        d.type(PW)
        d.key("ret", 4)
        d.screen("2-tty1-done")
        d.step("passwd typed on tty1, in its foreground, sets the first password",
               d.sh("grep -c '^mac:\\$5\\$' /etc/shadow").strip() == "1")
        out = d.sh("su mac -c 'passwd' </dev/null 2>&1; echo rc=$?", 30)
        d.step("from the serial port now: BusyBox asks for the old password",
               REFUSED not in out and "Old password" in out, out.strip()[:120])
    except Exception as e:
        d.step("no exception", False, repr(e))
        d.screen("failure")
    finally:
        d.finish()
    return d.results


BOOTS = {"desktop": desktop_boot, "desk-ends": desk_ends_boot, "console": console_boot}
results = [r for b in a.boots or BOOTS for r in BOOTS[b]()]
passed = sum(ok for _, ok in results)
print(f"first-password test: {passed} of {len(results)} passed")
with open(os.path.join(a.out, "summary.txt"), "w") as f:
    for name, ok in results:
        f.write(f"{'PASS' if ok else 'FAIL'}: {name}\n")
    f.write(f"{passed} of {len(results)} passed\n")
sys.exit(0 if passed == len(results) else 1)
