#!/usr/bin/env python3
"""A Finder-launched private Mac with and without the Finder, in QEMU.

  python3 tools/appmacs/local-shell-test.py [--disk out/system753/finder.dsk]
      [--icount 6] [--out out/local-shell]

macbox-local starts an installed or local application in a private Mac
(docs/app-macs.md). With /var/lib/macbox/appbase.shell it boots with the
Linux Toolbox agent as the startup application instead of the Finder; with
"Start with the Finder" in its MacBox Settings (or root's
/etc/macbox/local-finder) it keeps the Finder. This test runs
SimpleText both ways on the desktop, the way desk-local does
(macbox-local, then `mactool launch`), and checks for each:

  - the boot blocks name the agent (shell) or nothing changed (Finder)
  - SimpleText's window reaches the desktop; time from the start
  - a document in ~/Mac opens in SimpleText through the control FIFO
    (desk-local's "open REL"), never in the agent
  - Command-Q in SimpleText ends the Mac and macbox-local
  - the Mac's own disk delta, as the next launch would reuse it

The disk is a copy of a Finder app base (System Folder with SimpleText and
the Finder) with the agent installed by scripts/install-mac-apps.sh, in
Startup Items and in the System Folder.
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deskqemu import Desk

p = argparse.ArgumentParser()
p.add_argument("--disk", default="out/system753/finder.dsk")
p.add_argument("--out", default="out/local-shell")
p.add_argument("--icount", default="6")
p.add_argument("--kernel", default="out/vmlinux")
p.add_argument("--initrd", default="out/initramfs.cpio.gz")
a = p.parse_args()
os.makedirs(a.out, exist_ok=True)

disk = os.path.abspath(f"{a.out}/base.dsk")
shutil.copyfile(a.disk, disk)
os.chmod(disk, 0o644)
home = tempfile.mkdtemp()
subprocess.run(["scripts/install-mac-apps.sh", disk], env=dict(os.environ, HFS_HOME=home),
               check=True, capture_output=True)
env = dict(os.environ, HOME=home)
subprocess.run(["hmount", disk], env=env, check=True, capture_output=True)
listing = subprocess.run(["hls", "-l", ":System Folder"], env=env, capture_output=True, text=True).stdout
volume = subprocess.run(["hvol"], env=env, capture_output=True, text=True).stdout
subprocess.run(["humount"], env=env, check=True)
shutil.rmtree(home)
assert re.search(r"APPL/LTBX .* Linux Toolbox$", listing, re.M), listing
assert re.search(r"APPL/ttxt .* SimpleText$", listing, re.M), listing
vol = re.search(r'Volume name is "([^"]+)"', volume).group(1)
target = f"{vol}:System Folder:SimpleText"

key = "0400000000000002"
instance = f"box501-{key}"
log = f"/var/log/macbox-{instance}.log"
d = Desk(a.out, [disk] * 2, initrd=a.initrd, kernel=a.kernel, geometry="640x480x8", ram=48,
         append="desktop rootshell", icount=a.icount or None)
rows = {}
try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 400, 1), "Linux did not boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "root@copland:" in d.log_text(), 60, 1)
    # The test's base is sdb. Accept it like the fixed base, as the shell
    # marker make-hda.sh writes for a base with the agent in its System Folder.
    d.note(d.sh(
        "sed -i -e 's|^base=/var/lib/macbox/appbase.dsk|base=/dev/sdb|' "
        "-e 's|\"$base\" = /var/lib/macbox/appbase.dsk|\"$base\" = /dev/sdb|' /usr/sbin/macbox-local; "
        "echo 'Linux Toolbox' > /var/lib/macbox/appbase.shell; chmod 444 /var/lib/macbox/appbase.shell; "
        "grep -n 'startupapp\\|^base=' /usr/sbin/macbox-local; "
        "su mac -c 'mkdir -p ~/Mac && printf \"hello from Linux\\r\" > ~/Mac/note.txt'"))

    # The setting in MacBox Settings, for this installation's key
    time.sleep(5)		# the desktop accepts clients a little after the shell
    d.ptr_home()
    d.sh(f"su mac -c 'desk box-settings i-{key} SimpleText 0 no'")
    time.sleep(2)
    d.screen("settings-panel")
    d.key("esc", 2)

    for mode in ("shell", "finder"):
        d.note(f"==== {mode}")
        # MacBox Settings' "Start with the Finder" (the fifth number)
        settings = f"/var/lib/macbox-settings/501-i-{key}"
        if mode == "shell":
            d.sh(f"rm -f {settings}")
        else:
            d.sh(f"mkdir -p /var/lib/macbox-settings; echo '0 0 0 0 1' > {settings}")
        answer = d.sh(f"desk box-finder 501 i-{key}").strip()
        d.step(f"{mode}: desk box-finder says {'shell' if mode == 'shell' else 'finder'}",
               answer == ("shell" if mode == "shell" else "finder"), answer)
        d.sh(f"rm -rf /var/lib/macbox/{instance} {log}")
        cmd = (f"t0=$(cut -d' ' -f1 /proc/uptime); "
               f"su mac -c 'doas -n /usr/sbin/macbox-local {key} SimpleText app 8 0:0 \"{target}\" {key}' "
               f">/tmp/launch-{mode} 2>&1 & "
               f"i=0; until su mac -c 'MACBOX_INSTANCE={instance} mactool ping' >/dev/null 2>&1 || [ $i -ge 1500 ]; do sleep 0.2; i=$((i+1)); done; "
               f"t1=$(cut -d' ' -f1 /proc/uptime); "
               f"su mac -c 'MACBOX_INSTANCE={instance} mactool launch \"{target}\"'; "
               f"i=0; until grep -q 'sent first active window layout' {log} 2>/dev/null || [ $i -ge 1500 ]; do sleep 0.2; i=$((i+1)); done; "
               f"t2=$(cut -d' ' -f1 /proc/uptime); echo TIMES $t0 $t1 $t2")
        out = d.sh(cmd, 900)
        d.note(out)
        m = re.search(r"TIMES ([\d.]+) ([\d.]+) ([\d.]+)", out)
        r = rows[mode] = {}
        if m:
            t0, t1, t2 = map(float, m.groups())
            r["agent"], r["window"] = t1 - t0, t2 - t0
        lg = d.sh(f"grep -E 'boot blocks|startup application|Shell:|agent|first active window|Startup item' {log}")
        d.note(lg)
        if mode == "shell":
            d.step("shell: the boot blocks name Linux Toolbox", "startup application Linux Toolbox instead of Finder" in lg)
            d.step("shell: the agent launched SimpleText itself", "Shell: application launched" in lg)
        else:
            d.step("finder: the Finder boots (no startupapp)", "boot blocks" not in lg and "Launch event sent to Finder" in lg)
        d.step(f"{mode}: SimpleText's window is on the desktop", "first active window" in lg,
               f"{r.get('window', 0):.1f} s after the start (agent up at {r.get('agent', 0):.1f} s)")
        d.screen(f"{mode}-launched")

        # A document, the way desk-local opens one in a running Mac
        out = d.sh(f"su mac -c 'timeout 2 sh -c \"printf \\\"open %s\\\\n\\\" note.txt > /var/lib/macbox/{instance}/ctl-app-{key}\"'; echo rc=$?")
        ok = d.wait_log(log, "odoc. for .*note.txt sent to SimpleText", 120, 2)
        d.note(out + d.sh(f"grep -E 'open' {log}"))
        d.step(f"{mode}: a document opens in SimpleText, not in the agent", ok)
        time.sleep(3)
        d.screen(f"{mode}-document")

        # Command-Q twice: the document, then SimpleText (nothing to save)
        d.key("meta_l-q", 2)
        ended = d.wait_for(lambda: "ended" in d.sh(f"pgrep -f 'macbox-local {key}' >/dev/null || echo ended"), 120, 3)
        if not ended:
            d.key("meta_l-q", 2)
            ended = d.wait_for(lambda: "ended" in d.sh(f"pgrep -f 'macbox-local {key}' >/dev/null || echo ended"), 120, 3)
        lg = d.sh(f"tail -6 {log}; cat /tmp/launch-{mode}; ls -l /var/lib/macbox/{instance}/disk")
        d.note(lg)
        d.step(f"{mode}: Command-Q ends SimpleText, the Mac and macbox-local", bool(ended) and
               ("Shell: shutting the Mac down" in d.sh(f"grep Shell: {log}") and
                    "Linux Toolbox quit; shutting" not in lg if mode == "shell" else True))
        d.screen(f"{mode}-after-quit")
        if not ended:	# leave nothing running for the next mode
            d.note(d.sh(f"pkill -f 'macbox-local {key}'; pkill -f 'instance {instance}'; sleep 5; pgrep -fl macbox"))
finally:
    d.finish()

d.note("\n== summary (guest uptime seconds from macbox-local's start; QEMU -icount %s)" % a.icount)
for mode, r in rows.items():
    d.note(f"{mode:7s} agent answers {r.get('agent', float('nan')):6.1f} s   SimpleText window {r.get('window', float('nan')):6.1f} s")
failed = [n for n, ok in d.results if not ok]
d.note(f"{len(d.results) - len(failed)}/{len(d.results)} passed" + (": FAILED " + "; ".join(failed) if failed else ""))
sys.exit(1 if failed else 0)
