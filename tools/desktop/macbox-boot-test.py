#!/usr/bin/env python3
"""Boot a System 7 disk and a loose System Folder on disposable q800 overlays.

Pass a prepared HDA directory (including build.log) and a bootable classic
HFS disk with System and Finder in its System Folder. Both files are inputs.
"""
import argparse
from pathlib import Path
import re
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "appmacs"))
from deskqemu import Desk

DESK = "/run/desk/desk.log"
LOG = "/var/log/macbox-boot*.log"


def check(desk, description, ok):
    desk.step(description, ok)
    if not ok:
        desk.note(desk.sh(f"cat /tmp/launch 2>/dev/null; tail -10 {LOG}"))
        desk.screen("failed")
        raise AssertionError(description)


def run(d, mode):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 150, 1))
    check(d, "Finder visible", d.wait_log(DESK, 'client Finder: window', 30, 1))
    loop = d.sh('src=$(find /Volumes/SCSI -name "System Folder" -type d | head -1); '
                'desk boot-device "$src"').strip()
    check(d, "Validated the blessed System Folder on a read-only loop", loop.isdigit())
    check(d, "Volume and folder select the same startup disk",
          d.sh('desk boot-device "${src%/*}"').strip() == loop)
    path = '"$src"'
    if mode != "external":
        copied = d.sh('mkdir "$HOME/My System" && for i in System Finder; do '
                      'desk stage-app "$src/$i" "$HOME/My System/$i" || break; done; '
                      'test -s "$HOME/My System/.rsrc/System" && test -s "$HOME/My System/.rsrc/Finder" && echo OK')
        check(d, "Copied System and Finder with resource forks", copied.strip() == "OK")
        rejected = d.sh('ln -s System "$HOME/My System/link"; '
                        'macbox-folder "$HOME/My System" /var/lib/macbox/appbase.dsk "$HOME/bad.hfs" 2>/dev/null; '
                        'echo $?; unlink "$HOME/My System/link"')
        check(d, "Link inside the System Folder rejected", rejected.strip() == "1")
        path = '"$HOME/My System"'
        if mode == "image":
            path = '"$HOME/Example.hda"'
            result = d.sh('macbox-folder "$HOME/My System" /var/lib/macbox/appbase.dsk '
                          '"$HOME/Example.hda" && desk boot-size "$HOME/Example.hda"')
            check(d, "Built a bootable classic disk image", result.strip().isdigit())
    space = mode != "folder"
    d.sh(f'desk-boot {"--space " if space else ""}{path} >/tmp/launch 2>&1 & true')
    check(d, "System reached Finder", d.wait_log(LOG, "Finder idle", 120, 2))
    match = re.search(r'client MacBox - .*? \(pid (\d+)\): Mac window \d+ ".*?" (\d+x\d+) at (\d+,\d+)', d.desk_log())
    check(d, "One full guest with expected geometry", match and
          ((match[2], match[3]) == ("640x480", "0,0")) == space)
    check(d, "Linux sandbox enabled", d.wait_log(LOG, "sandbox: seccomp: allowlist", 10, 1))
    base = f"/dev/loop{loop}" if mode == "external" else ".*/source.dsk"
    check(d, "Disk uses private overlay", d.wait_log(LOG, "disk 0 " + base + " -> new delta", 10, 1))
    d.screen("finder")
    d.key("f9", 1)
    check(d, "Mission Control lowered guest priority", d.wait_log(DESK, f"MacBox pid {match[1]} nice 15", 10, 1))
    d.key("esc", 1)
    check(d, "Returned to the same guest", d.wait_log(DESK, f"MacBox pid {match[1]} nice -2", 10, 1, count=2))
    check(d, "Original HFS mount still available read-only", d.sh('desk boot-device "$src"').strip() == loop)
    d.screen("returned")


if __name__ == "__main__":
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("folder", type=Path)
    p.add_argument("hfs", type=Path)
    p.add_argument("--out", type=Path, default=Path("out/macbox-boot-test"))
    p.add_argument("--kernel", default="out/vmlinux")
    p.add_argument("--mode", choices=["external", "folder", "image"])
    args = p.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    for mode in ([args.mode] if args.mode else ["external", "folder", "image"]):
        desk = Desk(args.out / mode, [args.folder / "HD30_512.hda", args.hfs],
                    geometry="640x480x8", ram=48, kernel=args.kernel, initrd=None,
                    append=cmdline, ethernet="none", icount="shift=8,sleep=off")
        try:
            run(desk, mode)
        finally:
            desk.finish()
