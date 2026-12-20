#!/usr/bin/env python3
"""Audit System 7.5.3 suitcases, or add missing ones to private build copies."""
import argparse
from contextlib import contextmanager
import os
from pathlib import Path
import runpy
import shutil
import struct
import subprocess
import tempfile


RSRC = runpy.run_path(str(Path(__file__).resolve().parents[2] / "scripts/penguin-setup.py"))
FONTS = ":System Folder:Fonts"
FAMILIES = {"Chicago": 0, "Courier": 22, "Geneva": 3, "Helvetica": 21, "Monaco": 4,
            "New York": 2, "Palatino": 16, "Symbol": 23, "Times": 20}


def validate(path, name):
    """Follow the FOND references. System 7 can renumber the sfnt resources."""
    header, _, fork = RSRC["read_macbinary"](path)
    if header[65:69] != b"FFIL":
        raise ValueError(f"{name} is not a font suitcase")
    resources = RSRC["parse_rsrc"](fork)
    family = next((data for tag, rid, title, _, data in resources
                   if tag == b"FOND" and title == name.encode() and rid == FAMILIES[name]), None)
    if not family or struct.unpack_from(">h", family, 2)[0] != FAMILIES[name]:
        raise ValueError(f"{name} has no matching FOND family")
    # A size-zero association names the TrueType face for a style.
    faces = {rid for tag, rid, _, _, data in resources
             if tag == b"sfnt" and data[:4] in (b"\0\1\0\0", b"true") and len(data) >= 12}
    count = struct.unpack_from(">H", family, 52)[0] + 1
    styles = set()
    for i in range(count):
        size, style, rid = struct.unpack_from(">HHh", family, 54 + 6*i)
        if size == 0:
            if rid not in faces:
                raise ValueError(f"{name} is missing sfnt {rid}")
            styles.add(style)
    if 0 not in styles or (name == "Times" and not {1, 2, 3} <= styles):
        raise ValueError(f"{name} is missing standard TrueType faces")
    return fork


@contextmanager
def mounted(disk, writable=False):
    # hfsutils can update a volume. Never mount an original for extraction.
    with tempfile.TemporaryDirectory() as home:
        def run(*cmd):
            return subprocess.check_output(cmd, env=dict(os.environ, HOME=home, LC_ALL="C"))

        if not writable:
            copy = Path(home) / "source.dsk"
            if subprocess.call(["cp", "-c", disk, copy], stderr=subprocess.DEVNULL):
                shutil.copyfile(disk, copy)
            disk = copy
        run("hmount", disk)
        try:
            yield run
        finally:
            run("humount")


def prepare(disk, source=None):
    with tempfile.TemporaryDirectory() as tmp, mounted(disk, source is not None) as run:
        folder = b"Fonts" in run("hls", "-1a", ":System Folder:").splitlines()
        names = run("hls", "-1a", FONTS).decode("mac_roman").lower().splitlines() if folder else []
        missing = [name for name in FAMILIES if name.lower() not in names]
        if missing and not source:
            raise ValueError(f"missing {', '.join(missing)}")
        # Validate all incoming and existing files before writing. Leave
        # other families and already installed versions alone.
        original = {}
        if missing:
            if source.samefile(disk):
                raise ValueError("use a separate donor disk")
            with mounted(source) as donor:
                for name in missing:
                    path = Path(tmp) / name
                    donor("hcopy", "-m", f"{FONTS}:{name}", path)
                    original[name] = validate(path, name)
        for name in FAMILIES:
            if name not in missing:
                path = Path(tmp) / name
                run("hcopy", "-m", f"{FONTS}:{name}", path)
                validate(path, name)
        if not folder:
            run("hmkdir", FONTS)
        for name in missing:
            run("hcopy", "-m", Path(tmp) / name, f"{FONTS}:{name}")
            check = Path(tmp) / (name + ".check")
            run("hcopy", "-m", f"{FONTS}:{name}", check)
            if validate(check, name) != original[name]:
                raise ValueError(f"{disk} changed {name}'s resource fork")
        installed = f"installed {len(missing)}, " if missing else ""
        print(f"{disk.name}: {installed}verified {len(FAMILIES)} font families including Times")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--install-from", type=Path, help="fill gaps from this System disk in writable staging files")
    parser.add_argument("disks", nargs="+", type=Path, help="HFS disks to audit (read-only by default)")
    args = parser.parse_args()
    for disk in args.disks:
        try:
            prepare(disk, args.install_from)
        except (OSError, ValueError, IndexError, struct.error, subprocess.CalledProcessError) as error:
            parser.exit(1, f"System fonts in {disk}: {error}\n")
