#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read a NuBus declaration ROM image and show what a Linux driver needs.

    python3 tools/cards/rom-scan.py ROM [--out DIR]

ROM is the file the card's /sys/bus/nubus/devices/slot.N/rom gives (kernel
patch 0221; nubus-report --rom DIR copies it), or any image in the same
order: the ROM's bytes on its own byte lanes, format block last.

It prints the format block, the board sResource (name, board ID, the
sPRAMInit bytes the Slot Manager copies into slot PRAM, primary init), and
for each functional sResource its type and DrHW, its driver and its video
modes with their parameter blocks (depth, row bytes, base offset).

Then it looks through the driver and the primary init for the register
addresses kernel patch 0220 (CLUT) and 0222 (depth) take from MAME's
model of the RasterOps ColorBoard 264: the Bt473 at +0xFF7000/+0xFF7004
and the depth register at +0xFF6004, as 32-bit constants (0x00FF7000,
0xFsFF7000) and as 16-bit displacements from a register that holds
0xFsFF0000 or 0xFsFF6000 (0x7000, 0x7004, 0x6004, 0x1000). Every hit is
printed with the code around it. With --out it also writes each driver
and the primary init as raw code with an objdump command line, for
reading the code itself:

    m68k-linux-gnu-objdump -b binary -m m68k:68020 -D --adjust-vma=OFF FILE

A hit is a lead, not proof: a constant can be data. Proof is the driver's
SetEntries (its Control call, csCode 3) writing the index and then three
bytes to these addresses, and its SetMode (csCode 2) or the primary init
writing the depth register.
"""
import argparse
import os
import struct
import sys

ap = argparse.ArgumentParser()
ap.add_argument("rom")
ap.add_argument("--out")
a = ap.parse_args()
rom = open(a.rom, "rb").read()
N = len(rom)
if N < 20:
    sys.exit(f"{a.rom}: {N} bytes, too short for a format block")


def be(off, n):
    return int.from_bytes(rom[off:off + n], "big") if 0 <= off and off + n <= N else None


def s24(v):
    return v - (1 << 24) if v & 0x800000 else v


fb = N - 20
doff, length, crc, rev, fmt, pattern, _, lanes = struct.unpack(">IIIBBIBB", rom[fb:])
print(f"format block: length {length} (file {N}), CRC {crc:08x}, revision {rev}, format {fmt}, "
      f"test pattern {pattern:08x}{'' if pattern == 0x5A932BC7 else ' (WRONG)'}, byte lanes {lanes:02x}")
root = fb + s24(doff & 0xFFFFFF)


def readdir(at):
    """(id, offset field position, 24-bit value) until the 0xFF end marker"""
    out = []
    for i in range(256):
        e = be(at + 4 * i, 4)
        if e is None:
            break
        rid, val = e >> 24, e & 0xFFFFFF
        if rid == 0xFF:
            break
        out.append((rid, at + 4 * i, val))
    return out


def target(pos, val):
    return pos + s24(val)


def cstr(at):
    if at is None or not 0 <= at < N:
        return "?"
    e = rom.find(b"\0", at, min(N, at + 256))
    return rom[at:e if e >= 0 else at + 64].decode("latin-1")


def sblock(at):
    n = be(at, 4)
    if n is None or n < 4 or at + n > N:
        return None
    return rom[at + 4:at + n]


code = []   # (name, start offset in the image, bytes)
print()
for rid, pos, val in readdir(root):
    d = target(pos, val)
    ents = {i: (p, v) for i, p, v in readdir(d)}
    t = ents.get(1)
    kind = struct.unpack(">4H", rom[target(*t):target(*t) + 8]) if t else None
    name = cstr(target(*ents[2])) if 2 in ents else "?"
    if rid < 0x80:
        print(f"board sResource {rid:#04x}: {name!r}")
        if 0x20 in ents:
            print(f"  board ID: 0x{ents[0x20][1] & 0xFFFF:04x} (the first two bytes of the slot's PRAM)")
        if 0x21 in ents:
            b = sblock(target(*ents[0x21]))
            print(f"  sPRAMInit: {b.hex(' ') if b is not None else '?'} (2 reserved bytes, then vendorUse1-6)")
        if 0x22 in ents:
            at = target(*ents[0x22])
            b = sblock(at)
            if b is not None:
                print(f"  primary init: {len(b)} bytes at 0x{at + 4:x} (revision {b[0]}, CPU {b[1]})")
                code.append(("primary-init", at + 4, b))
        if 0x24 in ents:
            v = target(*ents[0x24])
            for i, p, val in readdir(v):
                label = {1: "vendor", 2: "serial", 3: "revision", 4: "part", 5: "date"}.get(i, f"{i:#x}")
                print(f"  {label}: {cstr(target(p, val))!r}")
        continue
    print(f"functional sResource {rid:#04x}: {name!r}, category {kind[0]:#x} type {kind[1]:#x} "
          f"DrSW {kind[2]:#x} DrHW {kind[3]:#x}" if kind else f"functional sResource {rid:#04x}: no type")
    if 4 in ents:
        for i, p, val in readdir(target(*ents[4])):
            at = target(p, val)
            b = sblock(at)
            if b is None:
                continue
            dname = b[18:19 + b[18]].decode("latin-1")[1:] if len(b) > 19 else "?"
            ops = struct.unpack(">5H", b[8:18]) if len(b) >= 18 else ()
            print(f"  driver {i:#x} ({'sMacOS68020' if i == 2 else 'sMacOS68000' if i == 1 else 'other'}): "
                  f"{len(b)} bytes at 0x{at + 4:x}, DRVR {dname!r}, open/prime/control/status/close at "
                  + "/".join(f"0x{o:x}" for o in ops))
            code.append((f"driver-{rid:02x}-{i:x}", at + 4, b))
    for m in sorted(i for i in ents if 0x80 <= i <= 0xFE):
        md = {i: (p, v) for i, p, v in readdir(target(*ents[m]))}
        vp = sblock(target(*md[1])) if 1 in md else None
        if vp is None or len(vp) < 42:
            print(f"  mode {m:#x}: no parameter block")
            continue
        base, row = struct.unpack(">IH", vp[:6])
        top, left, bottom, right = struct.unpack(">4h", vp[6:14])
        ptype, psize, ccount, csize = struct.unpack(">4H", vp[30:38])
        print(f"  mode {m:#x}: {psize} bpp ({ccount}x{csize}, pixel type {ptype}), {right - left}x{bottom - top}, "
              f"{row} bytes a row, base offset 0x{base:x}")
print()

# register leads in the code
leads = {
    b"\x00\xff\x70\x00": "+0xFF7000 (Bt473 address) as a 24-bit slot offset",
    b"\x00\xff\x70\x04": "+0xFF7004 (Bt473 data) as a 24-bit slot offset",
    b"\x00\xff\x60\x04": "+0xFF6004 (depth register) as a 24-bit slot offset",
    b"\x00\xff\x60\x00": "+0xFF6000 (control registers) as a 24-bit slot offset",
    b"\x00\xff\x00\x00": "+0xFF0000, a base for 16-bit displacements",
}
for s in range(9, 15):
    for k, (o, what) in enumerate(((0xFF7000, "Bt473 address"), (0xFF7004, "Bt473 data"),
                                    (0xFF6004, "depth register"), (0xFF6000, "control registers"))):
        leads[struct.pack(">I", 0xF0000000 | s << 24 | o)] = f"slot {s:X} +0x{o:X} ({what}) as a full address"
words = {0x7000: "Bt473 address from +0xFF0000", 0x7004: "Bt473 data from +0xFF0000",
         0x1000: "Bt473 address from +0xFF6000", 0x1004: "Bt473 data from +0xFF6000",
         0x6004: "depth register from +0xFF0000", 0x0004: None}
SLOT_TRAP = b"\xa0\x6e"   # _SlotManager
for name, start, b in code:
    hits = []
    for pat, what in leads.items():
        i = b.find(pat)
        while i >= 0:
            hits.append((i, what))
            i = b.find(pat, i + 1)
    for i in range(0, len(b) - 1, 2):
        w = be(start + i, 2)
        # d16(An) after a move/or/and to memory: only count words that follow an opcode word
        if words.get(w) and i >= 2:
            op = be(start + i - 2, 2)
            if op is not None and (op >> 12) in (1, 2, 3) and (op >> 3 & 7) == 5 or ((op >> 6 & 7) == 5 and (op >> 12) in (1, 2, 3)):
                hits.append((i, f"d16 0x{w:04x} ({words[w]}) after opcode {op:04x}"))
    i = b.find(SLOT_TRAP)
    while i >= 0:
        if i % 2 == 0:
            hits.append((i, "_SlotManager trap (sReadPRAMRec/sPutPRAMRec are made through it)"))
        i = b.find(SLOT_TRAP, i + 1)
    print(f"{name}: {len(b)} bytes, {len(hits)} lead(s)")
    for i, what in sorted(hits):
        ctx = b[max(0, i - 8):i + 12]
        print(f"  +0x{i:04x} (image 0x{start + i:x}): {what}\n      {ctx.hex(' ')}")
    if a.out:
        os.makedirs(a.out, exist_ok=True)
        f = os.path.join(a.out, f"{name}.bin")
        open(f, "wb").write(b)
        print(f"  wrote {f}: m68k-linux-gnu-objdump -b binary -m m68k:68020 -D --adjust-vma=0x{start:x} {f}")
if not code:
    print("no driver and no primary init found")
