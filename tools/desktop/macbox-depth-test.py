"""Verify automatic and explicit MacBox depths in disposable QEMU desktops.

Run from the repo root after building the initramfs. The default SimpleText
base has stale System 7 display preferences, so all three modes check actual
colors in the restored Mac menu in addition to the nominal framebuffer depth.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("--out", type=Path, default=Path("out/macbox-depth"))
parser.add_argument("--initrd", default="out/initramfs.cpio.gz")
parser.add_argument("--base", default="out/appbase.dsk")
parser.add_argument("--hda", type=Path, help="also boot a Quadra disk-backed root with build.log next to the HDA")
args = parser.parse_args()

settings = "/var/lib/macbox-settings"
profile = "p-SimpleText"
installation = "i-0123456789abcdef"
log = "/var/log/macbox-app-mac-SimpleText-1.log"


def check(d, label, passed, detail=""):
    d.step(label, passed, detail)
    if not passed:
        raise AssertionError(label)


def resolve(d, key, expected):
    value = d.sh(f"desk box-resolve 501 {key} 0").strip()
    check(d, f"{key} resolves to {expected} bpp", re.fullmatch(rf"\d+ {expected}", value), value)
    return int(value.split()[0])


def launch(d, depth, ram):
    d.sh("sed -i 's#^disk .*#disk /dev/sdb#' /etc/macbox/apps/SimpleText; "
         "su mac -c 'desk-app SimpleText' >/tmp/openlog 2>&1 & true")
    d.wait_log(log, "restore: first idle point|ended after", 120, 2)
    video = d.sh(f"grep -E 'desktop window|from the snapshot|restore: first idle' {log}")
    d.note(video)
    check(d, "SimpleText restored", "restore: first idle point" in video)
    check(d, "Depth-specific cache", f"/SimpleText-desk-{depth}-ram{ram}/" in video)
    windows = re.findall(r"desktop window .*?, (\d+) bpp,", video)
    check(d, "Snapshot producer and restored window agree", windows == [str(depth)] * 2)
    check(d, "SimpleText visible", d.wait_log("/run/desk/desk.log", "app SimpleText: .* surfaces", 20, 1))
    # Only measure the Mac's Apple logo. The Linux Dock, desktop and
    # right-hand menu can show colors even when the guest is in grays.
    width, _, pixels = d.screen("restored")
    colors = set()
    for y in range(1, 18):
        for x in range(14, 33):
            offset = 3 * (y * width + x)
            rgb = pixels[offset:offset+3]
            if max(rgb) - min(rgb) >= 64:
                colors.add(rgb)
    check(d, "Restored Apple menu is in color", len(colors) >= 4, f"{len(colors)} colors")


def display_settings(d):
    # Apple > Control Panels > Displays on the 640x480 desktop.
    d.ptr_home()
    d.ptr_to(15, 10)
    d.press()
    d.ptr_to(90, 60)
    d.ptr_to(200, 60)
    d.ptr_to(235, 76)
    d.release()
    d.click(200, 107)
    check(d, "Displays selects indexed color", d.sh("cat /run/desk/depth").strip() == "8")
    d.click(200, 167)
    d.screen("match")
    check(d, "Match desktop restores direct color", d.sh("cat /run/desk/depth").strip() == "32")
    check(d, "Match desktop clears stored override", d.sh(f"cat {settings}/defaults").strip() == "0 0 0")
    d.click(200, 107)
    d.click(176, 60)


def exercise(bits, override=False):
    # Q800 DAFB calls its padded 32-bit framebuffer 24 bpp. Its available
    # modes exclude 16 bpp, so test RGB555 through a per-application choice.
    auto = 32 if bits == 24 else 8
    name = f"desktop-{bits}" + ("-override" if override else "")
    d = Desk(args.out / name, [args.base, args.base], geometry=f"640x480x{bits}", ram=48,
             initrd=args.initrd, append="desktop rootshell nodhcp",
             ethernet="user,restrict=on,model=dp83932")
    try:
        check(d, f"Boot {name}", d.wait_for(lambda: "rcS: done" in d.log_text(), 90, 1))
        d.serial().sendall(b"\n")
        check(d, "Serial shell", d.wait_for(lambda: "root@copland:" in d.log_text(), 30, 1))
        check(d, "Framebuffer mode", f"screen 640x480, {bits} bpp," in d.desk_log())
        check(d, "Published default", d.sh("cat /run/desk/depth").strip() == str(auto))
        mb = resolve(d, profile, auto)
        resolve(d, installation, auto)
        if override:
            display_settings(d)
            resolve(d, profile, 8)
            resolve(d, installation, 8)
            d.sh(f"echo 0 16 0 >{settings}/501-{profile}")
            mb = resolve(d, profile, 16)
            resolve(d, installation, 8)
        launch(d, 16 if override else auto, mb)
    except Exception:
        if d.qemu.poll() is None:
            d.note(d.sh(f"tail -24 {log}; cat /tmp/openlog; free"))
        raise
    finally:
        d.finish()


def low_memory():
    # The full initramfs does not fit here. Use an overlay on the prepared
    # HDA and the normal, unprivileged console session.
    build = args.hda.with_name("build.log").read_text(errors="replace")
    cmdline = next(line[9:] for line in build.splitlines() if line.startswith("cmdline: "))
    d = Desk(args.out / "low-memory", [args.hda], geometry="640x480x24", ram=24,
             initrd=None, append=cmdline,
             ethernet="user,restrict=on,model=dp83932")
    try:
        check(d, "Boot disk-backed desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 90, 1))
        check(d, "Framebuffer mode", "screen 640x480, 24 bpp," in d.desk_log())
        check(d, "24 MB RAM keeps direct color", d.sh("cat /run/desk/depth").strip() == "32")
    finally:
        d.finish()


if __name__ == "__main__":
    exercise(8)
    exercise(24)
    exercise(24, override=True)
    if args.hda:
        low_memory()
