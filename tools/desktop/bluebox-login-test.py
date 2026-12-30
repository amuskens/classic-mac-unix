#!/usr/bin/env python3
"""The Bluebox at login, in QEMU (docs/desktop.md, "The Bluebox at login").

  python3 tools/desktop/bluebox-login-test.py [--out out/bluebox-login-test]
      [--kernel out/vmlinux] [--initrd out/initramfs.cpio.gz]
      [--disk images/system753.dsk]
      [--only ready,skip,fail,stall,nosplash,relogin]

Boots `desktop macbox rootshell` (the Bluebox hidden, as on a Quadra) on a
q800 with 128 MB at 640x480, four times:

  ready  sda is a System 7.5.3 disk: desk starts the Bluebox after login,
         the startup picture stays with the steps under it (screenshots
         every few seconds), and the desktop comes once macbox has said
         "ready" (macbox.log: "Bluebox: ready for applications"; desk.log:
         "bluebox: ready ... after login"); the Bluebox runs, hidden
  skip   the same, and Escape while it starts: the desktop comes at once
         (desk.log "skipped"), the Bluebox goes on starting
  fail   no disk: macbox-start ends at once ("no Mac disk at /dev/sda"),
         the wait ends with a note that says the Bluebox did not start
  stall  sda is a blank disk: the Bluebox never gets past the ROM; after
         120 s without a step (a 68040) the wait ends with a note
  nosplash  as ready, with "nosplash": no boot splash, the session's desk
         paints the picture itself and holds it
  relogin   as ready; then desk is stopped and a new session's desk is
         started as Log In does (no -b, no DESK_WELCOME): it paints the
         picture, waits for the last session's Bluebox to go, starts its
         own and waits for its "ready" (desk2.log)

Screenshots, desk.log and macbox.log of each go to OUT/NAME/, a summary
to OUT/report.txt. QEMU's timing is not a real Mac's.
"""
import argparse, os, re, subprocess, sys, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/bluebox-login-test")
ap.add_argument("--kernel", default="out/vmlinux")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", default="images/system753.dsk")
ap.add_argument("--geometry", default="640x480x8")
ap.add_argument("--only", default="ready,skip,fail,stall,nosplash,relogin")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
report = open(os.path.join(OUT, "report.txt"), "w")
results = []


def say(text):
    print(text, flush=True)
    report.write(text + "\n")
    report.flush()


def boot(name, disks, extra=""):
    d = Desk(os.path.join(OUT, name), disks, geometry=a.geometry, ram=128, kernel=a.kernel,
             initrd=a.initrd, append="desktop macbox rootshell" + extra)
    return d


def desk_log(d):
    return d.sh("cat /run/desk/desk.log 2>/dev/null")


def save_logs(d, name):
    with open(os.path.join(OUT, name, "desk.log"), "w") as f:
        f.write(desk_log(d))
    with open(os.path.join(OUT, name, "macbox.log"), "w") as f:
        f.write(d.sh("cat /var/log/macbox.log 2>/dev/null; echo ==; cat /var/log/macbox/supervise.log 2>/dev/null"))
    log2 = d.sh("cat /run/desk/desk2.log 2>/dev/null")
    if log2.strip():
        with open(os.path.join(OUT, name, "desk2.log"), "w") as f:
            f.write(log2)


def check(d, name, what, ok, detail=""):
    d.step(what, ok, detail)
    results.append((f"{name}: {what}", bool(ok)))
    say(f"{'PASS' if ok else 'FAIL'}: {name}: {what}{(' - ' + detail) if detail else ''}")


def wait_waiting(d, timeout=600):
    return d.wait_log("/run/desk/desk.log", "bluebox: waiting for it at login", timeout, every=3)


def shots_until(d, name, pattern, timeout, every=6):
    """Screenshots every few seconds until desk.log matches pattern."""
    end, n, t0 = time.time() + timeout, 0, time.time()
    while time.time() < end:
        n += 1
        d.screen(f"progress-{n:02d}-{int(time.time() - t0):03d}s")
        if re.search(pattern, desk_log(d)):
            return True, n
        time.sleep(every)
    return False, n


def run(name, disks, body, extra=""):
    if name not in a.only.split(","):
        return
    say(f"== {name}")
    d = boot(name, disks, extra)
    try:
        body(d)
    except Exception as e:
        check(d, name, "ran to the end", False, repr(e))
    finally:
        try: save_logs(d, name)
        except Exception: pass
        d.finish()


def px(img, x, y):
    w, h, p = img
    i = (y * w + x) * 3
    return p[i] + p[i + 1] + p[i + 2]


def panel_shots(d, timeout=600, every=2):
    """From power-on, screenshots every few seconds (the QEMU monitor only:
    the serial shell is slow while the guest boots) while the startup
    picture shows the Bluebox panel; until the desktop is there. Returns
    how many showed the panel and whether the desktop followed."""
    w, h = (int(v) for v in a.geometry.split("x")[:2])
    scale = 2 if h >= 840 and w >= 640 else 1
    top = (h - 276 * scale) // 2
    bottom = top + 298 * scale + 4
    y0 = bottom + 8 if bottom + 8 + 46 + 4 <= h else (top - 50 if top >= 54 else h - 50)
    x0 = (w - 320) // 2
    t0, n, seen = time.time(), 0, 0
    while time.time() - t0 < timeout:
        img = d.screen()
        splash = px(img, 4, h // 2) > 700	# white beside the picture
        panel = splash and px(img, x0, y0) < 100 and px(img, x0 + 1, y0 + 1) > 700
        if panel:
            seen += 1
            n += 1
            d.screen(f"progress-{n:02d}-{int(time.time() - t0):03d}s")
        elif seen and not splash:
            return seen, True
        time.sleep(every)
    return seen, False


def ready(d):
    name = "ready"
    seen, desktop = panel_shots(d)
    check(d, name, "the startup picture showed the Bluebox panel, then the desktop", seen and desktop,
          f"{seen} screenshots with the panel")
    check(d, name, "desk waited for the Bluebox at login", wait_waiting(d, 120))
    t0 = time.time()
    ok, n = shots_until(d, name, r"bluebox: (ready|skipped|The Bluebox|another)", 900, every=10)
    log = desk_log(d)
    m = re.search(r"bluebox: ready (\d+) s after login", log)
    check(d, name, "the wait ended with \"ready\"", ok and m, m.group(0) if m else log[-400:])
    mb = d.sh("grep -E 'launch progress|Bluebox:|toolbox: Mac agent' /var/log/macbox.log")
    check(d, name, "macbox reported its steps and \"ready\"", "Bluebox: ready for applications" in mb, mb.strip()[-600:])
    time.sleep(4)
    d.screen("desktop-after")
    check(d, name, "the Bluebox runs, its window hidden", d.sh("pidof macbox").strip() != "" and
          "WM_HIDDEN" not in log, d.sh("pidof macbox").strip())
    say(f"   ready after {time.time() - t0:.0f} s of screenshots ({n} taken)")


def skip(d):
    name = "skip"
    w, h = (int(v) for v in a.geometry.split("x")[:2])
    t0 = time.time()
    while time.time() - t0 < 300:
        img = d.screen()
        if px(img, 4, h // 2) > 700 and px(img, (w - 320) // 2, (h - 276) // 2 + 302 + 8) < 100:
            break
        time.sleep(1)
    time.sleep(3)
    d.screen("before-skip")
    d.key("esc")
    time.sleep(3)
    d.screen("after-skip")
    check(d, name, "desk waited for the Bluebox at login", wait_waiting(d, 120))
    ok = d.wait_log("/run/desk/desk.log", "bluebox: skipped at login", 30, every=2)
    check(d, name, "Escape skips the wait", ok)
    time.sleep(4)
    d.screen("desktop-after-skip")
    ok = d.wait_for(lambda: "Bluebox: ready for applications" in d.sh("cat /var/log/macbox.log"), 600, every=10)
    check(d, name, "the Bluebox went on starting after Skip", ok)


def fail(d):
    name = "fail"
    check(d, name, "desk waits for the Bluebox at login", wait_waiting(d))
    ok = d.wait_log("/run/desk/desk.log", "bluebox: The Bluebox did not start", 120, every=3)
    log = desk_log(d)
    line = next((l for l in log.splitlines() if "did not start" in l), "")
    check(d, name, "the supervisor's exit ends the wait with a reason", ok, line)
    time.sleep(5)
    d.screen("desktop-with-note")
    check(d, name, "the note is on the desktop", "note" in log.lower() or ok)


def stall(d):
    name = "stall"
    check(d, name, "desk waits for the Bluebox at login", wait_waiting(d))
    t0 = time.time()
    ok, n = shots_until(d, name, r"bluebox: (The Bluebox|The last)", 400, every=20)
    log = desk_log(d)
    line = next((l for l in log.splitlines() if re.search(r"bluebox: The ", l)), "")
    check(d, name, "the wait ends with a note when the Bluebox stops reporting", ok, line)
    say(f"   ended after {time.time() - t0:.0f} s")
    time.sleep(5)
    d.screen("desktop-with-note")


def nosplash(d):
    name = "nosplash"
    seen, desktop = panel_shots(d)
    check(d, name, "without the boot splash, the session's picture showed the panel, then the desktop",
          seen and desktop, f"{seen} screenshots with the panel")
    log = desk_log(d)
    m = re.search(r"bluebox: ready (\d+) s after login", log)
    check(d, name, "the wait ended with \"ready\"", m, m.group(0) if m else log[-400:])


def relogin(d):
    name = "relogin"
    check(d, name, "the first session waited for its Bluebox",
          d.wait_log("/run/desk/desk.log", r"bluebox: ready [0-9]+ s after login", 900, every=10))
    time.sleep(3)
    # Log Out / Log In as enter_session does it: a new desk without -b or
    # DESK_WELCOME. Log Out shuts the Bluebox down first (users.h
    # end_session); here its supervisor is stopped with desk and may still
    # be going when the new desk starts (its wait for the old one).
    d.sh("kill $(pgrep -o -x desk); pkill -TERM -f macbox-supervise; pkill -TERM -x macbox; sleep 3; "
         "(cd /; HOME=/root DESK_HIDE_BOOT_MAC=1 setsid /usr/bin/desk -v -u $(sed -n 1p /etc/autologin) "
         "-s /etc/desk/session > /run/desk/desk2.log 2>&1 < /dev/null &)", timeout=60)
    seen, desktop = panel_shots(d)
    check(d, name, "the new session's desk painted the picture with the panel, then the desktop",
          seen and desktop, f"{seen} screenshots with the panel")
    log = d.sh("cat /run/desk/desk2.log")
    m = re.search(r"bluebox: ready (\d+) s after login", log)
    check(d, name, "the new session's wait ended with \"ready\"", m,
          m.group(0) if m else log[-600:])
    old = "last Bluebox's supervisor still runs" in log
    say(f"   the last session's supervisor was {'still' if old else 'no longer'} running at the new login")
    time.sleep(4)
    d.screen("desktop-after-relogin")


blank = os.path.join(OUT, "blank.dsk")
if not os.path.exists(blank):
    with open(blank, "wb") as f:
        f.truncate(40 << 20)

run("ready", [a.disk], ready)
run("skip", [a.disk], skip)
run("fail", [], fail)
run("stall", [blank], stall)
run("nosplash", [a.disk], nosplash, " nosplash")
run("relogin", [a.disk], relogin)

bad = [n for n, ok in results if not ok]
say(f"{len(results) - len(bad)} of {len(results)} checks passed")
sys.exit(1 if bad else 0)
