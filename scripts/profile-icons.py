#!/usr/bin/env python3
"""Export each app profile's own icon from the frozen app base as Finder sidecars.

    scripts/profile-icons.py OUT APPBASE [NAME...]

For each NAME, or for every application in the System Folder when no NAME
is given, read ":System Folder:NAME" from the bare HFS volume APPBASE and
write OUT/.finf/NAME (its 32 bytes of Finder information) and
OUT/.rsrc/NAME (a small resource fork with only its icon family, 'vers' 1
and 'SIZE' -1). NAME is the application, as a profile's startupapp line
names it. The disk builder installs both beside each profile that starts
it, as /etc/macbox/apps/.finf/PROFILE and .rsrc/PROFILE, where Finder and
the Dock read them without a mounted Mac volume (docs/desktop.md). The selection follows
mac_launcher_resources in desktop/src/finder_resources.c, which makes the
same sidecars for installed .macapp launchers. A missing application or
one without artwork is skipped: Finder then draws the generic icon.
"""
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile

rsrc = runpy.run_path(str(Path(__file__).with_name("penguin-setup.py")))
FAMILY = [(b"ICN#", 256), (b"icl4", 512), (b"icl8", 1024),
          (b"ics#", 64), (b"ics4", 128), (b"ics8", 256)]
CUSTOM_ICON = 0x0400
NONE = 65536


def resources(fork):
    """Usable resources by (type, id). Skip compressed ones as Finder does."""
    table = {}
    if len(fork) < 16:
        return table
    try:
        entries = rsrc["parse_rsrc"](fork)
    except (struct.error, IndexError):
        return table
    for kind, rid, _, attr, body in entries:
        if (attr & 1) and body[:4] == b"\xa8\x9f\x65\x72":
            continue
        table.setdefault((kind, rid), body)
    return table


def icon_id(table, kind=b"APPL"):
    """BNDL maps an FREF's local icon number to the actual ICN# ID."""
    bndl = next((body for (k, _), body in table.items() if k == b"BNDL"), None)
    if bndl is None or len(bndl) < 8:
        return 128 if kind == b"APPL" else NONE
    local, icons, at = NONE, [], 8
    for _ in range(struct.unpack(">H", bndl[6:8])[0] + 1):
        if len(bndl) - at < 6:
            return NONE
        tag, count = bndl[at:at+4], struct.unpack(">H", bndl[at+4:at+6])[0] + 1
        if len(bndl) - at - 6 < 4 * count:
            return NONE
        pairs = [struct.unpack(">hh", bndl[at+6+4*j:at+10+4*j]) for j in range(count)]
        if tag == b"ICN#":
            icons = pairs
        if tag == b"FREF":
            for _, fref in pairs:
                body = table.get((b"FREF", fref), b"")
                if len(body) >= 6 and body[:4] == kind:
                    local = struct.unpack(">H", body[4:6])[0]
                    break
        at += 6 + 4 * count
    return next((rid for loc, rid in icons if loc == local), NONE)


def launcher_fork(info, fork):
    """The compact fork Finder reads, or None when there is no icon."""
    table = resources(fork)
    flags = struct.unpack(">H", info[8:10])[0]
    ids = [-16455, icon_id(table), 128][0 if flags & CUSTOM_ICON else 1:]
    chosen = next((i for i in ids if i != NONE and (
        len(table.get((b"ICN#", i), b"")) == 256 or len(table.get((b"ics#", i), b"")) == 64)), None)
    if chosen is None:
        return None
    out = [(kind, 128, None, 0, table[(kind, chosen)]) for kind, size in FAMILY
           if len(table.get((kind, chosen), b"")) == size]
    for kind, rid, cap in ((b"vers", 1, 512), (b"SIZE", -1, 512)):
        body = table.get((kind, rid))
        if body and len(body) <= cap:
            out.append((kind, rid, None, 0, body))
    return rsrc["build_rsrc"](out)


def finder_info(header):
    """FInfo from a MacBinary header, without a position, then empty FXInfo."""
    flags = header[73] << 8 | header[101]
    return header[65:73] + struct.pack(">H", flags) + bytes(22)


def usable(name):
    """A name that is safe as a file name beside the profiles. hfsutils
    takes Mac Roman names, so other names are left to the generic icon."""
    return bool(name) and "/" not in name and ":" not in name and not name.startswith(".") \
        and name.isascii() and name.isprintable()


def applications(env):
    """Names of the applications in the mounted volume's System Folder."""
    def listing(flag):
        return subprocess.run(["hls", flag, ":System Folder"], env=env, check=True,
                              capture_output=True).stdout.decode("mac_roman").split("\n")[:-1]
    # hls -l starts each line with "f  TYPE/CRTR"; -1 lists the same names
    # in the same order, without the columns that make names hard to split.
    longs, names = listing("-l"), listing("-1")
    if len(longs) != len(names):
        return []
    return [name for line, name in zip(longs, names)
            if line[:1] == "f" and line[3:8] == "APPL/" and usable(name)]


def export(out, disk, names=None):
    """Write sidecars for NAMES, or for every application when NAMES is None."""
    written = []
    with tempfile.TemporaryDirectory() as home:
        env = dict(os.environ, HOME=home, LC_ALL="C")
        subprocess.run(["hmount", str(disk)], env=env, check=True, stdout=subprocess.DEVNULL)
        try:
            for name in applications(env) if names is None else names:
                if not usable(name):
                    raise ValueError(f"bad application name {name!r}")
                binary = Path(home) / "app.bin"
                copy = subprocess.run(["hcopy", "-m", f":System Folder:{name}", str(binary)],
                                      env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
                if copy.returncode:
                    print(f"profile-icons: no {name} in the System Folder", file=sys.stderr)
                    continue
                header, _, fork = rsrc["read_macbinary"](binary)
                binary.unlink()
                info = finder_info(header)
                if info[:4] != b"APPL":
                    print(f"profile-icons: {name} is not an application", file=sys.stderr)
                    continue
                compact = launcher_fork(info, fork)
                if compact is None:
                    print(f"profile-icons: {name} has no icon", file=sys.stderr)
                    continue
                for side, body in ((".rsrc", compact), (".finf", info)):
                    (out / side).mkdir(parents=True, exist_ok=True)
                    (out / side / name).write_bytes(body)
                written.append(name)
        finally:
            subprocess.run(["humount"], env=env, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    return written


if __name__ == "__main__":
    if len(sys.argv) < 3:
        sys.exit(__doc__)
    done = export(Path(sys.argv[1]), Path(sys.argv[2]), sys.argv[3:] or None)
    print("profile-icons: " + (", ".join(done) if done else "none"))
