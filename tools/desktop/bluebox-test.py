#!/usr/bin/env python3
"""The Bluebox and the one-launch choice of where a Mac application runs,
in QEMU (docs/control-panels.md "Sharing the Bluebox", docs/desktop.md
"Installing classic applications").

  tools/appmacs/run-across-test.sh makes the disks this test uses
  (out/across-console.dsk, out/appbase.dsk); then:
  python3 tools/desktop/bluebox-test.py [--out out/bluebox-test]

Boots `desktop macbox rootshell showmac` on a q800 (1152x870): the Bluebox
in a window (sda: images/system753.dsk with Linux Toolbox in Startup Items)
and the app base disk on sdb (SimpleText in its System Folder).

  1. the Bluebox's window is called "Bluebox" (apple-menu.png is a
     screenshot of the Apple menu for a person to look at; it is not checked)
  2. `desk box-route` answers as saved, and "bluebox" / "private" override
     it for one request; any other word is refused
  3. DESK_ROUTE=private desk-app SimpleText opens SimpleText in a MacBox of
     its own (its own window)
  4. DESK_ROUTE=bluebox desk-app SimpleText opens it in the Bluebox (the
     Bluebox's agent launches it; no window of its own)
  5. an installer opened with DESK_ROUTE=bluebox runs in the Bluebox:
     desk-local takes the Bluebox's catalog, has its Finder open the
     installer, and keeps watching the catalog
  6. as a 68030 with room for the Bluebox and app Macs (S05machine's file
     changed to say so), an application in Mac with nothing saved runs in
     the Bluebox, while a staged copy and a profile keep their own MacBox,
     and a saved "Its own MacBox" (0 0 0) keeps its choice; with 13 to 24
     MB it keeps its own MacBox
"""
import argparse, os, shutil, subprocess, sys, tarfile, tempfile, time
sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "appmacs"))
from deskqemu import Desk, finder_in
from system753 import disk as system_disk

ap = argparse.ArgumentParser()
ap.add_argument("--out", default="out/bluebox-test")
ap.add_argument("--initrd", default="out/initramfs.cpio.gz")
ap.add_argument("--disk", default=system_disk("console", "out/across-console.dsk"))
ap.add_argument("--base", default=system_disk("minimal", "out/appbase.dsk"))
a = ap.parse_args()
os.chdir(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
os.makedirs(a.out, exist_ok=True)

# A stand-in installer: SimpleText from the console disk as MacBinary, in a
# tar on a third disk. Its name ("Install Test") makes Finder and
# desk-import treat it as an installer.
with tempfile.TemporaryDirectory(dir=a.out) as tmp:
    copy = os.path.join(tmp, "console.dsk")
    shutil.copyfile(a.disk, copy)
    found = subprocess.run(["hmount", copy], capture_output=True, text=True)
    try:
        path = None
        for folder in (":Apple Extras:", ":Applications:", ":"):
            names = subprocess.run(["hls", "-1", folder], capture_output=True, text=True, errors="replace").stdout.split("\n")
            if "SimpleText" in names:
                path = folder + "SimpleText"
                break
        if not path:
            raise SystemExit("no SimpleText on the console disk")
        subprocess.run(["hcopy", "-m", path, os.path.join(tmp, "Install Test.bin")], check=True)
    finally:
        subprocess.run(["humount"], capture_output=True)
    with tarfile.open(os.path.join(a.out, "installer.tar"), "w", format=tarfile.USTAR_FORMAT) as tar:
        tar.add(os.path.join(tmp, "Install Test.bin"), "Install Test.bin")

d = Desk(a.out, [a.disk, a.base, os.path.join(a.out, "installer.tar")], geometry="1152x870x8",
         initrd=a.initrd, append="desktop macbox rootshell showmac")
step, note, sh = d.step, d.note, d.sh


def as_mac(cmd, timeout=120):
    return sh("su mac -c " + "'" + cmd.replace("'", "'\\''") + "'", timeout)


def agent_lines():
    return sh("grep -c 'toolbox agent: Launch event sent to Finder' /var/log/macbox.log || true").strip()


rc = 1
try:
    t0 = time.time()
    ok = d.wait_for(lambda: "rcS: done" in d.log_text(), 600, 2)
    step("Linux boots", ok, f"{time.time() - t0:.0f} s")
    if not ok: raise SystemExit
    d.serial().sendall(b"\n"); time.sleep(2)
    note("== setup:\n" + sh(
        "sed 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText > /tmp/p && cat /tmp/p > /etc/macbox/apps/SimpleText; "
        "grep -E '^(disk|extfs|startupapp)' /etc/macbox/apps/SimpleText; id mac"))

    # 1. the name
    ok = d.wait_for(lambda: d.window("Bluebox"), 300, 5)
    step("the Bluebox's window is called \"Bluebox\"", ok, str(d.windows()))
    if not ok: raise SystemExit
    _, x0, y0, w, h, _ = d.window("Bluebox")
    ok = d.wait_for(lambda: finder_in(d.screen(), x0, y0, w), 900, 10)
    step("the Bluebox reaches its Finder", ok, f"{time.time() - t0:.0f} s after power on")
    if not ok: d.screen("fail-bluebox"); raise SystemExit
    time.sleep(5)
    d.ptr_home()
    d.ptr_to(12, 8); d.press(); time.sleep(1)
    d.screen("apple-menu")
    d.ptr_to(d.sw // 2, 400); d.release(); time.sleep(1)
    note("screenshot apple-menu.png: the Apple menu, which should list Bluebox")

    # 2. the route request
    saved = as_mac("desk box-route p-SimpleText; echo rc=$?").split()
    blue = as_mac("desk box-route p-SimpleText bluebox; echo rc=$?").split()
    priv = as_mac("desk box-route p-SimpleText private; echo rc=$?").split()
    bad = as_mac("desk box-route p-SimpleText sideways; echo rc=$?").split()
    step("box-route: saved setting private, \"bluebox\" -> main, \"private\" -> private, other words refused",
         saved[-2:] == ["private", "rc=0"] and blue[-2:] == ["main", "rc=0"] and
         priv[-2:] == ["private", "rc=0"] and bad[-1:] != ["rc=0"],
         f"saved {saved} bluebox {blue} private {priv} sideways {bad}")
    # box-route bluebox brings the Bluebox forward; the window stays
    time.sleep(2)

    # 3. own MacBox for one launch
    as_mac("DESK_ROUTE=private exec desk-app SimpleText >/tmp/private-launch 2>&1 & true")
    ok = d.wait_for(lambda: d.window("SimpleText"), 300, 5)
    step("DESK_ROUTE=private: SimpleText opens in a MacBox of its own", ok,
         str(list(d.windows().values())) + " " + sh("cat /tmp/private-launch"))
    d.screen("private")
    as_mac("doas -n /usr/sbin/macbox-app --stop SimpleText; true", 60)
    d.wait_for(lambda: not d.window("SimpleText"), 60, 3)

    # 4. the Bluebox for one launch
    before = agent_lines()
    out = as_mac("DESK_ROUTE=bluebox desk-app SimpleText; echo rc=$?", 240)
    time.sleep(5)
    after = agent_lines()
    shot = d.screen("bluebox-simpletext")
    step("DESK_ROUTE=bluebox: desk-app hands SimpleText to the Bluebox (its agent launches it, no window of its own)",
         out.strip().endswith("rc=0") and after != before and not d.window("SimpleText"),
         f"{out.strip()!r}; agent launches {before} -> {after}; windows {list(d.windows().values())}")
    note("screenshot bluebox-simpletext.png: SimpleText in the Bluebox window")

    # 5. an installer in the Bluebox
    note("== installer:\n" + sh(
        "cd /tmp && tar xf /dev/sdc && chmod 644 'Install Test.bin' && "
        "su mac -c 'macexpand \"/tmp/Install Test.bin\" /home/mac/Mac/Setup' && "
        "ls -la /home/mac/Mac/Setup /home/mac/Mac/Setup/.finf 2>&1 | head -20"))
    app = sh("ls /home/mac/Mac/Setup | head -1").strip()
    if app and app != "Install Test":
        sh(f"cd /home/mac/Mac/Setup && for s in . .finf .rsrc; do [ -e \"$s/{app}\" ] && mv \"$s/{app}\" \"$s/Install Test\"; done; true")
    before = agent_lines()
    as_mac("DESK_ROUTE=bluebox exec desk-import app \"/home/mac/Mac/Setup/Install Test\" >/tmp/install-launch 2>&1 & true")
    ok = d.wait_for(lambda: agent_lines() != before, 120, 3)
    watching = sh("ps w | grep '[d]esk-local' | grep -c install || true").strip()
    catalog = as_mac("MACBOX_INSTANCE=main mactool catalog >/dev/null; echo rc=$?").split()
    d.screen("bluebox-installer")
    step("an installer with DESK_ROUTE=bluebox opens in the Bluebox and desk-local keeps watching its catalog",
         ok and watching not in ("", "0") and catalog[-1:] == ["rc=0"],
         f"agent launches {before} -> {agent_lines()}; desk-local watching {watching}; catalog {catalog}; "
         + sh("cat /tmp/install-launch; ls /home/mac/Mac/Applications 2>&1"))
    sh("pkill -f 'desk-local' ; true")

    # 6. a 68030 with room for both prefers the Bluebox (bluebox_pref.h).
    # QEMU's q800 is a 68040: S05machine's file is changed to say 68030.
    env = "/run/copland/macbox.env"
    sh(f"cp {env} /tmp/macbox.env.orig && "
       f"sed -e 's/^COPLAND_CPU=.*/COPLAND_CPU=030/' -e 's/^COPLAND_MEM_TIER=.*/COPLAND_MEM_TIER=normal/' "
       f"-e '/^COPLAND_MEM_MB=/d' /tmp/macbox.env.orig > {env} && echo COPLAND_MEM_MB=64 >> {env}")
    note("== as a 68030:\n" + sh(f"grep -E 'CPU|TIER|CONSOLE|MEM_MB' {env}"))
    key = "i-" + sh("printf '%s' '/home/mac/Mac/Setup/Install Test' | sha256sum | cut -c1-16").strip()
    sh(f"rm -f /var/lib/macbox-settings/$(id -u mac)-{key}")
    mac_app = as_mac(f"desk box-route {key}; echo rc=$?").split()
    staged = as_mac(f"desk box-route {key} saved; echo rc=$?").split()
    profile = as_mac("desk box-route p-SimpleText; echo rc=$?").split()
    step("as a 68030: an application in Mac with nothing saved runs in the Bluebox; "
         "a staged copy (\"saved\") and a profile keep their own MacBox",
         mac_app[-2:] == ["main", "rc=0"] and staged[-2:] == ["private", "rc=0"] and
         profile[-2:] == ["private", "rc=0"],
         f"Mac app {mac_app} staged {staged} profile {profile}")
    # A saved setting keeps its choice: "0 0 0" is Its own MacBox
    sh(f"mkdir -p -m 700 /var/lib/macbox-settings && printf '0 0 0\\n' > /var/lib/macbox-settings/$(id -u mac)-{key} && "
       f"chmod 600 /var/lib/macbox-settings/$(id -u mac)-{key}")
    kept = as_mac(f"desk box-route {key}; echo rc=$?").split()
    step("as a 68030: an application saved as Its own MacBox (0 0 0) keeps it",
         kept[-2:] == ["private", "rc=0"], str(kept))
    sh(f"rm -f /var/lib/macbox-settings/$(id -u mac)-{key}")
    sh(f"sed 's/^COPLAND_MEM_TIER=.*/COPLAND_MEM_TIER=small/' /tmp/macbox.env.orig | "
       f"sed 's/^COPLAND_CPU=.*/COPLAND_CPU=030/' > {env}")
    small = as_mac(f"desk box-route {key}; echo rc=$?").split()
    step("as a 68030 with 13 to 24 MB (the Bluebox or app Macs, not both): its own MacBox",
         small[-2:] == ["private", "rc=0"], str(small))
    sh(f"cat /tmp/macbox.env.orig > {env}")
    rc = 0 if all(ok for _, ok in d.results) else 1
finally:
    d.finish()
sys.exit(rc)
