#!/usr/bin/env python3
"""Verify the prepared Quadra's application icons in a disposable overlay.

Run from the repository root. Read the System artwork from the guest itself.
Profiles with .finf/.rsrc sidecars (scripts/profile-icons.py) show their
own icon. The others show the generic application icon.
--baseline reproduces the old document icons on an image without that artwork.
"""
import argparse
import base64
from itertools import product
from pathlib import Path
import runpy
import sys

root = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(root / "tools/appmacs"))
from deskqemu import Desk

profiles = ["OpenTransport", "Photoshop", "SimpleText"]
white = bytes([255] * 3)
dock_gray = bytes([221] * 3)


def check(d, label, passed):
    d.step(label, passed)
    if not passed:
        raise AssertionError(label)


def artwork(d):
    data = d.sh("base64 /usr/share/desktop/application.rsrc")
    fork = base64.b64decode("".join(data.split()), validate=True)
    parse = runpy.run_path(str(root / "scripts/penguin-setup.py"))["parse_rsrc"]
    icon = {kind: body for kind, rid, _, _, body in parse(fork) if rid == -3996}
    check(d, "System 7 generic application masks and 8-bit images",
          len(icon.get(b"ICN#", b"")) == 256 and len(icon.get(b"icl8", b"")) == 1024 and
          len(icon.get(b"ics#", b"")) == 64 and len(icon.get(b"ics8", b"")) == 256)
    # System 7's indexed palette has a 6x6x6 cube, extra ramps and black.
    palette = [bytes(rgb) for rgb in product(range(255, -1, -51), repeat=3)][:-1]
    for channel in range(4):
        for value in (238, 221, 187, 170, 136, 119, 85, 68, 34, 17):
            palette.append(bytes(value if channel in (k, 3) else 0 for k in range(3)))
    palette.append(bytes(3))
    def decode(mask, pixels):
        mask = mask[len(mask)//2:]
        return [palette[c] if mask[k // 8] & (128 >> (k % 8)) else None
                for k, c in enumerate(pixels)]

    return decode(icon[b"ICN#"], icon[b"icl8"]), decode(icon[b"ics#"], icon[b"ics8"])


def tile(frame, x, y, size=32):
    width, _, pixels = frame
    return [pixels[i:i+3] for row in range(y, y+size)
            for i in range(3*(width*row+x), 3*(width*row+x+size), 3)]


def run(d, baseline):
    check(d, "Boot prepared desktop", d.wait_for(lambda: "mac@copland:~$" in d.log_text(), 120, 1))
    check(d, "Normal console user", d.sh("id -un").strip() == "mac")
    plain = d.sh("cd /etc/macbox/apps && for p in *; do test -f \"$p\" && "
                 "test ! -e .rsrc/\"$p\" && test ! -e .finf/\"$p\" && echo \"$p\"; done")
    own = d.sh("cd /etc/macbox/apps && for p in *; do test -f \"$p\" && "
               "test -s .rsrc/\"$p\" && test -s .finf/\"$p\" && echo \"$p\"; done").splitlines()
    plain = plain.splitlines()
    check(d, "Three built-in profiles, each plain or with both sidecars",
          sorted(plain + own) == profiles)
    if baseline:
        check(d, "No profile sidecars on the old image", not own)
    check(d, "Plain document and Photoshop alias",
          d.sh("touch ~/Documents/Note && ln -s /etc/macbox/apps/Photoshop ~/Documents/Link "
               "&& echo ok").strip() == "ok")
    d.ptr_home()
    d.key("meta_l-shift-a", 1)
    d.ptr_to(0, d.sh_ - 1)  # Reveal the Dock without enlarging any tile.
    apps = d.screen("applications")
    if not baseline:
        d.key("meta_l-2", 1)
        listing = d.screen("list")
        d.key("meta_l-1")
    d.key("meta_l-w")
    d.key("meta_l-shift-o", 1)
    docs = d.screen("documents")
    # Each first window opens at (32,72). Large icons are spaced 113 px
    # apart. Link precedes Note in the otherwise empty Documents directory.
    alias, note = tile(docs, 72, 101), tile(docs, 185, 101)
    check(d, "Note has visible document artwork", bytes(3) in note and white in note)
    if baseline:
        expected = note
    else:
        resource, small = artwork(d)
        expected = [rgb or white for rgb in resource]
        dock = [rgb or dock_gray for rgb in resource]
        check(d, "Note differs from generic application", note != expected)
    for j, profile in enumerate(profiles):
        icon, actual = tile(apps, 72 + 113*j, 101), tile(apps, 300 + 42*j, 441)
        if profile in own:
            check(d, f"Own Applications artwork for {profile}",
                  icon != expected and icon != note and len(set(icon)) > 2)
            check(d, f"Own Dock artwork for {profile}", actual != dock and len(set(actual)) > 2)
            check(d, f"Own list artwork for {profile}",
                  tile(listing, 37, 100 + 20*j, 16) != [rgb or white for rgb in small])
            continue
        check(d, f"Applications artwork for {profile}", icon == expected)
        if baseline:
            check(d, f"Old document icon in Dock for {profile}",
                  [white if rgb == dock_gray else rgb for rgb in actual] == note)
        else:
            check(d, f"Dock artwork for {profile}", actual == dock)
            check(d, f"List artwork for {profile}",
                  tile(listing, 37, 100 + 20*j, 16) == [rgb or white for rgb in small])
    # Only the bottom-left 10x10 pixels may change for the alias arrow.
    target = tile(apps, 72 + 113*profiles.index("Photoshop"), 101)
    check(d, "Photoshop alias retains target artwork and adds a badge",
          alias != target and all(a == b or (k // 32 >= 22 and k % 32 < 10)
                                  for k, (a, b) in enumerate(zip(alias, target))))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="directory with build.log and HD30_512.hda")
    parser.add_argument("--out")
    parser.add_argument("--kernel", default="out/vmlinux")
    parser.add_argument("--baseline", action="store_true")
    args = parser.parse_args()
    build = (args.folder / "build.log").read_text(errors="replace")
    cmdline = next(s[9:] for s in build.splitlines() if s.startswith("cmdline: "))
    out = args.out or ("out/finder-app-icons/baseline" if args.baseline else "out/finder-app-icons/candidate")
    desk = Desk(out, [args.folder / "HD30_512.hda"], geometry="640x480x8", ram=48,
                kernel=args.kernel, initrd=None, append=cmdline, ethernet="user,restrict=on,model=dp83932",
                icount="shift=8,sleep=off")
    try:
        run(desk, args.baseline)
    finally:
        desk.finish()
