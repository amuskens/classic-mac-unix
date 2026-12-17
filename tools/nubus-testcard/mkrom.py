#!/usr/bin/env python3
"""Build the NuBus declaration ROM for the passthrough test card.

    mkrom.py DRIVER.bin OUT.rom

The card is QEMU's nubus-macfb (-device nubus-macfb,slot=12,romfile=OUT.rom).
The ROM uses all four byte lanes (0x0F), so QEMU can map the file as-is at
the top of the slot's 16 MB standard space. Layout follows "Designing Cards
and Drivers for the Macintosh Family" (3rd ed.), chapter 8, and Basilisk II's
slot_rom.cpp (which builds the same structures for its virtual card):

  format block (last 20 bytes) -> sResource directory
    0x01 board sResource: type (Board), name, BoardId, VendorInfo
    0x80 video sResource: type (Display/Video/Apple/0x5154), name,
         driver directory (sMacOS68020 -> DRIVER.bin), flags (32-bit), HWDevId,
         MinorBase 0, MinorLength 4 MB, mode 0x80 (640x480, 8 bpp)
"""
import struct, sys

drv_path, out_path = sys.argv[1], sys.argv[2]
driver = open(drv_path, "rb").read()

rom = bytearray()


def here():
    return len(rom)


def align():
    if len(rom) & 1:
        rom.append(0)


def raw(b):
    a = here(); rom.extend(b); align(); return a


def cstr(s):
    return raw(s.encode() + b"\0")


def u32(v):
    return raw(struct.pack(">I", v))


class Dir:
    """An sResource list: entries of id + 24-bit value or offset, then $FF."""
    def __init__(self, entries):
        self.entries = entries  # (id, kind, value) kind: 'off' (target address) or 'imm'

    def emit(self):
        a = here()
        for i, (rid, kind, val) in enumerate(sorted(self.entries)):
            at = a + 4 * i
            v = (val - at) & 0xFFFFFF if kind == "off" else val & 0xFFFFFF
            rom.extend(bytes([rid]) + v.to_bytes(3, "big"))
        rom.extend(b"\xff\0\0\0")
        return a


DRHW = 0x5154          # 'QT': this card's hardware ID (not Apple-assigned)
BOARD_ID = 0x7E51      # not Apple-assigned; fine for a test card

# --- board sResource
b_type = raw(struct.pack(">4H", 1, 0, 0, 0))            # CatBoard
b_name = cstr("QEMU NuBus Test Card (apple-linux passthrough)")
v_id = cstr("apple-linux")
v_rev = cstr("1.0")
v_part = cstr("nubus-testcard")
vendor = Dir([(1, "off", v_id), (3, "off", v_rev), (4, "off", v_part)]).emit()
board = Dir([(1, "off", b_type), (2, "off", b_name), (0x20, "imm", BOARD_ID), (0x24, "off", vendor)]).emit()

# --- video sResource
t_video = raw(struct.pack(">4H", 3, 1, 1, DRHW))          # CatDisplay, TypVideo, DrSwApple
n_video = cstr("Display_Video_Apple_QEMUTest")
drv_block = raw(struct.pack(">I", len(driver) + 4) + driver)
drv_dir = Dir([(2, "off", drv_block)]).emit()           # sMacOS68020
minor_base = u32(0)
minor_len = u32(0x400000)
# VPBlock for 640x480x8: length, baseOffset, rowBytes, bounds, version,
# packType, packSize, hRes, vRes, pixelType, pixelSize, cmpCount, cmpSize,
# planeBytes, reserved
vp = raw(struct.pack(">IIH4hHHIIIHHHHII", 50, 0x1000, 1024, 0, 0, 480, 640, 0, 0, 0,
                     0x480000, 0x480000, 0, 8, 1, 8, 0, 0))
mode8 = Dir([(1, "off", vp), (3, "imm", 1), (4, "imm", 0)]).emit()   # params, 1 page, clutType
# sRsrcFlags 6 = fOpenAtStart | f32BitMode. Without f32BitMode the ROM's
# GetDevBase (ROM+0x5BA6, F1ACAD13) builds a 24-bit style base 0xFss00000
# (0xFCC00000 for slot C) instead of 0xFs000000 + minorBase.
video = Dir([(1, "off", t_video), (2, "off", n_video), (4, "off", drv_dir), (7, "imm", 6), (8, "imm", 1),
             (0x0A, "off", minor_base), (0x0B, "off", minor_len), (0x80, "off", mode8)]).emit()

root = Dir([(1, "off", board), (0x80, "off", video)]).emit()

# --- pad to a 4-byte multiple, then the format block (20 bytes)
while (len(rom) + 20) % 4:
    rom.append(0)
fb = here()
length = fb + 20
rom.extend(((root - fb) & 0xFFFFFF).to_bytes(4, "big"))   # id 0 + offset of the directory
rom.extend(struct.pack(">I", length))
rom.extend(b"\0\0\0\0")                                   # CRC, below
rom.extend(bytes([1, 1]))                                 # revision 1, format 1 (Apple)
rom.extend(struct.pack(">I", 0x5A932BC7))                 # test pattern
rom.extend(bytes([0, 0x0F]))                              # reserved, byte lanes 0-3

# CRC as the Slot Manager computes it (and Basilisk's ChecksumSlotROM):
# rotate left 1, add byte, over the whole declaration data with CRC = 0
crc = 0
for b in rom:
    crc = ((crc << 1) | (crc >> 31)) & 0xFFFFFFFF
    crc = (crc + b) & 0xFFFFFFFF
rom[fb + 8:fb + 12] = struct.pack(">I", crc)
open(out_path, "wb").write(rom)
print(f"{out_path}: {len(rom)} bytes, driver {len(driver)} bytes, CRC {crc:08x}")
