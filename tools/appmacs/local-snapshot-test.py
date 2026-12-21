#!/usr/bin/env python3
"""Snapshots of private Macs: resume the next launch, in QEMU.

  python3 tools/appmacs/local-snapshot-test.py [--disk out/system753/finder.dsk]
      [--icount 6] [--out out/local-snapshot]

After a private Mac's session ends, macbox-local boots that installation
again out of sight, on a copy of its disk, and keeps an in-place snapshot
of it (docs/app-macs.md, "Private Mac snapshots"). The next launch
resumes from it. This test runs SimpleText the way desk-local does
(macbox-local, then `mactool launch`) and checks:

  1. a cold launch; after Command-Q the hidden boot writes a snapshot
  2. the next launch resumes it (in place, no copy), the window appears
     sooner, a document opens, Command-Q ends it, the disk keeps the
     session's writes and loses the snapshot's mark
  3. a launch while the hidden boot runs stops it and starts cold
  4. a damaged snapshot is not resumed: the old disk comes back and the
     Mac starts cold
  5. "Start with the Finder" changed: the snapshot is discarded; the next
     one is made with the Finder and resumes

The disk is a copy of a Finder app base with the Linux Toolbox agent
installed by scripts/install-mac-apps.sh, as in local-shell-test.py.
"""
import argparse, os, re, shutil, subprocess, sys, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deskqemu import Desk

p = argparse.ArgumentParser()
p.add_argument("--disk", default="out/system753/finder.dsk")
p.add_argument("--out", default="out/local-snapshot")
p.add_argument("--icount", default="6")
p.add_argument("--ram", type=int, default=64, help="guest RAM in MB (snapshots need at least 64)")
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
volume = subprocess.run(["hvol"], env=env, capture_output=True, text=True).stdout
subprocess.run(["humount"], env=env, check=True)
shutil.rmtree(home)
vol = re.search(r'Volume name is "([^"]+)"', volume).group(1)
target = f"{vol}:System Folder:SimpleText"

key = "0400000000000003"
instance = f"box501-{key}"
sdir = f"/var/lib/macbox/{instance}"
log = f"/var/log/macbox-{instance}.log"
wlog = f"/var/log/macbox-{instance}-warm.log"
settings = f"/var/lib/macbox-settings/501-i-{key}"
d = Desk(a.out, [disk] * 2, initrd=a.initrd, kernel=a.kernel, geometry="640x480x8", ram=a.ram,
         append="desktop rootshell", icount=a.icount or None)
rows = []


def running():
    return "yes" in d.sh(f"pgrep -f 'macbox-local {key}' >/dev/null && echo yes")


def launch(tag):
    """Start SimpleText as desk-local does; return (agent s, window s, log)."""
    d.note(f"==== {tag}")
    d.sh(f"rm -f {log} /tmp/launch-{tag}")
    cmd = (f"t0=$(cut -d' ' -f1 /proc/uptime); "
           f"su mac -c 'doas -n /usr/sbin/macbox-local {key} SimpleText app 8 0:0 \"{target}\" {key}' "
           f">/tmp/launch-{tag} 2>&1 & "
           f"i=0; until su mac -c 'MACBOX_INSTANCE={instance} mactool ping' >/dev/null 2>&1 || [ $i -ge 1500 ]; do sleep 0.2; i=$((i+1)); done; "
           f"t1=$(cut -d' ' -f1 /proc/uptime); "
           f"su mac -c 'MACBOX_INSTANCE={instance} mactool launch \"{target}\"'; "
           f"i=0; until grep -q 'sent first active window layout' {log} 2>/dev/null || [ $i -ge 1500 ]; do sleep 0.2; i=$((i+1)); done; "
           f"t2=$(cut -d' ' -f1 /proc/uptime); echo TIMES $t0 $t1 $t2")
    out = d.sh(cmd, 900)
    d.note(out)
    m = re.search(r"TIMES ([\d.]+) ([\d.]+) ([\d.]+)", out)
    t = (float(m.group(2)) - float(m.group(1)), float(m.group(3)) - float(m.group(1))) if m else (None, None)
    lg = d.sh(f"grep -E 'restore|overlay|mark|boot blocks|Shell:|first active window|XPRAM' {log}; cat /tmp/launch-{tag}")
    d.note(lg)
    d.step(f"{tag}: SimpleText's window is on the desktop", "first active window" in lg,
           f"{t[1] or 0:.1f} s after the start (agent up at {t[0] or 0:.1f} s)")
    rows.append((tag, t[0], t[1], "resumed" if "resuming at pc" in lg else "cold"))
    d.screen(f"{tag}-launched")
    return t, lg


def quit_app(tag):
    for _ in range(2):
        d.key("meta_l-q", 2)
        if d.wait_for(lambda: not running(), 120, 3):
            break
    ended = not running()
    d.note(d.sh(f"tail -4 {log}; ls -la {sdir} {sdir}/disk {sdir}/warm 2>&1"))
    d.step(f"{tag}: Command-Q ends the Mac and macbox-local", ended)
    lg = d.sh(f"grep -E 'Shell:|Linux Toolbox quit' {log}")
    if "Shell:" in lg:
        d.step(f"{tag}: Mac OS shut down (the agent's ShutDwnPower), not ended by macbox",
               "Shell: shutting the Mac down" in lg and "Linux Toolbox quit; shutting" not in lg, lg.strip()[-200:])
    if not ended:
        d.note(d.sh(f"pkill -f 'macbox-local {key}'; pkill -f 'instance {instance}'; sleep 5; pgrep -fl macbox"))


def wait_ready(tag):
    ok = d.wait_for(lambda: "ready" in d.sh(f"test -f {sdir}/warm.ready && ! pgrep -f 'macbox-local --warm' >/dev/null && echo ready"), 400, 5)
    d.note(d.sh(f"grep -E 'snapshot|startup application|Finder idle|overlay|refus|FAIL' {wlog} | tail -12; "
                f"cat {sdir}/warm.ready; ls -ls {sdir}/disk {sdir}/warm"))
    d.step(f"{tag}: the hidden boot left a snapshot", ok and "written" in d.sh(f"grep 'snapshot [0-9a-f]* written' {wlog}"))
    return ok


def info(path):
    return d.sh(f"su mac -c '/usr/bin/macbox --overlay-info {path}'").strip()


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 400, 1), "Linux did not boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "root@copland:" in d.log_text(), 60, 1)
    d.note(d.sh(
        "sed -i -e 's|^base=/var/lib/macbox/appbase.dsk|base=/dev/sdb|' "
        "-e 's|\"$base\" = /var/lib/macbox/appbase.dsk|\"$base\" = /dev/sdb|' /usr/sbin/macbox-local; "
        "echo 'Linux Toolbox' > /var/lib/macbox/appbase.shell; chmod 444 /var/lib/macbox/appbase.shell; "
        # (the test's root file system is small; on a hard disk install
        # /var/lib/macbox is on the disk)
        "df -k /var/lib/macbox; cp -a /var/lib/macbox /tmp/macbox-lib && mount -t tmpfs -o size=40m,mode=755 tmpfs /var/lib/macbox && "
        "cp -a /tmp/macbox-lib/. /var/lib/macbox/; df -k /var/lib/macbox; "
        f"rm -rf {sdir} {settings}; grep MemTotal /proc/meminfo; "
        "su mac -c 'mkdir -p ~/Mac && printf \"hello from Linux\\r\" > ~/Mac/note.txt'"))
    time.sleep(5)
    d.ptr_home()

    # 1. Cold launch, then the hidden boot
    cold, _ = launch("cold")
    # MemAvailable through the hidden boot: what it really takes (its reserve)
    d.sh("(while sleep 0.5; do printf '%s %s\\n' $(awk '/^MemAvailable:/ {print $2}' /proc/meminfo) "
         "$(pgrep -f snapshot-in-place >/dev/null && echo W || echo -); done > /tmp/memavail) & echo $! > /tmp/memavail.pid")
    quit_app("cold")
    d.step("cold: a hidden boot starts after the session",
           d.wait_for(lambda: "yes" in d.sh(f"test -e {sdir}/warm.pid -o -e {sdir}/warm.ready && echo yes"), 30, 1))
    wait_ready("cold")
    # Lowest while the hidden boot's macbox runs, against just before it
    # (the session's Mac has gone) and just after it
    mem = d.sh("kill $(cat /tmp/memavail.pid); awk '$2 == \"W\" {if (!n++ ) before = prev; if (!low || $1 < low) low = $1} "
               "$2 == \"-\" {prev = $1; if (n) after = $1} END {print before, low, after, n}' /tmp/memavail").split()
    d.note("MemAvailable before, lowest during and after the hidden boot (KB), samples: " + " ".join(mem))
    before = info(f"{sdir}/disk/system.delta")
    d.note("system.delta: " + before + "\nboot.delta: " + info(f"{sdir}/disk/boot.delta"))

    # 2. Resume, more than two minutes after the snapshot: the agent's
    # "nothing launched" limit must not count the time in between
    time.sleep(150)
    warm, lg = launch("resumed")
    d.step("resumed: macbox-local resumed the in-place snapshot",
           "resuming at pc" in lg and "snapshot not resumed" not in lg)
    if cold[1] and warm[1]:
        d.step("resumed: the window appears sooner than cold", warm[1] < cold[1],
               f"{warm[1]:.1f} s against {cold[1]:.1f} s")
    d.sh(f"su mac -c 'timeout 2 sh -c \"printf \\\"open %s\\\\n\\\" note.txt > {sdir}/ctl-app-{key}\"'")
    d.step("resumed: a document opens in SimpleText", d.wait_log(log, "odoc. for .*note.txt sent to SimpleText", 120, 2))
    time.sleep(3)
    d.screen("resumed-document")
    quit_app("resumed")
    after = info(f"{sdir}/disk/system.delta")
    d.note("system.delta after: " + after + "\n" + d.sh(f"ls -la {sdir}/disk"))
    # Reading a document writes nothing, and macbox ends the Mac without a
    # Mac OS shutdown: the disk may still be exactly the snapshot's (and keep
    # its mark until the next cold boot opens it)
    wrote = "mark cleared" in d.sh(f"grep 'mark cleared' {log}")
    d.step("resumed: no old disk is left, and the mark went with the first write",
           "prev.delta" not in d.sh(f"ls {sdir}/disk") and
           (("snapshot 0000000000000000" in after) == wrote), "written" if wrote else "nothing written")

    # 3. A launch during the hidden boot stops it
    # The hidden boot after a session takes a few seconds; start one by hand
    # (as macbox-local does after a session) and launch while it boots
    wait_ready("resumed")
    out = d.sh(f"su mac -c 'setsid doas -n /usr/sbin/macbox-local --warm {key} SimpleText app 8 0:0 \"{target}\" {key}' "
               f"</dev/null >/dev/null 2>&1 & "
               f"i=0; until pgrep -f 'snapshot-in-place' >/dev/null || [ $i -ge 300 ]; do sleep 0.1; i=$((i+1)); done; "
               f"pgrep -f 'snapshot-in-place' >/dev/null && echo booting", 120)
    d.step("busy: a new hidden boot is running", "booting" in out)
    busy, lg = launch("busy")
    d.step("busy: the launch started cold and the hidden boot is gone",
           "resuming at pc" not in lg and "yes" not in d.sh("pgrep -f 'macbox-local --warm' >/dev/null && echo yes"))
    if not wrote:
        d.step("busy: the cold boot cleared the mark the resumed session left", "carried the mark" in lg)
    quit_app("busy")
    wait_ready("busy")

    # 4. A damaged snapshot
    sysid = d.sh(f"stat -c %i {sdir}/disk/system.delta").strip()
    d.sh(f"su mac -c 'printf XXXXXXXX | dd of={sdir}/warm/Boot.msnap bs=1 seek=8192 conv=notrunc 2>/dev/null'")
    # (the snapshot is the user's: the user may damage it, and then it must not
    # be resumed; warm.ready does not cover its contents)
    bad, lg = launch("damaged")
    d.step("damaged: not resumed; the old disk is back and the Mac starts cold",
           "snapshot not resumed" in lg and "resuming at pc" not in lg and
           d.sh(f"stat -c %i {sdir}/disk/system.delta").strip() == sysid, d.sh(f"ls -la {sdir}/disk"))
    quit_app("damaged")
    wait_ready("damaged")

    # 5. "Start with the Finder" for this installation
    d.sh(f"mkdir -p /var/lib/macbox-settings; echo '0 0 0 0 1' > {settings}")
    fcold, lg = launch("finder-cold")
    d.step("finder-cold: the shell snapshot is not used for a Finder launch",
           "resuming at pc" not in lg and "Shell:" not in lg)
    quit_app("finder-cold")
    wait_ready("finder-cold")
    d.note(d.sh(f"grep -E 'Finder idle|snapshot-when|startupapp' {wlog} | head"))
    fwarm, lg = launch("finder-resumed")
    d.step("finder-resumed: resumed with the Finder", "resuming at pc" in lg and "front app \"Finder\"" in lg)
    quit_app("finder-resumed")
    d.sh(f"rm -f {settings}")
finally:
    d.finish()

d.note("\n== summary (guest seconds from macbox-local's start; QEMU -icount %s, %d MB)" % (a.icount, a.ram))
for tag, t1, t2, how in rows:
    f = lambda v: f"{v:6.1f}" if v is not None else "   n/a"
    d.note(f"{tag:15s} {how:8s} agent answers {f(t1)} s   SimpleText window {f(t2)} s")
failed = [n for n, ok in d.results if not ok]
d.note(f"{len(d.results) - len(failed)}/{len(d.results)} passed" + (": FAILED " + "; ".join(failed) if failed else ""))
sys.exit(1 if failed else 0)
