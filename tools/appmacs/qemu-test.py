#!/usr/bin/env python3
"""End-to-end test of app Macs in QEMU (docs/app-macs.md).

  tools/appmacs/run-test.sh [OUTDIR]     (makes the disks, then runs this)
  python3 tools/appmacs/qemu-test.py [--out out/appmacs-test]

One q800 boot with a root shell on the serial console ("rootshell"; no
console Mac). sda is a 1 MB stand-in for the console Mac's disk, sdb the
app base disk (out/appbase.dsk: System 7.5.3 with SimpleText in the System
Folder) through a qcow2 overlay. Everything runs as user mac through
"doas -n /usr/sbin/macbox-app", as documented. Checks:

  1. refusals: bad names, unknown apps, root without doas, profiles that
     set instance, name the console Mac's disk or can be written by
     others, --screen for someone who is not on the console, a launch
     folder that is a link or belongs to another uid
  2. first launch on the screen (--screen --fg): a cold boot with the
     startup application in the boot blocks, a snapshot with its disk
     layer once SimpleText is up, then a clone of it; the screen shows
     SimpleText (no Finder); file owners, modes and places (deltas outside
     the snapshot folder; the clone is not given the snapshot folder)
  3. Command-Q quits SimpleText and that ends the Mac (exit 80); the
     launch's delta, PRAM, pid file and claim are gone
  4. second launch on the screen: straight from the snapshot; a document
     saved into ~/Mac ("Unix") with Save As stays there; quit again; a
     third launch opens that document
  5. two launches without a screen at once (cold boot + snapshot for that
     variant, then a second launch from it): separate instances, deltas and
     control FIFOs, a screenshot through each FIFO, shared snapshot pages;
     --list, --stop
  6. --forget removes the snapshots; the base disk was never written
     (qemu-img compare of the overlay with out/appbase.dsk)
"""
import argparse, os, re, subprocess, sys, time, traceback
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from qemulib import Qemu, ppm

from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/appmacs-test")
ap.add_argument("--base", default=system_disk("minimal", "out/appbase.dsk"))
ap.add_argument("--console", default="out/appmacs/console.dsk")
ap.add_argument("--ram", type=int, default=256)
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
OUT = os.path.abspath(a.out)
os.makedirs(OUT, exist_ok=True)
results = []
report = open(f"{OUT}/report.txt", "w")


def note(text):
    print(text, flush=True)
    report.write(text + "\n"); report.flush()


def step(name, ok, detail=""):
    results.append((name, bool(ok)))
    note(f"{'PASS' if ok else 'FAIL'}: {name}{(' - ' + detail) if detail else ''}")


ovl = []
for i, d in enumerate([a.console, a.base]):
    o = f"{OUT}/disk{i}.qcow2"
    subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw", "-b", os.path.abspath(d), o], check=True)
    ovl.append((o, "qcow2"))
q = Qemu(OUT, ovl, ram=a.ram)

TOP = "/var/lib/macbox/apps/mac"
APP = "/usr/sbin/macbox-app"


def sh(c, timeout=300):
    out = q.sh(c, timeout)
    return out if out is not None else ""


def as_mac(c, timeout=300):
    """A command as user mac (su from the root console), like a login of mac would run it."""
    c = c.replace("'", "'\\''")
    return sh(f"su -s /bin/sh -c '{c}' mac 2>&1; echo rc=$?", timeout)


def wait_log(log, pattern, timeout, every=3):
    """Wait until the guest file LOG has a line matching PATTERN (grep -E); returns the match or None."""
    end = time.time() + timeout
    while time.time() < end:
        out = sh(f"grep -E -m1 '{pattern}' {log} 2>/dev/null")
        if out.strip():
            return out.strip()
        q.pump(None, every)
    return None


def keys(*ks):
    for k in ks:
        q.monitor("sendkey " + k)
        time.sleep(0.3)


def typ(s):
    for ch in s:
        keys({" ": "spc", ".": "dot"}.get(ch, ("shift-" + ch.lower()) if ch.isupper() else ch))


def white(img, x0, x1, y0, y1):
    """share of white pixels in a rectangle of a PPM image"""
    w, h, px = img
    n = t = 0
    for y in range(y0, y1, 2):
        for x in range(x0, x1, 2):
            i = (y * w + x) * 3
            t += 1
            if px[i] > 240 and px[i + 1] > 240 and px[i + 2] > 240:
                n += 1
    return n / t if t else 0


def dark(img, x0, x1, y0, y1):
    """share of dark (text) pixels in a rectangle of a PPM image"""
    w, h, px = img
    n = t = 0
    for y in range(y0, y1):
        for x in range(x0, x1):
            i = (y * w + x) * 3
            t += 1
            if px[i] < 80 and px[i + 1] < 80 and px[i + 2] < 80:
                n += 1
    return n / t if t else 0


def simpletext_on(img):
    # SimpleText's "untitled" window: white from x 4 to 600, y 40 to 560.
    # The Finder's desktop (and an empty screen with a system alert) is the
    # grey pattern.
    # (800x600 on the frame buffer, 640x480 without a screen)
    w, h, _ = img
    return white(img, 20, w * 29 // 40, 60, h - 60) > 0.97


def screen(name):
    p = q.shot(name)
    return ppm(p)


def guest_shot(ctl, name):
    """Screenshot of a Mac without a screen through its control FIFO, copied to the host."""
    d = os.path.dirname(ctl)
    sh(f"rm -f {d}/{name}.ppm; echo 'screenshot {name}.ppm' > {ctl}; "
       f"for i in $(seq 1 20); do [ -s {d}/{name}.ppm ] && break; sleep 1; done; ls -l {d}/{name}.ppm")
    host = f"{OUT}/{name}.ppm"
    if not q.fetch(f"{d}/{name}.ppm", host):
        return None
    return ppm(host)


rc = 1
try:
    ok = q.pump(b"rcS: done", 600)
    step("Linux boots", ok, f"{time.time() - q.t0:.0f} s")
    q.pump(b"# ", 30)
    time.sleep(2)
    uid = sh("id -u mac").strip()
    note("== setup:\n" + sh(
        # the test's profile: SimpleText's, with the base on sdb
        "sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText; "
        "grep '^disk' /etc/macbox/apps/SimpleText /etc/macbox/prefs; ls -l /etc/macbox/apps /dev/sda /dev/sdb /dev/tty1; "
        "grep -v '^#' /etc/doas.conf; id mac"))

    # ---------------------------------------------------------------- 1
    out = as_mac(f"doas -n {APP} ../../etc/passwd")
    out += as_mac(f"doas -n {APP} 'Simple Text'")
    out += as_mac(f"doas -n {APP} NoSuchApp")
    out += as_mac(f"doas -n {APP} --stop '-x'")
    out += as_mac(f"doas -n {APP} SimpleText --bogus")
    out += sh(f"{APP} SimpleText 2>&1; echo rc=$?")		# root itself, no doas
    out += as_mac(f"{APP} SimpleText")			# not through doas
    note("== bad names and callers:\n" + out)
    step("bad names, unknown apps and options, root, no doas: refused",
         out.count("rc=1") == 7 and out.count("bad application name") == 3 and "no application 'NoSuchApp'" in out
         and "unknown option --bogus" in out and "not as root" in out and "run it with doas" in out)

    out = sh("cd /etc/macbox/apps && "
             "{ cat SimpleText; echo 'instance x'; } > Bad1 && "
             "sed 's#^disk .*#disk /dev/sda#' SimpleText > Bad2 && "
             "cp SimpleText Bad3 && chmod 666 Bad3 && "
             "sed 's#^disk .*#disk /tmp/mine.dsk#' SimpleText > Bad4 && "
             "su -s /bin/sh -c 'touch /tmp/mine.dsk' mac && ls -l Bad*")
    for b in ("Bad1", "Bad2", "Bad3", "Bad4"):
        out += as_mac(f"doas -n {APP} {b}")
    sh("chown root /dev/tty1")
    out += as_mac(f"doas -n {APP} SimpleText --screen")
    sh(f"chown mac /dev/tty1; rm -f /etc/macbox/apps/Bad* /tmp/mine.dsk")
    note("== bad profiles, --screen off the console:\n" + out)
    step("profiles that set instance, use the console disk, are writable or name a user's disk: refused; "
         "--screen only for the console's user",
         out.count("rc=1") == 5 and "must not set instance" in out and "console Mac's disk" in out
         and "can be written by others" in out and "must belong to root" in out and "only the user logged in on the console" in out)

    out = sh(f"mkdir -p {TOP}/launch {TOP}/snap && ln -s /etc {TOP}/launch/SimpleText-1 && ls -l {TOP}/launch")
    out += as_mac(f"doas -n {APP} SimpleText --fg")
    out += sh(f"rm {TOP}/launch/SimpleText-1 && mkdir -m 700 {TOP}/launch/SimpleText-1 && ls -ln {TOP}/launch")
    out += as_mac(f"doas -n {APP} SimpleText --fg")
    out += sh(f"rmdir {TOP}/launch/SimpleText-1; ls /run/macbox; ls -la /etc | grep -c ctl")
    note("== launch folder that is a link / root's:\n" + out)
    step("a launch folder that is a link, or another uid's, is refused (and the claim is released)",
         "is a symbolic link; refusing" in out and "belongs to uid 0" in out and ".claim" not in out)

    # ---------------------------------------------------------------- 2
    log1 = "/var/log/macbox-app-mac-SimpleText-1.log"
    t_start = time.time()
    sh(f"(su -s /bin/sh -c 'doas -n {APP} SimpleText --screen --fg' mac > /tmp/l1.out 2>&1 &); sleep 1")
    m = wait_log(log1, "snapshot taken|macbox-app: .* ended", 900)
    t_snap = time.time() - t_start
    # the clone's "running" line is the second one (the origin logged the first)
    end = time.time() + 300
    while m and time.time() < end and sh(f"grep -c 'startup application SimpleText running' {log1}").strip() != "2":
        q.pump(None, 3)
    # the clone's line comes after "from the snapshot"
    out = sh(f"grep -E '^macbox-app|boot blocks|startup application|snapshot|layer|restore|clone of|overlay:|REFUS' {log1}")
    note("== first launch, log:\n" + out)
    clone_up = bool(re.search(r"from the snapshot.*startup application SimpleText running", out, re.S))
    step("first launch: the boot blocks name SimpleText (not the Finder)",
         "boot blocks: startup application SimpleText instead of Finder" in out)
    step("first launch: snapshot and disk layer taken once SimpleText is up, origin exits",
         "snapshot taken" in out and re.search(r"disk 0 layer \S+SimpleText.msnap.layer", out) is not None
         and "exiting after the snapshot" in out, f"{t_snap:.0f} s after the launch")
    step("first launch: the clone starts from the snapshot with the layer and runs SimpleText", clone_up
         and "snapshot layer with" in out and "clone of a snapshot: instance app%s-SimpleText-1" % uid in out,
         f"{time.time() - t_start:.0f} s after the launch")
    time.sleep(5)
    img = screen("01-first-launch")
    step("the screen shows SimpleText's window (no Finder desktop)", simpletext_on(img))

    out = sh(f"ls -lnR {TOP} | grep -v '^total'; echo; ls -ln /run/macbox; "
             f"for p in $(pidof macbox); do tr '\\0' ' ' < /proc/$p/cmdline; echo; "
             f"grep -E '^(Uid|NoNewPrivs|Seccomp):' /proc/$p/status | tr '\\n\\t' '  '; echo; done")
    note("== files during the first launch:\n" + out)
    snapls = re.search(r"snap/SimpleText-screen:\n(.*?)\n\n", out + "\n\n", re.S)
    snapls = snapls.group(1) if snapls else ""
    step("snapshot and layer are mac's, 0600, in snap/SimpleText-screen; no delta or FIFO there",
         re.search(rf"-rw------- +1 {uid} +\d+ +\d+ .* SimpleText\.msnap\n", snapls + "\n") is not None
         and re.search(rf"-rw------- +1 {uid} .* SimpleText\.msnap\.layer", snapls) is not None
         and "delta" not in snapls and "ctl" not in snapls, snapls.replace("\n", " | "))
    step("the launch's delta is in run/, its FIFO in launch/SimpleText-1/; snap/ and launch/ are root's",
         re.search(rf"-rw------- +1 {uid} .* SimpleText-1\.delta\n", out) is not None
         and re.search(rf"prw------- +1 {uid} .* ctl", out) is not None
         and re.search(r"drwxr-xr-x +\d+ 0 +0 .* snap\n", out) is not None
         and re.search(r"drwxr-xr-x +\d+ 0 +0 .* launch\n", out) is not None)
    cmdl = [l for l in out.split("\n") if "/usr/bin/macbox" in l]
    step("the clone runs as mac, sandboxed, and is not given the snapshot folder",
         bool(cmdl) and "--restore" in cmdl[0] and "--snapshot-dir" not in cmdl[0] and "--snapshot-save" not in cmdl[0]
         and re.search(rf"Uid:\s+{uid}\s", out) is not None and re.search(r"Seccomp:\s+2", out) is not None)

    # ---------------------------------------------------------------- 3
    q.note("Command-Q")
    q.monitor("sendkey meta_l-q")
    m = wait_log(log1, "macbox-app: .* ended after", 120)
    out = sh(f"cat /tmp/l1.out; echo; grep -E 'startup application SimpleText quit' {log1}; echo files:; "
             f"ls {TOP}/run /run/macbox; pidof macbox; echo pids-end")
    note("== after Command-Q:\n" + out)
    step("Command-Q in SimpleText ends its Mac (exit 80)",
         "startup application SimpleText quit; shutting the Mac down" in out and "SimpleText quit (or the Mac was shut down)" in out)
    step("the launch's delta, PRAM, pid file and claim are removed; no macbox left",
         "SimpleText-1.delta" not in out.split("files:")[-1] and f"app{uid}-SimpleText-1" not in out.split("files:")[-1]
         and re.search(r"\npids-end", out) is not None)
    screen("02-after-quit")

    # ---------------------------------------------------------------- 4
    t_start = time.time()
    sh(f"(su -s /bin/sh -c 'doas -n {APP} SimpleText --screen --fg' mac > /tmp/l2.out 2>&1 &); sleep 1")
    m = wait_log(log1, "startup application SimpleText running .*", 300)
    t_up = time.time() - t_start
    out = sh(f"grep -E '^macbox-app|snapshot|restore|startup application' {log1}")
    note("== second launch:\n" + out)
    time.sleep(3)
    img = screen("03-second-launch")
    step("second launch starts from the snapshot (no cold boot) and shows SimpleText",
         m is not None and "cold boot" not in out and "from the snapshot" in out and simpletext_on(img),
         f"SimpleText running {t_up:.1f} s (wall, QEMU) after the launch; {m}")
    # A document saved into the shared folder ("Unix" = ~/Mac). SimpleText's
    # Save As calls FSpDelete on the new file while its forks are open; ExtFS
    # refuses that with fBsyErr, as HFS does (docs/app-macs.md).
    typ("Hello from an app Mac")
    keys("meta_l-s"); time.sleep(2)
    keys("meta_l-d"); time.sleep(1)
    keys("tab"); time.sleep(0.5); typ("Unix"); time.sleep(1)
    keys("ret"); time.sleep(2)
    keys("tab"); time.sleep(0.5)
    keys("meta_l-a"); typ("note1"); time.sleep(0.5)
    keys("ret"); time.sleep(4)
    screen("03b-saved")
    out = sh("ls -la /home/mac/Mac; echo; cat /home/mac/Mac/note1; echo; "
             "stat -c 'owner=%u size=%s %n' /home/mac/Mac/note1 /home/mac/Mac/.rsrc/note1 2>&1")
    note("== after Save as note1 in Unix:\n" + out)
    step("SimpleText's Save As into ~/Mac (Unix) keeps the file, with the text, owned by mac",
         "Hello from an app Mac" in out and f"owner={uid} size=21 /home/mac/Mac/note1" in out)
    q.monitor("sendkey meta_l-q")
    m = wait_log(log1, "macbox-app: .* ended after", 120)
    out = sh(f"cat /tmp/l2.out; pidof macbox; echo pids-end; od -A d -c /home/mac/Mac/.rsrc/note1 | tail -4")
    note("== after the second Command-Q:\n" + out)
    step("second Command-Q ends it as well", "SimpleText quit" in out and re.search(r"\npids-end", out) is not None)
    step("closing the document wrote its resource fork (the 'styl' resource)", "s   t   y   l" in out)

    # ---------------------------------------------------------------- 4b
    # The document from that Mac, opened in another one (a new launch)
    sh(f"(su -s /bin/sh -c 'doas -n {APP} SimpleText --screen --fg' mac > /tmp/l3.out 2>&1 &); sleep 1")
    m = wait_log(log1, "startup application SimpleText running .*", 300)
    time.sleep(3)
    keys("meta_l-o"); time.sleep(2)
    keys("meta_l-d"); time.sleep(1)
    typ("Unix"); time.sleep(1)
    keys("ret"); time.sleep(2)
    typ("note1"); time.sleep(1)
    keys("ret"); time.sleep(5)
    img = screen("03c-opened")
    # the text's first line: dark pixels where an empty window is white
    step("another app Mac opens the saved document (its text is on the screen)",
         m is not None and simpletext_on(img) and dark(img, 12, 160, 44, 60) > 0.05,
         f"dark share of the first line {dark(img, 12, 160, 44, 60):.2f}")
    q.monitor("sendkey meta_l-q")
    m = wait_log(log1, "macbox-app: .* ended after", 120)
    out = sh(f"cat /tmp/l3.out; pidof macbox; echo pids-end; ls -l /home/mac/Mac/note1")
    note("== after the third Command-Q:\n" + out)
    step("third Command-Q ends it; the document is still there", "SimpleText quit" in out
         and re.search(r"\npids-end", out) is not None and "No such file" not in out)

    # ---------------------------------------------------------------- 5
    la, lb = "/var/log/macbox-app-mac-SimpleText-1.log", "/var/log/macbox-app-mac-SimpleText-2.log"
    out = as_mac(f"doas -n {APP} SimpleText")
    note("== headless launch 1:\n" + out)
    wait_log(la, "from the snapshot", 900)
    ok_a = wait_log(la, "startup application SimpleText running .*", 300)
    out = as_mac(f"doas -n {APP} SimpleText")
    note("== headless launch 2:\n" + out)
    ok_b = wait_log(lb, "startup application SimpleText running .*", 300)
    out = sh(f"grep -E '^macbox-app|snapshot taken|layer|clone of|resumed|SimpleText running|idle .* after start' {la} {lb}; "
             f"su -s /bin/sh -c 'doas -n {APP} --list' mac; "
             f"ls -lnR {TOP} | grep -v '^total'; "
             f"for p in $(pidof macbox); do echo \"MEM pid $p $(tr '\\0' ' ' < /proc/$p/cmdline | cut -c1-60)\"; "
             f"grep -E '^(Rss|VmRSS)' /proc/$p/status | tr '\\n\\t' '  '; echo; done; free")
    note("== two launches without a screen:\n" + out)
    # The Macs' RAM: the processes with megabytes resident. Pages of the
    # snapshot are mapped shared (RssShmem/RssFile), the rest is private
    mem = [tuple(int(x) for x in m) for m in
           re.findall(r"VmRSS:\s+(\d+) kB\s+RssAnon:\s+(\d+) kB\s+RssFile:\s+(\d+) kB\s+RssShmem:\s+(\d+) kB", out)]
    big = [m for m in mem if m[0] > 3000]
    step("both clones map the snapshot's pages shared (most of their resident memory is not private)",
         len(big) >= 2 and all(m[2] + m[3] > m[1] for m in big),
         "; ".join(f"VmRSS {m[0]} kB = anon {m[1]} + file {m[2]} + shmem {m[3]}" for m in big))
    step("two headless launches run at once, each its own instance, from the headless snapshot",
         bool(ok_a and ok_b) and f"instance app{uid}-SimpleText-1" in out and f"instance app{uid}-SimpleText-2" in out
         and "running: SimpleText-1" in out and "running: SimpleText-2" in out
         and re.search(r"snap/SimpleText:\n(.*\n)*?.*SimpleText\.msnap\.layer", out) is not None)
    time.sleep(3)
    ia = guest_shot(f"{TOP}/launch/SimpleText-1/ctl", "04-headless-1")
    ib = guest_shot(f"{TOP}/launch/SimpleText-2/ctl", "05-headless-2")
    step("each headless Mac shows SimpleText (screenshots through its own FIFO)",
         ia is not None and ib is not None and simpletext_on(ia) and simpletext_on(ib))
    out = as_mac(f"doas -n {APP} --stop SimpleText")
    time.sleep(8)
    out += sh(f"tail -3 {la} {lb}; ls {TOP}/run /run/macbox; pidof macbox; echo pids-end")
    note("== --stop:\n" + out)
    step("--stop ends both; deltas and claims removed",
         "stopping SimpleText-1" in out and "stopping SimpleText-2" in out and "SimpleText-1.delta" not in out
         and ".claim" not in out and re.search(r"\npids-end", out) is not None)

    # ---------------------------------------------------------------- 6
    out = as_mac(f"doas -n {APP} --forget SimpleText") + sh(f"ls -lR {TOP}/snap")
    note("== --forget:\n" + out)
    step("--forget removes both snapshots and their layers", out.count("removed") == 4 and ".msnap" not in out.split("rc=")[1])
    rc = 0
except SystemExit:
    pass
except Exception:
    note("test error:\n" + traceback.format_exc())
    step("the test ran to the end", False)
finally:
    q.quit()
    if os.path.exists(ovl[1][0]):
        r = subprocess.run(["qemu-img", "compare", "-q", ovl[1][0], os.path.abspath(a.base)])
        step("the base disk was never written (qemu-img compare of its overlay)", r.returncode == 0)
    n_ok = sum(1 for _, ok in results if ok)
    note(f"\n{n_ok}/{len(results)} passed")
    sys.exit(0 if results and all(ok for _, ok in results) else 1)
