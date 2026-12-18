"""Integration test for the repository's System 7 World image with Photoshop 3.
Run from the repo root after building the guest. Only disposable disks are written.
"""
import hashlib
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/finder-hfs-test")
out.mkdir(parents=True, exist_ok=True)


def check(name, passed):
    d.step(name, passed)
    if not passed:
        d.screen("failed")
        raise SystemExit(1)


def reference_fork(tmp):
    # Independent reference, from hfsutils on a private host image.
    env = dict(os.environ, HOME=tmp)
    subprocess.run(["hmount", console], env=env, check=True)
    path = Path(tmp) / "reference.bin"
    try:
        subprocess.run(["hcopy", "-m", ":Applications:Adobe Photoshop 3.0:Adobe Photoshop*", path],
                       env=env, check=True)
    finally:
        subprocess.run(["humount"], env=env, check=True)
    data = path.read_bytes()
    assert data[65:73] == b"APPL8BIM"
    offset = 128 + ((int.from_bytes(data[83:87], "big") + 127) // 128) * 128
    return hashlib.sha256(data[offset:offset + int.from_bytes(data[87:91], "big")]).hexdigest()


with tempfile.TemporaryDirectory(dir=out) as tmp:
    console = str(Path(tmp) / "console.dsk")
    apps = str(Path(tmp) / "apps.dsk")
    subprocess.run(["scripts/install-mac-apps.sh", "--copy", console], check=True)
    subprocess.run(["python3", "scripts/mac-display-colors.py", console, "--colors", "--size", "512x384"], check=True)
    subprocess.run(["tools/appmacs/mkfinderbase.sh", "images/system753.dsk", apps, "1152x870"], check=True)
    digest = reference_fork(tmp)
    d = Desk(str(out), [console, apps], hfs=console)
    try:
        check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
        d.serial().sendall(b"\n")
        time.sleep(1)
        check("Read-only HFS snapshot", "type hfs (ro," in d.sh("mount | grep /dev/sdc"))
        check("Mac agent", d.wait_for(lambda: "agent running" in d.sh("su mac -c 'mactool ping'"), 60, 2))
        d.ptr_home()
        d.click(100, 230)
        d.ptr_to(15, 10)
        d.press()
        # The native menu stays fixed even with an Apple Menu Items folder.
        d.ptr_to(70, 156)
        d.screen("apple")
        d.release()
        check("Native System Profiler", d.wait_for(
            lambda: '"System Profiler" 482x300' in d.desk_log(), 10, 1))
        d.key("meta_l-q")
        time.sleep(1)
        d.key("meta_l-shift-h")
        d.key("meta_l-spc")
        d.type("classic")
        d.key("ret")
        d.click(232, 155, True)
        d.screen("applications")
        d.click(152, 190, True)
        d.click(183, 225)
        d.key("meta_l-i")
        d.screen("info")
        d.key("esc")
        d.key("meta_l-c")
        d.key("meta_l-spc")
        d.type("mac share")
        d.key("ret")
        d.key("meta_l-v", 2)
        check("Resource fork matches hcopy", d.wait_for(lambda: digest in
              d.sh("sha256sum /home/mac/Mac/.rsrc/Adobe*"), 30, 2))
        check("Type and creator", "APPL8BIM" in d.sh("head -c 8 /home/mac/Mac/.finf/Adobe*; echo"))
        check("Shared SIZE partition", d.sh("su mac -c 'desk app-size /home/mac/Mac/Adobe*'").strip() == "6:5")
        d.screen("shared")
        d.click(215, 260, True)
        check("Photoshop started from shared item", d.wait_log(
            "/var/log/macbox-box*.log", 'Launch event sent to Finder', 120))
        check("Shared MacBox memory", d.wait_log("/var/log/macbox-box*.log", 'RAM 10 MB', 10))
        # Only the application was copied. Choose None in Photoshop's
        # first-run "Please locate the plug-ins folder" dialog.
        check("Plug-ins prompt", d.wait_log("/run/desk/desk.log",
              "app Adobe Photoshop.*: 2 surfaces", 120))
        time.sleep(2)
        d.screen("plugins")
        d.click(695, 285)
        check("Shared Photoshop is frontmost", d.wait_log("/run/desk/desk.log",
              "app Adobe Photoshop.*: [4-9] surfaces", 120))
        time.sleep(6)
        d.key("meta_l-n", 1)
        d.key("ret", 2)
        width, _, pixels = d.screen("document")
        # Photoshop 3 places the Picker palette against the top right at this size.
        colors = {pixels[i:i+3] for y in range(175, 270) for x in range(956, 1140)
                  for i in [3*(y*width + x)] if len(set(pixels[i:i+3])) > 1}
        check("Indexed Photoshop picker has color", len(colors) > 10)
        check("Photoshop integrated surfaces", "app Adobe Photoshop" in d.desk_log())
    finally:
        d.finish()
