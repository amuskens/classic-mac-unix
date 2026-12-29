#!/usr/bin/env python3
"""An installer in a private Mac without the Finder, in QEMU.

  python3 tools/appmacs/installer-shell-test.py [--finder] [--ram 64]
      [--hqx out/ns-inbox/Netscape2.0.hqx] [--out out/installer-shell]

Installers (macbox-local's install mode) now boot with the Linux Toolbox
agent as the startup application, like applications (docs/app-macs.md).
This test installs Netscape Navigator 2.0 from a local Netscape2.0.hqx the
way tools/desktop/finder-installer-test.py does (double-click in the
desktop Finder, Easy Install) and checks:

  - the installer snapshot made at login (now also on a 64 MB Mac) boots
    the agent, not the Finder, and the install resumes from it
  - the installer's window appears; time from the double-click
  - Navigator is installed and published to ~/Mac/Applications
  - quitting the installer shuts the Mac down through Mac OS (the agent's
    ShutDwnPower), not by macbox ending it
  - Navigator's first launch (cold: the Mac's memory follows its own
    partition, so nothing is prepared after an install); time from the
    double-click

--finder runs the same with /etc/macbox/local-finder (the Finder as
before), for comparison. The base is out/system753/finder.dsk with the
agent installed by scripts/install-mac-apps.sh; the console disk is
out/system753/console.dsk.
"""
import argparse, os, re, shutil, subprocess, sys, tarfile, tempfile, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from deskqemu import Desk

p = argparse.ArgumentParser()
p.add_argument("--finder", action="store_true", help="keep the Finder (/etc/macbox/local-finder)")
p.add_argument("--ram", type=int, default=64)
p.add_argument("--icount", default="6")
p.add_argument("--hqx", default="out/ns-inbox/Netscape2.0.hqx")
p.add_argument("--console", default="out/system753/console.dsk")
p.add_argument("--disk", default="out/system753/finder.dsk")
p.add_argument("--out", default=None)
p.add_argument("--kernel", default="out/vmlinux")
p.add_argument("--initrd", default="out/initramfs.cpio.gz")
a = p.parse_args()
mode = "finder" if a.finder else "shell"
out = a.out or f"out/installer-{mode}"
os.makedirs(out, exist_ok=True)

base = os.path.abspath(f"{out}/base.dsk")
shutil.copyfile(a.disk, base)
os.chmod(base, 0o644)
home = tempfile.mkdtemp()
subprocess.run(["scripts/install-mac-apps.sh", base], env=dict(os.environ, HFS_HOME=home),
               check=True, capture_output=True)
shutil.rmtree(home)
with tarfile.open(f"{out}/download.tar", "w", format=tarfile.USTAR_FORMAT) as tar:
    tar.add(a.hqx, "browser.hqx")

# /var/lib/macbox on a disk of its own, as on a hard disk install (the
# test's root file system is in RAM and has no room for the hidden boot)
with open(f"{out}/var.img", "wb") as f:
    f.truncate(64 << 20)
d = Desk(out, [a.console, base, a.console, f"{out}/download.tar", f"{out}/var.img"], kernel=a.kernel, initrd=a.initrd,
         geometry="800x600x24", ram=a.ram, append="desktop macbox rootshell finder-hfs",
         icount=a.icount or None)
times = {}


def uptime():
    return float(d.sh("cut -d' ' -f1 /proc/uptime").split()[0])


def desk_time(pattern):
    """Guest time of the first desk.log line matching pattern."""
    for line in d.desk_log().splitlines():
        m = re.match(r"desk\s+([\d.]+):", line)
        if m and re.search(pattern, line):
            return float(m.group(1))
    return None


try:
    assert d.wait_for(lambda: "rcS: done" in d.log_text(), 400, 1), "Linux did not boot"
    d.serial().sendall(b"\n")
    assert d.wait_for(lambda: "root@copland:" in d.log_text(), 60, 1)
    d.note(d.sh(
        # The test's base is sdb (finder-hfs). Accept it like the fixed base.
        "sed -i -e 's|^base=/var/lib/macbox/appbase.dsk|base=/dev/sdb|' "
        "-e 's|\"$base\" = /var/lib/macbox/appbase.dsk|\"$base\" = /dev/sdb|' /usr/sbin/macbox-local; "
        "mke2fs -q /dev/sde && cp -a /var/lib/macbox /tmp/macbox-lib && mount -t ext2 /dev/sde /var/lib/macbox && "
        "cp -a /tmp/macbox-lib/. /var/lib/macbox/ && chmod 755 /var/lib/macbox; "
        "echo 'Linux Toolbox' > /var/lib/macbox/appbase.shell; chmod 444 /var/lib/macbox/appbase.shell; "
        + ("touch /etc/macbox/local-finder; " if a.finder else "") +
        "grep MemTotal /proc/meminfo; df -k /var/lib/macbox /run"))
    # The login's installer snapshot was made before the lines above: make it again
    d.note(d.sh("i=0; while pgrep -f 'instance warm501' >/dev/null && [ $i -lt 300 ]; do sleep 1; i=$((i+1)); done; "
                "rm -rf /run/desk/installer-501 /var/log/macbox-warm501.log; "
                "su mac -c 'doas -n /usr/sbin/macbox-local --prepare'; echo prepared; "
                "grep -E 'boot blocks|snapshot taken|snapshot [0-9a-f]* written|Finder idle|startup application' "
                "/var/log/macbox-warm501.log; cat /run/desk/installer-501/ready", 400))
    wlog = d.sh("cat /var/log/macbox-warm501.log")
    d.step(f"{mode}: the installer snapshot was made at login", "snapshot taken" in wlog)
    if not a.finder:
        d.step("shell: the installer snapshot boots the agent, not the Finder",
               "startup application Linux Toolbox instead of Finder" in wlog and
               'front app "Linux Toolbox"' in wlog)

    result = d.sh("cd /tmp && tar xf /dev/sdd && chmod 644 browser.hqx && "
                  "su mac -c 'macexpand /tmp/browser.hqx /home/mac/Downloads/Browser' && echo expanded")
    assert "expanded" in result, result
    d.ptr_home()
    d.key("alt-meta_l-l", .8)
    d.screen("downloads")
    d.click(82, 122, double=True)
    time.sleep(.8)
    d.screen("folder")
    d.click(114, 158, double=True)
    # Finder asks where the installer installs: Return is Own MacBox. The
    # timing starts at the answer.
    time.sleep(1.5)
    d.screen("install-where")
    t0 = uptime()
    d.key("ret")
    ok = d.wait_log("/run/desk/desk.log", "app Netscape 2.0 Installer: [1-9].*surfaces", 120, 1)
    t1 = desk_time("app Netscape 2.0 Installer: [1-9].*surfaces")
    times["installer window"] = (t1 - t0) if ok and t1 else None
    d.step(f"{mode}: the installer's window appears", ok,
           f"{times['installer window'] or 0:.1f} s after the double-click")
    blog = d.sh("grep -E 'seeded|restore:|boot blocks|Shell:|Launch event|startup application' /var/log/macbox-box501-*.log")
    d.note(blog)
    d.step(f"{mode}: the install resumed from the installer snapshot", "seeded installer disk" in blog)
    if not a.finder:
        d.step("shell: the agent launched the installer itself", "Shell: application launched" in blog)
    time.sleep(1)
    d.screen("installer")
    d.click(400, 464)  # Continue
    time.sleep(1)
    d.click(560, 420)  # Easy Install to the private System volume
    d.step(f"{mode}: Navigator is installed and published",
           d.wait_for(lambda: "Navigator" in d.sh("cat /home/mac/Mac/Applications/*.macapp 2>/dev/null"), 300, 3))
    time.sleep(2)
    d.screen("installed")
    d.click(565, 340)  # Quit
    time.sleep(1)
    d.click(487, 354)  # Continue Setup Later
    ended = d.wait_log("/var/log/macbox-box501-????????????????.log", "the Mac was shut down", 300, 2)
    blog = d.sh("grep -E 'Shell:|startup application|shut down|toolbox: Mac agent' /var/log/macbox-box501-*.log | tail -8")
    d.note(blog)
    d.step(f"{mode}: quitting the installer ends the Mac", ended)
    if not a.finder:
        d.step("shell: Mac OS shut down (ShutDwnPower), not ended by macbox",
               "Shell: shutting the Mac down" in blog and "Linux Toolbox quit; shutting" not in blog)

    # Navigator's first launch
    d.sh("rm -f /var/log/macbox-box501-????????????????.log")
    assert d.wait_log("/run/desk/desk.log", "client Finder.*window .*Applications", 60, 1)
    d.screen("applications")
    t0 = uptime()
    d.click(152, 190, double=True)  # Navigator's launcher
    ok = d.wait_log("/run/desk/desk.log", "app Netscape Navigator.*: [1-9].*surfaces", 150, 1)
    t1 = desk_time("app Netscape Navigator.*: [1-9].*surfaces")
    times["Navigator window"] = (t1 - t0) if ok and t1 else None
    blog = d.sh("grep -E 'resuming at pc|restore:|boot blocks|Shell:' /var/log/macbox-box501-????????????????.log")
    d.note(blog)
    if not a.finder:
        d.step("shell: Navigator starts without the Finder", "Shell: application launched" in blog)
    d.step(f"{mode}: Navigator's window appears", ok, f"{times['Navigator window'] or 0:.1f} s after the double-click")
    time.sleep(2)
    d.screen("navigator")
finally:
    d.finish()

d.note(f"\n== summary ({mode}; QEMU -icount {a.icount}, {a.ram} MB; guest seconds from the double-click)")
for k, v in times.items():
    d.note(f"{k:20s} {v:6.1f} s" if v is not None else f"{k:20s}    n/a")
failed = [n for n, ok in d.results if not ok]
d.note(f"{len(d.results) - len(failed)}/{len(d.results)} passed" + (": FAILED " + "; ".join(failed) if failed else ""))
sys.exit(1 if failed else 0)
