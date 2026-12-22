#!/usr/bin/env python3
"""Check that app profiles get their own icons as Finder sidecars (host only).

Run from the repository root. Needs hfsutils, like scripts/make-hda.sh.
Builds a small HFS volume with made-up applications, runs
scripts/profile-icons.py on it and checks the sidecars Finder reads beside
/etc/macbox/apps/NAME. Then runs the disk builder's install loop from
scripts/make-hda.sh on made-up profiles: each gets the icon of its
startupapp, whatever the profile is called.
"""
import os
from pathlib import Path
import runpy
import struct
import subprocess
import tempfile

root = Path(__file__).resolve().parents[2]
rsrc = runpy.run_path(str(root / "scripts/penguin-setup.py"))
icons = runpy.run_path(str(root / "scripts/profile-icons.py"))
failures = 0


def check(label, ok):
    global failures
    print(("PASS " if ok else "FAIL ") + label)
    failures += not ok


def bndl(local_to_icon, frefs):
    """BNDL: owner, then ICN# and FREF lists of (local ID, resource ID)."""
    body = b"8BIM" + struct.pack(">hH", 0, 1)
    for tag, pairs in ((b"ICN#", local_to_icon), (b"FREF", frefs)):
        body += tag + struct.pack(">H", len(pairs) - 1)
        body += b"".join(struct.pack(">hh", a, b) for a, b in pairs)
    return body


def family(rid, seed):
    return [(b"ICN#", rid, None, 0, bytes([seed]) * 128 + b"\xff" * 128),
            (b"icl8", rid, None, 0, bytes([seed]) * 1024),
            (b"ics#", rid, None, 0, bytes([seed]) * 32 + b"\xff" * 32),
            (b"ics8", rid, None, 0, bytes([seed]) * 256)]


# The app's icon is ICN# 129 through BNDL. ICN# 128 belongs to a document.
painter = rsrc["build_rsrc"](
    family(128, 0x11) + family(129, 0x22) + [
        (b"BNDL", 128, None, 0, bndl([(0, 129), (1, 128)], [(0, 128), (1, 129)])),
        (b"FREF", 128, None, 0, b"APPL" + struct.pack(">H", 0) + b"\x00"),
        (b"FREF", 129, None, 0, b"PNTG" + struct.pack(">H", 1) + b"\x00"),
        (b"vers", 1, None, 0, b"\x01\x00\x80\x00\x00\x00\x031.0\x00"),
        (b"SIZE", -1, None, 0, bytes(2) + struct.pack(">II", 4 << 20, 2 << 20)),
        (b"CODE", 0, None, 0, bytes(4096))])
# Compressed artwork is skipped. Only the plain ics# remains.
packed = b"\xa8\x9f\x65\x72" + bytes(60)
editor = rsrc["build_rsrc"](
    [(b"ICN#", 128, None, 0x21, packed), (b"icl8", 128, None, 0x21, packed),
     (b"ics#", 128, None, 0x20, b"\x33" * 32 + b"\xff" * 32)])
blank = rsrc["build_rsrc"]([(b"CODE", 0, None, 0, bytes(64))])
# A third application that no profile name in the scripts mentions.
speedo = rsrc["build_rsrc"](family(128, 0x44))

with tempfile.TemporaryDirectory() as work:
    work = Path(work)
    env = dict(os.environ, HOME=str(work), LC_ALL="C")
    disk = work / "base.dsk"
    disk.write_bytes(bytes(1 << 20))

    def run(*cmd):
        subprocess.run(cmd, env=env, check=True, stdout=subprocess.DEVNULL)

    run("hformat", "-l", "Base", str(disk))
    run("hmkdir", ":System Folder")
    for name, kind, creator, fork in (("Painter", b"APPL", b"8BIM", painter),
                                      ("Editor", b"APPL", b"ttxt", editor),
                                      ("Blank", b"APPL", b"BLNK", blank),
                                      ("Notes", b"TEXT", b"ttxt", painter),
                                      ("Speedometer", b"APPL", b"sPd3", speedo)):
        binary = work / (name + ".bin")
        binary.write_bytes(rsrc["macbinary"](name.encode(), kind, creator, 0x2000, b"", fork))
        run("hcopy", "-m", str(binary), f":System Folder:{name}")
    run("humount")

    out = work / "icons"
    done = icons["export"](out, disk, ["Painter", "Editor", "Blank", "Notes", "Missing"])
    check("only applications with artwork get sidecars", done == ["Painter", "Editor"])
    check("no sidecars for the others", sorted(os.listdir(out / ".rsrc")) == ["Editor", "Painter"])

    info = (out / ".finf/Painter").read_bytes()
    check("Finder info is 32 bytes with type, creator and flags",
          len(info) == 32 and info[:8] == b"APPL8BIM" and info[8:10] == b"\x20\x00" and not any(info[10:]))
    found = {(t, i): body for t, i, _, _, body in rsrc["parse_rsrc"]((out / ".rsrc/Painter").read_bytes())}
    check("the BNDL's application icon, stored as ID 128",
          found.get((b"ICN#", 128), b"")[:1] == b"\x22" and found.get((b"icl8", 128)) == b"\x22" * 1024 and
          found.get((b"ics8", 128)) == b"\x22" * 256)
    check("version and memory sizes kept, code left out",
          (b"vers", 1) in found and (b"SIZE", -1) in found and not any(t == b"CODE" for t, _ in found))
    check("the fork is small", (out / ".rsrc/Painter").stat().st_size < 4096)
    found = {(t, i): body for t, i, _, _, body in rsrc["parse_rsrc"]((out / ".rsrc/Editor").read_bytes())}
    check("compressed artwork skipped, plain ics# kept",
          sorted(found) == [(b"ics#", 128)])

    every = work / "every"
    done = icons["export"](every, disk)
    check("without names, every application with artwork",
          sorted(done) == ["Editor", "Painter", "Speedometer"])

    # The install loop from the docker step, run here on made-up profiles.
    script = (root / "scripts/make-hda.sh").read_text()
    start = script.index("  # A profile on the app base")
    loop = script[start:script.index("  done\n", start) + 7].replace("/w/profile-icons", str(every))
    check("the disk builder makes sidecars for every application",
          'scripts/profile-icons.py "$work/profile-icons" "$work/appbase.dsk"\n' in script)
    apps = work / "r/etc/macbox/apps"
    apps.mkdir(parents=True)
    base = "disk /var/lib/macbox/appbase.dsk\nramsize 8\n"
    for name, text in (("SimpleText", base + "startupapp Editor\n"),
                       ("Photoshop", "#@creator 8BIM\n" + base + "startupapp Painter\n"),
                       ("Speedometer", base + "startupapp Speedometer\n"),
                       ("Gone", base + "startupapp Missing\n"),
                       ("Plain", base + "startupapp Blank\n"),
                       ("Elsewhere", "disk /var/lib/macbox/otbase.dsk\nstartupapp Speedometer\n"),
                       ("OpenTransport", "#@finder\ndisk /var/lib/macbox/otbase.dsk\n")):
        (apps / name).write_text(text)
    # GNU install -D, which the build container has and macOS lacks.
    shim = 'install() { mkdir -p "$(dirname "$5")" && cp "$4" "$5" && chmod "$3" "$5"; }\n'
    subprocess.run(["sh", "-ec", shim + loop], cwd=work / "r", check=True)
    check("each profile on the base gets its startupapp's sidecars",
          sorted(os.listdir(apps / ".finf")) == sorted(os.listdir(apps / ".rsrc")) ==
          ["Photoshop", "SimpleText", "Speedometer"])
    check("named by profile, taken from the application",
          (apps / ".rsrc/Photoshop").read_bytes() == (every / ".rsrc/Painter").read_bytes() and
          (apps / ".finf/Speedometer").read_bytes()[:8] == b"APPLsPd3")
    check("a profile whose startupapp is not on the base stays generic",
          not (apps / ".finf/Gone").exists() and not (apps / ".finf/Plain").exists())
    check("profiles on another disk stay generic",
          not (apps / ".finf/Elsewhere").exists() and not (apps / ".finf/OpenTransport").exists())
raise SystemExit(1 if failures else 0)
