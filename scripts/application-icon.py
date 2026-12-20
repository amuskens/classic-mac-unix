#!/usr/bin/env python3
"""Extract System 7's generic application icon for the native desktop."""
import os
from pathlib import Path
import runpy
import struct
import subprocess
import sys
import tempfile

rsrc = runpy.run_path(str(Path(__file__).with_name("penguin-setup.py")))
APPLICATION = -3996  # kGenericApplicationIconResource
SIZES = {b"ICN#": 256, b"icl4": 512, b"icl8": 1024,
         b"ics#": 64, b"ics4": 128, b"ics8": 256}


def system_icon(disk):
    with tempfile.TemporaryDirectory() as home:
        def run(*cmd):
            subprocess.run(cmd, env=dict(os.environ, HOME=home), check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)

        system = Path(home) / "System.bin"
        run("hmount", disk)
        try:
            # MacBinary includes both forks. Raw hcopy would discard the icons.
            run("hcopy", "-m", ":System Folder:System", system)
        finally:
            run("humount")
        _, _, fork = rsrc["read_macbinary"](system)
    family = {}
    for entry in rsrc["parse_rsrc"](fork):
        tag, rid, _, attr, data = entry
        if rid == APPLICATION and len(data) == SIZES.get(tag) and not (attr & 1):
            family[tag] = entry
    # Each size needs its own one-bit mask. Finder can scale a missing size.
    return [entry for tag, entry in family.items()
            if (b"ics#" if tag.startswith(b"ics") else b"ICN#") in family]


def extract(output, disks):
    best = []
    for disk in disks:
        if not disk.is_file():
            continue
        try:
            family = system_icon(disk)
        except subprocess.CalledProcessError:
            # A bootable volume need not use the English System Folder name.
            continue
        except (OSError, struct.error, IndexError) as error:
            print(f"Skipping System artwork from {disk.name} ({error})", file=sys.stderr)
            continue
        if len(family) > len(best):
            best = family
        if len(best) == len(SIZES):
            break
    if best:
        output.write_bytes(rsrc["build_rsrc"](best))
    else:
        print("No System application icon found, using the native fallback", file=sys.stderr)


if __name__ == "__main__":
    extract(Path(sys.argv[1]), map(Path, sys.argv[2:]))
