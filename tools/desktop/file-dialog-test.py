"""Native Standard File end-to-end test on QEMU q800 (docs/native-file-dialogs.md).

Boots the integrated desktop with a copy of the System 7.5.3 disk that has
SF Probe (tools/sfprobe) in Startup Items. The probe makes six Standard File
calls; the test answers each from the keyboard and checks what the
application got back (the probe's log in the shared folder), what it wrote,
that the custom call kept the Mac's own dialog, and that the last choice is
remembered: selected in the next dialog and written to the user's history.
Then, with the probe on macbox's list, a customised Save dialog goes to the
desktop with the application's own items, and its dialog hook is checked.

From the repo root, after scripts/build.sh and tools/sfprobe/build.sh:
  python3 tools/desktop/file-dialog-test.py [--base images/system753.dsk]
Results, screenshots and logs go to out/file-dialog-test/.
"""
import argparse, os, shutil, subprocess, sys, tempfile, time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

ap = argparse.ArgumentParser()
ap.add_argument("--base", default="images/system753.dsk")
ap.add_argument("--out", default="out/file-dialog-test")
ap.add_argument("--geometry", default="800x600x8")
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)

# The console Mac's disk: a copy of the base with SF Probe in Startup Items
disk = os.path.join(a.out, "console.dsk")
shutil.copyfile(a.base, disk)
home = tempfile.mkdtemp()			# hfsutils keep their state in $HOME
env = dict(os.environ, HOME=home)
subprocess.run(["hmount", disk], env=env, check=True, capture_output=True)
subprocess.run(["hcopy", "-m", "out/sfprobe/SFProbe.bin", ":System Folder:Startup Items:SF Probe"], env=env, check=True)
subprocess.run(["humount"], env=env, check=True)
shutil.rmtree(home)

SHARE = "/home/mac/Mac"
d = Desk(a.out, [disk], geometry=a.geometry, append="desktop macbox showmac rootshell")
failed = False


def check(name, ok, detail=""):
    global failed
    d.step(name, ok, detail)
    if not ok:
        failed = True


def dialogs(kind):
    n = d.sh(f"grep -c 'native {kind} dialog for' /run/desk/desk.log").strip()
    return int(n) if n.isdigit() else 0


def click_in(w, h, x, y):
    """A click at X,Y in the desktop's dialog of W x H over the Mac's window
    (where filedialog.c puts it). The pointer is there for some seconds
    first: the question that grants a place takes no answer in its first."""
    _, mx, my, mw, mh, _ = d.window("Mac OS")
    d.ptr_home(); time.sleep(3)
    d.ptr_to(mx + (mw - w) // 2 + x, max(my + (mh - h) // 3, 22) + y); time.sleep(1.5)
    d.press(); d.release(); time.sleep(2)


def wait_dialog(kind, count, shot):
    ok = d.wait_for(lambda: dialogs(kind) >= count, 420 if count == 1 else 120, 3)
    time.sleep(1.5)		# drawn
    d.screen(shot)
    return ok


try:
    check("Linux boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 300, 2))
    d.serial().sendall(b"\n")
    time.sleep(1)
    # The shared folder: a text file and a picture
    d.sh(f"su mac -c 'mkdir -p {SHARE} && printf \"Dear Mac\\n\" > {SHARE}/Letter.txt && "
         f"printf jpeg > {SHARE}/photo.jpg'")
    # showmac: the console Mac's window is shown and in front (a hidden Mac
    # keeps its own dialogs, since nobody could see the desktop's)
    check("Mac OS window", d.wait_log("/run/desk/desk.log", 'Mac window [0-9]+ "Mac OS"', 120, 2))
    check("Mac OS booted", d.wait_log("/var/log/macbox.log", "Finder idle", 600, 5))
    # Other places (docs/volume-grants.md): a home folder with a paper in
    # it, and things in the home that the Mac must never get
    d.sh("su mac -c 'mkdir -p /home/mac/Documents /home/mac/.private && printf paper > /home/mac/Documents/Paper.txt && "
         "printf secret > /home/mac/.private/key && printf loose > /home/mac/loose.txt'")
    # a disk that comes after the Mac started
    d.sh("mkdir -p /mnt/Stick && mount -t tmpfs none /mnt/Stick && printf song > /mnt/Stick/Song.txt")
    d.sh(f"su mac -c 'touch {SHARE}/sfprobe.places {SHARE}/sfprobe.go'")	# the probe starts
    check("first native Open dialog", wait_dialog("Open", 1, "1-open"))
    d.key("l")				# the shared folder's own folders come first
    time.sleep(1)
    d.key("ret")				# Letter.txt
    check("StandardPutFile asks the desktop", wait_dialog("Save", 1, "2-save"))
    d.key("ret")				# "Probe Out"
    check("SFGetFile asks the desktop", wait_dialog("Open", 2, "3-sfget"))
    d.key("esc")				# cancel
    check("SFPutFile asks the desktop", wait_dialog("Save", 2, "4-sfput"))
    d.key("ret")				# "Old Style"
    check("StandardGetFile with a type list", wait_dialog("Open", 3, "5-text"))
    d.key("ret")				# "Old Style": the last choice is selected
    # 6: CustomGetFile: the Mac's own dialog, in the Mac's window
    time.sleep(8)
    d.screen("6-custom")
    check("CustomGetFile keeps the Mac's dialog", dialogs("Open") == 3)
    d.key("meta_l-dot")			# Cancel in the Mac's dialog
    # 7: a file in the home. Command-D shows the Desktop, which lists the
    # shared folder ("Unix") and the other places: H, Return goes to Home.
    box = "nsenter -t $(macbox-pid | head -1) -m ls -A"
    before = d.sh(f"{box} {SHARE}/Volumes/Home")
    closed = d.sh(f"nsenter -t $(macbox-pid | head -1) -m stat -c '%a %U' {SHARE}/Volumes/Home").strip()
    check("a place not given yet is a closed folder of root's", closed == "700 root", closed)
    check("StandardGetFile for a file in the home", wait_dialog("Open", 4, "7-open"))
    d.key("meta_l-d"); time.sleep(1)
    d.screen("7-desktop")
    d.key("h"); time.sleep(1); d.key("ret"); time.sleep(2)
    d.screen("7-home")
    d.key("d"); time.sleep(1); d.key("ret"); time.sleep(2)	# into Documents
    d.key("ret"); time.sleep(2)		# Paper.txt: the question
    d.screen("7-allow")
    check("nothing is mounted before the user allows it", before.strip() == "" and
          "allowed" not in d.sh("grep places: /run/desk/desk.log"), before)
    # No key allows: Return is Don't Allow and goes back to the dialog.
    d.key("ret"); time.sleep(2)
    check("Return at the question does not allow",
          "allowed" not in d.sh("grep places: /run/desk/desk.log") and dialogs("Open") == 4)
    d.key("ret"); time.sleep(2)		# Paper.txt again: the question again
    # Allow is a click: the alert (330 x 122) is in the middle of the Open
    # dialog (358 x 180), Allow 86 from its right and 32 from its bottom
    click_in(358, 180, 14 + 330 - 86 + 35, 29 + 122 - 32 + 10)
    check("StandardPutFile into the home", wait_dialog("Save", 3, "8-save"))
    d.key("ret")				# "Home Out", in Documents (Standard File's folder)
    # 9: the Mac lists a disk it does not have: the question, by itself
    asked = d.wait_log("/run/desk/desk.log", 'looks into "Stick"', 120, 2)
    time.sleep(1.5)
    d.screen("9-allow")
    check("listing a place the Mac does not have brings the question", asked and
          "Song.txt" not in d.sh(f"{box} {SHARE}/Volumes/Stick"))
    click_in(330, 122, 330 - 86 + 35, 122 - 32 + 10)	# Allow (the question alone is the window)
    done = d.wait_for(lambda: "done" in d.sh(f"cat {SHARE}/sfprobe.log"), 120, 3)
    log = d.sh(f"cat {SHARE}/sfprobe.log")
    d.note("== sfprobe.log:\n" + log)
    check("the probe finished", done)
    lines = {l.split(" ")[0]: l for l in log.splitlines()
             if l[:1].isdigit() and l.split(" ")[1] not in ("read", "write")}
    check("1 StandardGetFile: Letter.txt, TEXT, on the shared volume",
          lines.get("1", "").endswith("good=1 replacing=0 unix=1 dir=2 name=Letter.txt type=TEXT"), lines.get("1", ""))
    check("2 StandardPutFile: Probe Out, new", "good=1 replacing=0 unix=1 dir=2 name=Probe Out" in lines.get("2", ""),
          lines.get("2", ""))
    check("3 SFGetFile: cancelled", lines.get("3", "") == "3 SFGetFile good=0 name=- type=-", lines.get("3", ""))
    check("4 SFPutFile: Old Style", lines.get("4", "") == "4 SFPutFile good=1 name=Old Style", lines.get("4", ""))
    check("5 StandardGetFile TEXT: Old Style, selected from the history",
          "good=1" in lines.get("5", "") and "name=Old Style type=TEXT" in lines.get("5", ""), lines.get("5", ""))
    check("6 CustomGetFile: cancelled in the Mac's dialog", "6 CustomGetFile good=0" in lines.get("6", ""), lines.get("6", ""))
    check("the files the application wrote",
          d.sh(f"cat '{SHARE}/Probe Out' '{SHARE}/Old Style'").strip().splitlines() ==
          ["written by StandardPutFile", "written by SFPutFile"])
    # The history: the user's own file in the home folder, one line for
    # this Mac and application with its last choice
    hist = d.sh("stat -c '%a %U' /home/mac/.desk-file-history; cat /home/mac/.desk-file-history")
    d.note("== .desk-file-history:\n" + hist)
    hl = hist.splitlines()
    check("the history is the user's file (600 mac)", hl[:1] == ["600 mac"], hl[0] if hl else "")
    check("the history holds the last choice",
          len(hl) == 2 and hl[1].split("\t") == [SHARE, "SF Probe", "Volumes/Home/Documents", "Home Out"], repr(hl[1:]))
    nine = [l for l in log.splitlines() if l.startswith("9 list")]
    check("9 the Mac's listing went on in the allowed place", nine == ["9 list err=0 name=Song.txt"], repr(nine))
    # The granted place
    check("7 StandardGetFile: Paper.txt in the home",
          "good=1" in lines.get("7", "") and "name=Paper.txt" in lines.get("7", ""), lines.get("7", ""))
    reads = [l for l in log.splitlines() if l.startswith("7 read")]
    check("7 the application read it", reads == ["7 read err=0 data=paper"], repr(reads))
    writes = [l for l in log.splitlines() if l.startswith("8 write")]
    check("8 the application wrote into the home", writes == ["8 write create=0 open=0"], repr(writes))
    check("8 the file is in the user's Documents, the user's own",
          d.sh("cat '/home/mac/Documents/Home Out'; stat -c '%U' '/home/mac/Documents/Home Out'").split("\n")[:2] ==
          ["written into a granted place", "mac"])
    inside = d.sh(f"{box} {SHARE}/Volumes {SHARE}/Volumes/Home")
    d.note("== the Mac's Volumes folder:\n" + inside)
    names = inside.split()
    check("the Mac has the home's folders, not its dot files, loose files or the share again",
          "Documents" in names and ".private" not in names and "loose.txt" not in names and "Mac" not in names, inside)
    check("outside the Mac, the Volumes folder stays empty", d.sh(f"ls -A {SHARE}/Volumes").strip() == "")
    rec = d.sh("stat -c '%a %U' /var/lib/macbox-settings/501-grants; cat /var/lib/macbox-settings/501-grants")
    check("the grants are in root's record", rec.split("\n")[0] == "600 root" and
          sorted(rec.strip().split("\n")[1:]) == ["main\t/mnt/Stick", "main\thome"], rec)
    # The Mac starts again: it has the place from the start, unasked
    # (and for the last part: SF Probe's creator on the list of applications
    # whose customised dialogs the desktop shows, read when a Mac starts)
    d.sh("printf 'SFPR\\n' > /etc/macbox/native-custom-dialogs; chmod 644 /etc/macbox/native-custom-dialogs")
    d.sh(f"rm -f {SHARE}/sfprobe.go {SHARE}/sfprobe.places; su mac -c 'touch {SHARE}/sfprobe.custom'; macbox-restart")
    again = d.wait_log("/run/desk/desk.log", 'places: "Home" for .* mounted', 300, 5)
    check("a Mac that starts again gets its granted place", again and
          "Documents" in d.sh(f"{box} {SHARE}/Volumes/Home").split(), d.sh(f"{box} {SHARE}/Volumes/Home"))
    # c: a customised Save dialog (CustomPutFile with the probe's DLOG 300
    # and a dialog hook), drawn by the desktop from the DLOG and the live
    # dialog. Its menu has an item the hook adds; item 2 is disabled.
    check("the Mac is up again", d.wait_log("/var/log/macbox.log", "Finder idle", 600, 5))
    d.sh(f"rm -f {SHARE}/sfprobe.log; su mac -c 'touch {SHARE}/sfprobe.go'")
    check("CustomPutFile asks the desktop", wait_dialog("Save", 4, "c-custom"))
    made = d.wait_log("/var/log/macbox.log", "dialog 300 made, its hook called", 30, 1)
    check("macbox made the application's dialog and called its hook", made)
    time.sleep(2)
    d.screen("c-items")
    _, mx, my, mw, mh, _ = d.window("Mac OS")
    dx, dy = mx + (mw - 398) // 2, max(my + (mh - 250) // 3, 22)	# as filedialog.c places it
    def click(x, y):
        d.ptr_home(); time.sleep(3)
        d.ptr_to(dx + 7 + x, dy + 7 + y); time.sleep(1.5)
        d.press(); d.release(); time.sleep(2)
    click(150, 220)				# the Thumbnail checkbox (item 14)
    d.screen("c-check")
    click(150, 192)				# the Format menu (item 13)
    d.screen("c-menu")
    for _ in range(3):				# past the dimmed "Fancy" to "Made by the hook"
        d.key("down"); time.sleep(0.5)
    d.screen("c-menu-last")
    d.key("ret"); time.sleep(3)
    d.screen("c-chosen")
    d.key("ret")				# Save
    # d: a customised Open dialog. The checkbox makes the hook show its menu
    # a little later; the menu follows the selected file (Paper.txt: Raw).
    check("CustomGetFile asks the desktop", wait_dialog("Open", 5, "d-custom"))
    d.wait_log("/var/log/macbox.log", "dialog 301 made, its hook called", 30, 1)
    time.sleep(2)
    click(60, 220)				# Show All Files (item 10)
    d.screen("d-menu")
    d.key("p"); time.sleep(3)			# Paper.txt
    d.screen("d-selected")
    d.key("ret")
    done = d.wait_for(lambda: "done" in d.sh(f"cat {SHARE}/sfprobe.log"), 120, 3)
    log = d.sh(f"cat {SHARE}/sfprobe.log")
    d.note("== sfprobe.log (custom):\n" + log)
    cl = [l for l in log.splitlines() if l.startswith("c ")]
    check("c the probe finished", done)
    check("c CustomPutFile: Custom Out, on the shared volume",
          len(cl) == 2 and "good=1" in cl[0] and "unix=1" in cl[0] and "name=Custom Out" in cl[0], repr(cl[:1]))
    check("c the hook: first and last call, null events, Standard File's refCon, both items used, "
          "the menu item it added, the checkbox it set, the name",
          cl[1:] == ["c hook first=1 last=1 null=1 refcon=1 menu=1 hits=2 format=4 check=1 name=Custom Out"], repr(cl[1:]))
    dl = [l for l in log.splitlines() if l.startswith("d ")]
    check("d CustomGetFile: Paper.txt", len(dl) == 2 and "good=1" in dl[0] and "name=Paper.txt" in dl[0], repr(dl[:1]))
    check("d the hook saw the selected file before Open, and the menu it showed late followed it",
          len(dl) == 2 and "shown=1" in dl[1] and "early=0 format=3" in dl[1], repr(dl[1:]))
    d.note("== desk.log (places):\n" + d.sh("grep places: /run/desk/desk.log"))
    d.note("== desk.log (file dialogs):\n" + d.sh("grep -i 'file dialog' /run/desk/desk.log"))
finally:
    d.note("== macbox (native file dialogs):\n" + d.sh("grep -h -e 'native file' -e _Pack3 /var/log/macbox.log 2>/dev/null | tail -20"))
    d.finish()
print("FAILED" if failed else "PASSED")
sys.exit(1 if failed else 0)
