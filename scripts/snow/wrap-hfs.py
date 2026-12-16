#!/usr/bin/env python3 -I
"""Turn a bare HFS volume image (BasiliskII/Mini vMac style .dsk) into a
SCSI device image that Snow can boot: driver descriptor map, Apple partition
map, SCSI driver and one Apple_HFS partition holding the volume.

  wrap-hfs.py VOLUME.dsk OUT.hda [--template DEVICE.hda] [--extra-mb N]

The map and driver are copied from a template device image that already
boots in Snow (default: the OpenRetroSCSI 7.0.1 image in
~/repo/toolchain/snow/plus-net), then the block counts are rewritten for the
new volume. --extra-mb leaves that much space as an Apple_Free partition at
the end (room for a Linux partition later).
"""
import argparse
import shutil
import struct
from pathlib import Path

BS = 512
ap = argparse.ArgumentParser()
ap.add_argument("volume")
ap.add_argument("out")
ap.add_argument("--template", default=str(Path.home() / "repo/toolchain/snow/plus-net/plusnet-7.0.1-netok.hda"))
ap.add_argument("--extra-mb", type=int, default=0)
a = ap.parse_args()

tpl = open(a.template, "rb")
ddm = bytearray(tpl.read(BS))
assert ddm[:2] == b"ER", "template has no driver descriptor map"
entries = []
i = 1
while True:
    tpl.seek(BS * i)
    e = bytearray(tpl.read(BS))
    if e[:2] != b"PM":
        break
    entries.append(e)
    if i >= struct.unpack(">I", e[4:8])[0]:
        break
    i += 1
hfs = next(e for e in entries if e[48:80].split(b"\0")[0] == b"Apple_HFS")
hfs_start = struct.unpack(">I", hfs[8:12])[0]
tpl.seek(0)
head = bytearray(tpl.read(hfs_start * BS))  # DDM + map + driver

vol_size = Path(a.volume).stat().st_size
assert vol_size % BS == 0
vol_blocks = vol_size // BS
extra = a.extra_mb * 2048
total = hfs_start + vol_blocks + extra

struct.pack_into(">I", head, 4, total)  # sbBlkCount
keep = [e for e in entries if e[48:80].split(b"\0")[0] != b"Apple_Free"]
if extra:
    free = bytearray(BS)
    free[:2] = b"PM"
    struct.pack_into(">II", free, 8, hfs_start + vol_blocks, extra)
    free[16:20] = b"Extra"
    free[48:58] = b"Apple_Free"
    struct.pack_into(">I", free, 84, extra)
    keep.append(free)
for n, e in enumerate(keep, 1):
    struct.pack_into(">I", e, 4, len(keep))  # pmMapBlkCnt
    if e[48:80].split(b"\0")[0] == b"Apple_HFS":
        struct.pack_into(">I", e, 12, vol_blocks)  # pmPartBlkCnt
        struct.pack_into(">I", e, 84, vol_blocks)  # pmDataCnt
    head[n * BS:(n + 1) * BS] = e
for n in range(len(keep) + 1, len(entries) + 1):  # clear dropped entries
    head[n * BS:(n + 1) * BS] = bytes(BS)

with open(a.out, "wb") as o:
    o.write(head)
    with open(a.volume, "rb") as v:
        shutil.copyfileobj(v, o, 1 << 20)
    if extra:
        o.truncate(total * BS)
print(f"{a.out}: {total} blocks, HFS at {hfs_start} x {vol_blocks}, free {extra}")
