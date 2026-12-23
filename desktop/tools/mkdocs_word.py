#!/usr/bin/env python3
"""mkdocs_word.py DIR - write small Word files by hand for test_doc.

textutil only writes 16-bit text into full-size sectors. These cover the
rest of what doc.c reads: 8-bit text, a fast-save piece table with two
pieces, a field, table cells, streams in the small-stream area, and the
Word 6 layout. They follow [MS-CFB] and [MS-DOC] as doc.c understands
them; no version of Word wrote them.
"""
import struct
import sys

FREE, END, FATSECT = 0xFFFFFFFF, 0xFFFFFFFE, 0xFFFFFFFD


def compound(streams):
    """An OLE file whose streams (name, bytes < 4096) are all small streams."""
    mini, minifat, entries = b"", [], []
    for name, data in streams:
        start = len(mini) // 64
        count = (len(data) + 63) // 64
        mini += data.ljust(count * 64, b"\0")
        minifat += list(range(start + 1, start + count)) + [END]
        entries.append((name, 2, start, len(data)))
    mini = mini.ljust((len(mini) + 511) // 512 * 512, b"\0")
    nmini = len(mini) // 512
    assert len(minifat) <= 128
    fat = [FATSECT, END, END] + list(range(4, 3 + nmini)) + [END]
    fat += [FREE] * (128 - len(fat))
    minifat += [FREE] * (128 - len(minifat))

    def entry(name, kind, start, size, child=FREE, right=FREE):
        raw = name.encode("utf-16-le") + b"\0\0"
        return (raw.ljust(64, b"\0") + struct.pack("<HBB3I", len(raw), kind, 1, FREE, right, child) +
                b"\0" * 36 + struct.pack("<IQ", start, size))

    directory = entry("Root Entry", 5, 3, len(streams) and sum((len(d) + 63) // 64 * 64 for _, d in streams), child=1)
    for i, (name, kind, start, size) in enumerate(entries):
        directory += entry(name, kind, start, size, right=i + 2 if i + 1 < len(entries) else FREE)
    directory = directory.ljust(512, b"\0")
    header = (bytes.fromhex("d0cf11e0a1b11ae1") + b"\0" * 16 + struct.pack("<HHHHH", 0x3E, 3, 0xFFFE, 9, 6) + b"\0" * 6 +
              struct.pack("<IIIIIIIII", 0, 1, 1, 0, 4096, 2, 1, END, 0) + struct.pack("<I", 0) + struct.pack("<I", FREE) * 108)
    assert len(header) == 512
    return header + struct.pack("<128I", *fat) + directory + struct.pack("<128I", *minifat) + mini


def word97():
    one = (b"Small caf\xe9 \x93quoted\x94. \x13 HYPERLINK \"x\" \x14link text\x15\r" b"A1\x07" b"B1\x07\x07")
    two = "Dvo\u0159\u00e1k wide\rThe last line.\r"
    fib = bytearray(0x400)
    struct.pack_into("<HH", fib, 0, 0xA5EC, 0x00C1)
    struct.pack_into("<H", fib, 0x0A, 0x0200)
    struct.pack_into("<I", fib, 0x4C, len(one) + len(two))
    main = bytes(fib) + one.ljust(0x100, b"\0") + two.encode("utf-16-le")
    plc = struct.pack("<3I", 0, len(one), len(one) + len(two))
    plc += struct.pack("<HIH", 0, 0x400 * 2 | 0x40000000, 0) + struct.pack("<HIH", 0, 0x500, 0)
    clx = b"\x01" + struct.pack("<H", 2) + b"\0\0" + b"\x02" + struct.pack("<I", len(plc)) + plc
    table = b"\0" * 16 + clx
    main = bytearray(main)
    struct.pack_into("<II", main, 0x1A2, 16, len(clx))
    return compound([("WordDocument", bytes(main)), ("1Table", table)])


def word6():
    text = b"Word six caf\xe9.\rThe last line.\r"
    fib = bytearray(0x300)
    struct.pack_into("<HH", fib, 0, 0xA5DC, 0x0065)
    struct.pack_into("<I", fib, 0x18, 0x300)
    struct.pack_into("<I", fib, 0x34, len(text))
    return compound([("WordDocument", bytes(fib) + text)])


out = sys.argv[1]
open(out + "/synthetic.word97.doc", "wb").write(word97())
open(out + "/synthetic.word6.doc", "wb").write(word6())
