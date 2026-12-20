#!/usr/bin/env python3
"""Working across Macs on the desktop, in QEMU (docs/app-macs.md section 6,
docs/desktop.md "Switching between Macs").

  tools/appmacs/run-across-test.sh [OUTDIR]   (makes the disks, then runs this)

Boots `desktop macbox rootshell` on a q800 (1152x870): the console Mac in a
window (sda: a copy of images/system753.dsk with Linux Toolbox in Startup
Items, scripts/install-mac-apps.sh) and the app base disk on sdb (SimpleText
in its System Folder). The desktop runs for user mac.

Opening (part "open"): double-click Read Me.txt on the Finder's Unix
volume, verify the text in the new SimpleText Mac, then close the document
and repeat to check delivery to that same running Mac.

Switching (part "switch"):
  1. two SimpleText launches using desk-app in duplicate test mode: windows
     "SimpleText" and "SimpleText 2" (the application's name, then a number)
  2. the right-hand window switcher names the front window
  3. choosing "Mac OS" in the switcher brings the console Mac forward
  4. Command-Tab steps through the Macs in the menu's order, the Tab never
     reaches a Mac; Command-Shift-Tab goes back
  5. clipboard handoff: maccopy --desk, then Command-Tab to SimpleText: the
     desktop sends it the clipboard (desk's log), Command-V pastes it, and
     macbox's copy (macpaste --mac) has it; text copied in SimpleText reaches
     the console Mac after Command-Tab (macpaste --mac on the console Mac)
"""
import argparse, os, re, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from host_audio import start_audio
from deskqemu import Desk, dark, white, leftmost_dark, finder_in

from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--interactive", action="store_true", help="show QEMU and leave input to the user")
ap.add_argument("--finder", action="store_true")
ap.add_argument("--import", dest="downloads", action="append", default=[], metavar="FILE")
ap.add_argument("--cdrom", metavar="IMAGE")
ap.add_argument("--out", default="out/across-test")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", default=system_disk("console", "out/across-console.dsk"))
ap.add_argument("--base", help="prepared app disk (Finder needs a mkfinderbase image)")
ap.add_argument("--parts", default="switch,open")
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
parts = a.parts.split(",")
if not set(parts) <= {"open", "switch"}:
    ap.error("parts must be open, switch or both")
if not a.base and a.finder:
    a.base = system_disk("finder")
if not a.base and a.finder:
    # The ordinary test base has only SimpleText in its System Folder.
    os.makedirs(a.out, exist_ok=True)
    finder_base = tempfile.TemporaryDirectory(dir=a.out)
    a.base = os.path.join(finder_base.name, "apps.dsk")
    subprocess.run(["tools/appmacs/mkfinderbase.sh", "images/system753.dsk", a.base,
                    "800x600" if a.interactive else "1152x870"], check=True)
if not a.base:
    a.base = system_disk("minimal", "out/appbase.dsk")
d = Desk(a.out, [a.disk, a.base], geometry="800x600x24" if a.interactive and a.finder else "1152x870x8",
         initrd=a.initrd,
         append="desktop macbox rootshell" + ("" if a.interactive else " showmac"),
         audio_socket=start_audio() if a.interactive else None,
         interactive=a.interactive, hfs=a.disk if a.finder else None, downloads=a.downloads, cdrom=a.cdrom)
step, note, sh = d.step, d.note, d.sh
LOG = "/var/log/macbox-app-mac-SimpleText-%d.log"
SW = d.sw


def launch_simpletext():
    sh("su mac -c 'exec desk-app SimpleText' >/tmp/simpletext-launch 2>&1 & true")


def switch_menu(item=None, shot=None):
    """Open the window switcher at the right end of the bar; choose ITEM
    (0-based row) or nothing"""
    d.ptr_to(SW - 14, 8); d.press(); time.sleep(1)
    if item is not None:
        d.ptr_to(SW - 60, 20 + 16 * item + 8); time.sleep(1)
    img = d.screen(shot) if shot else None
    if item is None:
        d.ptr_to(SW // 2, 300)
    d.release(); time.sleep(1)
    return img


def bar_left(img):
    """left end of the window switcher's title (icon + name) in the bar"""
    # The switcher icon begins one pixel above the adjacent digital clock.
    return leftmost_dark(img, SW - 120, SW - 6, 4, 5)


rc = 1
try:
    t0 = time.time()
    ok = d.wait_for(lambda: "rcS: done" in d.log_text(), 600, 2)
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    if not ok: raise SystemExit
    d.serial().sendall(b"\n"); time.sleep(2)
    uid = sh("id -u mac").strip()
    if a.downloads:
        d.import_files()
    note("== setup:\n" + sh(
        "sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText; "
        "grep -E '^(disk|extfs|#@creator)' /etc/macbox/apps/SimpleText /etc/macbox/prefs; id mac"))
    ok = d.wait_for(lambda: d.window("Mac OS"), 300, 5)
    step("the console Mac opens a window", ok)
    if not ok: raise SystemExit
    _, x0, y0, w, h, _ = d.window("Mac OS")
    if a.interactive:
        note("Linux Finder is ready. Choose Mac OS from the top-left menu to reveal the console.")
        rc = d.qemu.wait()
        raise SystemExit
    ok = d.wait_for(lambda: finder_in(d.screen(), x0, y0, w), 900, 10)
    step("the console Mac reaches the Finder in its window", ok, f"{time.time() - t0:.0f} s after power on")
    if not ok: d.screen("fail-console"); raise SystemExit
    time.sleep(8)
    d.ptr_home()
    # the console Mac to the bottom right, out of the app Macs' way
    nx, ny = SW - w - 4, d.sh_ - h - 4
    d.ptr_to(x0 + 150, y0 - 10); d.press(); d.ptr_to(nx + 150, ny - 10); d.release(); time.sleep(2)
    CON = d.window("Mac OS")
    sh(f"rm -f {LOG % 1} {LOG % 2}")

    if "open" in parts:
        # build753.sh installs SimpleText offline. Let the classic Finder
        # register it in the disposable Desktop database before opening a
        # text file. Older console fixtures may already have it registered.
        opened = sh("""su mac -c 'p=$(mactool catalog | grep ":Apple Extras:SimpleText$" | head -1); """
                    """[ -n "$p" ] && mactool launch "${p%:*}" && echo opened'""")
        if "opened" in opened.splitlines():
            time.sleep(2)
            d.key("meta_l-w", 1)
        # The console window has been moved. The log records initial positions.
        d.click(nx + w - 41, ny + 104, double=True)  # Unix
        time.sleep(3)
        d.screen("open-unix")
        def open_readme():
            # The Linux Finder creates Applications in the share. Read Me.txt
            # is the second icon in this fresh Unix volume.
            d.click(nx + 103, ny + 90, double=True)
        open_readme()
        ok1 = d.wait_log(LOG % 1, "Unix:Read Me.txt sent to SimpleText .*result 0", 120)
        step("Finder opens a shared document in a new SimpleText Mac",
             ok1 and "in SimpleText (a new launch)" in d.desk_log())
        if not ok1:
            note(sh("tail -15 /var/log/macbox.log; tail -10 " + LOG % 1))
            d.screen("fail-open")
            raise SystemExit
        time.sleep(3)
        d.screen("open-readme")
        d.key("meta_l-a", 1)
        d.key("meta_l-c", 2)
        step("SimpleText copied the shared document's contents",
             "This folder is shared" in sh("macpaste --desk"))
        d.key("meta_l-w", 2)
        d.click(nx + 150, ny - 10)
        time.sleep(1)
        open_readme()
        again = d.wait_log(LOG % 1, "Unix:Read Me.txt sent to SimpleText .*result 0", 40, count=2)
        step("Finder reuses the running Mac through its control FIFO",
             again and "in SimpleText (a running launch)" in d.desk_log()
             and d.front() == "SimpleText" and not d.window("SimpleText 2"))
        d.screen("open-again")
        # A symlink in the share must not reach the application.
        sh("ln -s '/home/mac/Mac/Read Me.txt' /home/mac/Mac/link.txt; "
           "timeout 3 sh -c 'echo open link.txt > /var/lib/macbox/apps/mac/launch/SimpleText-1/ctl'")
        step("the running Mac refuses a symbolic link",
             d.wait_log(LOG % 1, "control FIFO.*refused", 15))
        d.key("meta_l-w", 1)
        d.key("meta_l-n", 2)
    else:
        launch_simpletext()
        ok1 = d.wait_log(LOG % 1, "startup application SimpleText running", 300, count=2)
        time.sleep(3)

    if "switch" in parts:
        # Only the automated switching test needs two copies. Leave the
        # default single-instance policy in effect for Finder document opens.
        sh("touch /etc/macbox/allow-duplicates")
        launch_simpletext()
        ok2 = d.wait_log(LOG % 2, "startup application SimpleText running", 300)
        time.sleep(5)
        W1, W2 = d.window("SimpleText"), d.window("SimpleText 2")
        note(f"windows: {d.windows()}")
        step("two launches of SimpleText: windows \"SimpleText\" and \"SimpleText 2\"", ok1 and ok2 and W1 and W2)
        if not (W1 and W2): raise SystemExit

        # ------------------------------------------ window switcher
        img = d.screen("s01-two-simpletexts")
        f1 = d.front(); l_st2 = bar_left(img)
        switch_menu(0, "s02-window-switcher")	# "Mac OS": the first Mac opened
        time.sleep(2)
        f2 = d.front(); img2 = d.screen("s03-console-front"); l_con = bar_left(img2)
        note(f"front {f1!r} -> {f2!r}; title starts at x={l_st2} (\"SimpleText 2\"), x={l_con} (\"Mac OS\")")
        step("choosing the first window in the switcher brings \"Mac OS\" forward",
             f1 == "SimpleText 2" and f2 == "Mac OS")
        step("the menu bar names the front Mac (the title is shorter for \"Mac OS\" than for \"SimpleText 2\")",
             l_st2 and l_con and l_con - l_st2 > 20, f"{l_con} - {l_st2}")
        # ------------------------------------------ Command-Tab
        seq = []
        for k in ("meta_l-tab", "meta_l-tab", "meta_l-tab", "meta_l-shift-tab"):
            d.key(k, 1.0); seq.append(d.front())
        note(f"Command-Tab from \"Mac OS\": {seq}")
        step("Command-Tab steps through the Macs in the order they opened, then the desktop's windows; "
             "Command-Shift-Tab goes back",
             seq[0] == "SimpleText" and seq[1] == "SimpleText 2" and seq[2] not in ("Mac OS", "SimpleText", "SimpleText 2")
             and seq[3] == "SimpleText 2", str(seq))
        # ------------------------------------------ clipboard handoff
        for _ in range(4):
            if d.front() == "Mac OS": break
            d.key("meta_l-tab", 1.0)
        out = sh("printf 'Switched in by Command-Tab' | maccopy --desk; echo rc=$?")
        n0 = len(re.findall(r"sent to SimpleText \(", d.desk_log()))
        d.key("meta_l-tab", 2.0)		# -> SimpleText
        log = d.desk_log()
        sent = len(re.findall(r"clipboard \d+ \(\d+ bytes\) sent to SimpleText \(", log)) > n0
        d.key("meta_l-v", 2.0)
        img = d.screen("s04-pasted")
        sock1 = f"/run/macbox/{uid}/app{uid}-SimpleText-1/toolbox"
        out2 = sh(f"MACBOX_TOOLBOX={sock1} macpaste --mac; echo; echo rc=$?")
        note(f"== Command-Tab to SimpleText after maccopy --desk:\n{out}\n{out2}")
        step("Command-Tab hands the clipboard to the Mac it brings forward (desk sends it, Command-V pastes it)",
             d.front() == "SimpleText" and sent and "Switched in by Command-Tab" in out2)
        # copy in SimpleText, Command-Tab on to the console Mac
        d.key("meta_l-a", 1); d.type("From SimpleText"); d.key("meta_l-a", 1); d.key("meta_l-c", 2)
        for _ in range(5):
            if d.front() == "Mac OS": break
            d.key("meta_l-tab", 1.5)
        time.sleep(3)
        out = sh(f"macpaste --desk; echo; MACBOX_TOOLBOX=/run/macbox/{uid}/main/toolbox macpaste --mac; echo; echo rc=$?")
        note("== copied in SimpleText, Command-Tab to the console Mac:\n" + out)
        step("text copied in SimpleText reaches the desktop and, after Command-Tab, the console Mac",
             d.front() == "Mac OS" and out.count("From SimpleText") >= 2)
        d.screen("s05-console-front")
    rc = 0
except SystemExit:
    pass
except Exception:
    import traceback
    note("test error:\n" + traceback.format_exc())
    step("the test ran to the end", False)
finally:
    d.finish()
    import subprocess
    r = subprocess.run(["qemu-img", "compare", "-q", d.ovls[1], os.path.abspath(a.base)])
    step("the app base disk was never written (qemu-img compare of its overlay)", r.returncode == 0)
    n_ok = sum(1 for _, ok in d.results if ok)
    note(f"\n{n_ok}/{len(d.results)} passed")
    raise SystemExit(0 if rc == 0 and d.results and all(ok for _, ok in d.results) else 1)
