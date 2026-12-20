#!/usr/bin/env python3 -I
"""Assemble a SCSI device image with an Apple partition map from partition
images.

  hda-assemble.py --template DEVICE.hda --out OUT.hda TYPE:NAME:IMAGE ...

The driver descriptor map (block 0), the partition map entry of the driver
and the driver itself are copied from TEMPLATE, a device image that already
boots a real Mac (its Apple_partition_map and Apple_Driver* entries, up to
its first Apple_HFS partition). The given partitions follow in order, each
starting on a 1 MB boundary, then the map is rewritten:

  1  Apple_partition_map (63 blocks, as Apple's tools make it)
  2  the template's driver partition(s)
  3+ TYPE:NAME:IMAGE in the order given

Linux (CONFIG_MAC_PARTITION) numbers partitions by map entry, so the
third argument becomes sda(2 + number of driver entries + 3)...
"""
import argparse
import struct
import sys
from pathlib import Path

BS = 512
ap = argparse.ArgumentParser()
ap.add_argument("--template", required=True)
ap.add_argument("--out", required=True)
ap.add_argument("parts", nargs="+", help="TYPE:NAME:IMAGE")
a = ap.parse_args()

tpl = open(a.template, "rb")
ddm = bytearray(tpl.read(BS))
if ddm[:2] != b"ER":
    sys.exit("template has no driver descriptor map")
n = struct.unpack(">I", tpl.read(BS)[4:8])[0]
tpl.seek(BS)
entries = [bytearray(tpl.read(BS)) for _ in range(n)]
ptype = lambda e: e[48:80].split(b"\0")[0]
pmap = next(e for e in entries if ptype(e) == b"Apple_partition_map")
drivers = [e for e in entries if ptype(e).startswith(b"Apple_Driver") or ptype(e) == b"Apple_Patches"]
hfs_tpl = next(e for e in entries if ptype(e) == b"Apple_HFS")
if not drivers:
    sys.exit("template has no driver partition")
drv_end = max(struct.unpack(">II", e[8:16])[0] + struct.unpack(">II", e[8:16])[1] for e in drivers)
tpl.seek(0)
head = bytearray(tpl.read(drv_end * BS))         # DDM, map area, driver code
map_blocks = struct.unpack(">I", pmap[12:16])[0]  # 63

new = [pmap] + drivers
pos = (drv_end + 2047) // 2048 * 2048            # 1 MB alignment
layout = []
for spec in a.parts:
    typ, name, img = spec.split(":", 2)
    size = Path(img).stat().st_size
    if size % BS:
        sys.exit(f"{img}: size not a multiple of {BS}")
    cnt = size // BS
    e = bytearray(hfs_tpl) if typ == "Apple_HFS" else bytearray(BS)
    e[:2] = b"PM"
    e[16:48] = name.encode("mac_roman").ljust(32, b"\0")[:32]
    e[48:80] = typ.encode().ljust(32, b"\0")[:32]
    struct.pack_into(">II", e, 8, pos, cnt)       # pmPyPartStart, pmPartBlkCnt
    struct.pack_into(">II", e, 80, 0, cnt)        # pmLgDataStart, pmDataCnt
    if typ != "Apple_HFS":
        # valid | allocated | in use | readable | writable
        struct.pack_into(">I", e, 88, 0x37)
    new.append(e)
    layout.append((typ, name, img, pos, cnt))
    pos += (cnt + 2047) // 2048 * 2048
total = pos
if len(new) > map_blocks:
    sys.exit("too many partitions for the map")
for e in new:
    struct.pack_into(">I", e, 4, len(new))        # pmMapBlkCnt
struct.pack_into(">I", ddm, 4, total)             # sbBlkCount
head[:BS] = ddm
for i in range(1, map_blocks + 1):
    head[i * BS:(i + 1) * BS] = new[i - 1] if i <= len(new) else bytes(BS)

with open(a.out, "wb") as o:
    o.write(head)
    zeros = bytes(65536)
    for typ, name, img, start, cnt in layout:
        o.seek(start * BS)
        with open(img, "rb") as f:
            while True:
                b = f.read(len(zeros))
                if not b:
                    break
                # The output was truncated above. Leave empty disk space
                # sparse on the build host while preserving every LBA.
                if b == zeros:
                    o.seek(len(b), 1)
                else:
                    o.write(b)
    o.truncate(total * BS)
for i, e in enumerate(new, 1):
    st, cnt = struct.unpack(">II", e[8:16])
    print(f"  sda{i}: {ptype(e).decode():20s} {e[16:48].split(b'\\0')[0].decode('mac_roman'):12s} "
          f"start {st:8d}  {cnt:8d} blocks ({cnt * BS / 1048576:.1f} MB)")
print(f"{a.out}: {total} blocks ({total * BS / 1048576:.0f} MB)")
