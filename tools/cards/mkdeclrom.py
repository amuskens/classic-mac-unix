#!/usr/bin/env python3
"""Synthetic NuBus declaration ROM for testing Linux's NuBus code, macfb and
nubus-report in QEMU (q800: -device nubus-macfb,slot=N,romfile=F, or
-global nubus-macfb.romfile=F to give the built-in DAFB at slot 9 a ROM so
Linux sees "a card in slot 9" holding the frame buffer).

All four byte lanes (0x0F), one board sResource (ID 1) and one functional
sResource (ID 0x80). Everything in it is made-up test data, not a dump of
any real card.

  mkdeclrom.py OUT --drhw 13b --board "RasterOps ColorBoard 264 (synthetic)"
  mkdeclrom.py OUT --cat 4 --type 1 --drsw 0 --drhw 118 --board "Ethernet NB TP (synthetic)"
  mkdeclrom.py OUT --drsw 1a5 --drhw 7777 --board "TrueColor 24 (synthetic)" \\
      --vendor "Test Vendor" --part TC24 --rev 1.0 --date 1990

Linux checks the test pattern and the directory offsets, not the CRC.
"""
import argparse, struct

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--cat", default="3", help="category, hex (3 = display, 4 = network)")
ap.add_argument("--type", default="1", help="type, hex (1 = video / Ethernet)")
ap.add_argument("--drsw", default="1", help="DrSW, hex")
ap.add_argument("--drhw", default="13b", help="DrHW, hex")
ap.add_argument("--board", default="Synthetic test card", help="board sResource name")
ap.add_argument("--func", help="functional sResource name (default Cat_Type_DrSW_DrHW style)")
ap.add_argument("--vendor"); ap.add_argument("--serial"); ap.add_argument("--rev")
ap.add_argument("--part"); ap.add_argument("--date")
a = ap.parse_args()
cat, typ, drsw, drhw = (int(x, 16) for x in (a.cat, a.type, a.drsw, a.drhw))
func = a.func or f"Test_{cat:x}_{typ:x}_{drsw:x}_{drhw:x}"

SIZE = 1024
rom = bytearray(SIZE)
pos = 0

def put(b):
    global pos
    at = pos
    rom[pos:pos + len(b)] = b
    pos += len(b) + (len(b) & 1)
    return at

def ent(at, rid, target):       # entry: ID + 24-bit offset relative to the entry
    rom[at:at + 4] = bytes([rid]) + ((target - at) & 0xFFFFFF).to_bytes(3, "big")

def imm(at, rid, val):          # entry with a 24-bit immediate value
    rom[at:at + 4] = bytes([rid]) + val.to_bytes(3, "big")

def end(at):
    rom[at:at + 4] = b"\xff\x00\x00\x00"

def cstr(s):
    return put(s.encode() + b"\0")

btype = put(struct.pack(">4H", 1, 0, 0, 0))
bname = cstr(a.board)
ftype = put(struct.pack(">4H", cat, typ, drsw, drhw))
fname = cstr(func)
vendor = [(i, cstr(v)) for i, v in ((1, a.vendor), (2, a.serial), (3, a.rev), (4, a.part), (5, a.date)) if v]
vdir = None
if vendor:
    vdir = pos; pos += 4 * (len(vendor) + 1)
    for n, (i, at) in enumerate(vendor):
        ent(vdir + 4 * n, i, at)
    end(vdir + 4 * len(vendor))
bdir = pos; n = 0
pos += 4 * (4 + (vdir is not None))
ent(bdir, 1, btype); ent(bdir + 4, 2, bname); imm(bdir + 8, 0x20, 0x1234); n = 3
if vdir is not None:
    ent(bdir + 4 * n, 0x24, vdir); n += 1
end(bdir + 4 * n)
fdir = pos; pos += 3 * 4
ent(fdir, 1, ftype); ent(fdir + 4, 2, fname); end(fdir + 8)
root = pos; pos += 3 * 4
ent(root, 1, bdir); ent(root + 4, 0x80, fdir); end(root + 8)
assert pos < SIZE - 20, "ROM too small"
# format block in the last 20 bytes: directory offset, length, CRC, revision,
# format, test pattern, reserved, byte lanes
fb = SIZE - 20
rom[fb:fb + 20] = struct.pack(">IIIBBIBB", (root - fb) & 0xFFFFFF, SIZE, 0, 1, 1, 0x5A932BC7, 0, 0x0F)
open(a.out, "wb").write(rom)
