"""Check the interactive Finder display modes on disposable System 7 disks."""
from pathlib import Path
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

out = Path("out/finder-color-test")
out.mkdir(parents=True, exist_ok=True)


def check(name, passed):
    d.step(name, passed)
    if not passed:
        d.screen("failed")
        raise SystemExit(1)


def photoshop(number, depth):
    d.click(750, 240)
    d.key("meta_l-shift-h")
    d.key("meta_l-shift-a")
    d.click(119, 152, True)
    log = f"/var/log/macbox-app-mac-Photoshop-{number}.log"
    check(f"Photoshop starts at {depth} bits", d.wait_log(log, f"{depth} bpp", 30, 1))
    d.screen(f"loading-{depth}")
    check("Snapshot restored", d.wait_log(log, 'restore: first idle point .*"Photoshop"', 90))
    check("Separate snapshot cache", f"Photoshop-desk-{depth}-ram10/" in d.sh(f"grep 'from the snapshot' {log}"))
    time.sleep(2)
    width, _, pixels = d.screen(f"ready-{depth}")
    # The Dock should already be clear of the color picker along the bottom.
    ramp = pixels[3*(width*587 + 216):3*(width*587 + 410)]
    check("Color spectrum visible", len(set(zip(ramp[::3], ramp[1::3], ramp[2::3]))) > 50)


with tempfile.TemporaryDirectory(dir=out) as tmp:
    console, apps = str(Path(tmp) / "console.dsk"), str(Path(tmp) / "apps.dsk")
    subprocess.run(["scripts/install-mac-apps.sh", "--copy", console], check=True)
    subprocess.run(["python3", "scripts/mac-display-colors.py", console, "--colors", "--size", "512x384"], check=True)
    subprocess.run(["tools/appmacs/mkfinderbase.sh", "images/system753.dsk", apps, "800x600"], check=True)
    d = Desk(str(out), [console, apps], geometry="800x600x24", hfs=console)
    try:
        check("Boot", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
        d.serial().sendall(b"\n")
        time.sleep(1)
        check("Millions by default", d.sh("cat /run/desk/depth").strip() == "32")
        d.ptr_home()
        photoshop(1, 32)
        d.click(90, 200)
        d.ptr_to(15, 10)
        d.press()
        d.ptr_to(90, 60)
        d.ptr_to(200, 60)
        d.ptr_to(235, 76)
        d.screen("control-panels")
        d.release()
        d.click(267, 132)
        d.screen("displays")
        check("Displays selects Thousands", d.sh("cat /run/desk/depth").strip() == "16")
        # Keep the 32-bit instance open while testing a second display depth.
        d.sh("touch /etc/macbox/allow-duplicates")
        photoshop(2, 16)
    finally:
        d.finish()
