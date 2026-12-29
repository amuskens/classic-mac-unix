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

For tools/cards/rom-scan.py and the sysfs rom file (kernel patch 0221) it
can also carry what a video card's ROM has: a board ID, an sPRAMInit
record, a driver (sRsrcDrvrDir, sMacOS68020) and video mode sResources
with their parameter blocks. All of it is made up as well:

  mkdeclrom.py OUT --drhw 13b --board "ColorBoard 264 (synthetic)" --boardid 26 \\
      --pram 0000800000 --modes 1:1024,2:1024,4:1024,8:1024,32:4096 \\
      --driver-hex 207c00ff700010bc0000
"""
import argparse, struct

ap = argparse.ArgumentParser()
ap.add_argument("out")
ap.add_argument("--cat", default="3", help="category, hex (3 = display, 4 = network)")
ap.add_argument("--type", default="1", help="type, hex (1 = video / Ethernet)")
ap.add_argument("--drsw", default="1", help="DrSW, hex")
ap.add_argument("--drhw", default="26f", help="DrHW, hex (default 0x26F: a card macfb has no palette driver for)")
ap.add_argument("--board", default="Synthetic test card", help="board sResource name")
ap.add_argument("--func", help="functional sResource name (default Cat_Type_DrSW_DrHW style)")
ap.add_argument("--vendor"); ap.add_argument("--serial"); ap.add_argument("--rev")
ap.add_argument("--part"); ap.add_argument("--date")
ap.add_argument("--boardid", default="1234", help="sRsrcBoardId, hex")
ap.add_argument("--pram", help="sPRAMInit vendor bytes, hex (up to 6)")
ap.add_argument("--modes", help="video modes 0x80, 0x81, ...: BPP:ROWBYTES,...")
ap.add_argument("--driver-hex", help="68k code after a DRVR header, hex")
ap.add_argument("--size", default="640x480", help="the video modes' width x height")
ap.add_argument("--rom-size", type=int, help="pad the ROM to this many bytes (QEMU takes up to 131072 and maps "
                "it at the top of the slot: 131072 covers +0xFE0000 up, so the ColorBoard 264's register "
                "writes land in ROM, where QEMU drops them, instead of a bus error)")
a = ap.parse_args()
cat, typ, drsw, drhw = (int(x, 16) for x in (a.cat, a.type, a.drsw, a.drhw))
func = a.func or f"Test_{cat:x}_{typ:x}_{drsw:x}_{drhw:x}"

SIZE = a.rom_size or (4096 if (a.modes or a.driver_hex) else 1024)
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

def block(data):                # sBlock: a long length (itself included), then data
    return put(struct.pack(">I", len(data) + 4) + data)

btype = put(struct.pack(">4H", 1, 0, 0, 0))
bname = cstr(a.board)
ftype = put(struct.pack(">4H", cat, typ, drsw, drhw))
fname = cstr(func)
vendor = [(i, cstr(v)) for i, v in ((1, a.vendor), (2, a.serial), (3, a.rev), (4, a.part), (5, a.date)) if v]
pram = block(b"\0\0" + bytes.fromhex(a.pram).ljust(6, b"\0")[:6]) if a.pram else None
drvr = None
if a.driver_hex:
    name = b".Display_Video_Synthetic"
    hdr = struct.pack(">4H5H", 0x4C00, 0, 0, 0, 0, 0, 0, 0, 0) + bytes([len(name)]) + name
    hdr += b"\0" * (len(hdr) & 1)
    drvr_code = put(struct.pack(">I", len(hdr) + len(bytes.fromhex(a.driver_hex)) + 4) + hdr + bytes.fromhex(a.driver_hex))
    drvr = pos; pos += 8
    ent(drvr, 2, drvr_code); end(drvr + 4)        # 2 = sMacOS68020
modes = []
mw, mh = (int(x) for x in a.size.split("x"))
for i, m in enumerate(a.modes.split(",") if a.modes else []):
    bpp, row = (int(x) for x in m.split(":"))
    vp = struct.pack(">IH4HHHIIIHHHHI", 0, row, 0, 0, mh, mw, 0, 0, 0, 72 << 16, 72 << 16,
                     16 if bpp > 8 else 0, bpp, 3 if bpp > 8 else 1, 8 if bpp > 8 else bpp, 0)
    params = block(vp)
    mdir = pos; pos += 12
    ent(mdir, 1, params); imm(mdir + 4, 3, 1); end(mdir + 8)   # mVidParams, mPageCnt
    modes.append((0x80 + i, mdir))
vdir = None
if vendor:
    vdir = pos; pos += 4 * (len(vendor) + 1)
    for n, (i, at) in enumerate(vendor):
        ent(vdir + 4 * n, i, at)
    end(vdir + 4 * len(vendor))
bents = [("e", 1, btype), ("e", 2, bname), ("i", 0x20, int(a.boardid, 16))]
if pram is not None: bents.append(("e", 0x21, pram))
if vdir is not None: bents.append(("e", 0x24, vdir))
bdir = pos; pos += 4 * (len(bents) + 1)
for n, (k, i, v) in enumerate(bents):
    (ent if k == "e" else imm)(bdir + 4 * n, i, v)
end(bdir + 4 * len(bents))
fents = [(1, ftype), (2, fname)] + ([(4, drvr)] if drvr is not None else []) + modes
fdir = pos; pos += 4 * (len(fents) + 1)
for n, (i, v) in enumerate(fents):
    ent(fdir + 4 * n, i, v)
end(fdir + 4 * len(fents))
root = pos; pos += 3 * 4
ent(root, 1, bdir); ent(root + 4, 0x80, fdir); end(root + 8)
assert pos < SIZE - 20, "ROM too small"
# format block in the last 20 bytes: directory offset, length, CRC, revision,
# format, test pattern, reserved, byte lanes
fb = SIZE - 20
rom[fb:fb + 20] = struct.pack(">IIIBBIBB", (root - fb) & 0xFFFFFF, SIZE, 0, 1, 1, 0x5A932BC7, 0, 0x0F)
open(a.out, "wb").write(rom)
