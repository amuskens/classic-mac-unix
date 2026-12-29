#!/usr/bin/env python3
"""Read Speedometer 4.02's CPU score from an rfb.py screenshot, exactly.

The result window draws its figures in a bitmap font, so each digit is
always the same pixels. This cuts the CPU field into glyphs and looks
each one up in a table learned from screenshots checked by eye
(score-glyphs.txt beside this file). An unknown glyph prints as '?':
teach it with --learn FILE.png VALUE.

    score-read.py SHOT.png [...]          print the CPU score of each
    score-read.py --learn SHOT.png 0.780  add that shot's glyphs
    score-read.py --ticks SHOT.png        which tests the Performance
                                          Rating dialog has ticked
"""
import struct
import sys
import zlib
from pathlib import Path

TABLE = Path(__file__).with_name("score-glyphs.txt")
# CPU field of the result window at its usual place (x0, y0, x1, y1)
BOX = (180, 274, 260, 290)


def load(path):
    d = Path(path).read_bytes()
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    pos, idat, w = 8, b"", 0
    while pos < len(d):
        n, t = struct.unpack(">I4s", d[pos:pos + 8])
        body = d[pos + 8:pos + 8 + n]
        if t == b"IHDR":
            w, h = struct.unpack(">II", body[:8])
        elif t == b"IDAT":
            idat += body
        pos += 12 + n
    raw = zlib.decompress(idat)
    stride = 1 + w * 3
    rows = []
    for y in range(h):
        line = raw[y * stride:(y + 1) * stride]
        assert line[0] == 0, "rfb.py writes filter 0 only"
        rows.append(line[1:])
    return w, h, rows


def glyphs(path):
    w, h, rows = load(path)
    x0, y0, x1, y1 = BOX
    dark = [[sum(rows[y][x * 3:x * 3 + 3]) < 200 for x in range(x0, x1)]
            for y in range(y0, y1)]
    cols = [any(r[i] for r in dark) for i in range(x1 - x0)]
    out, i = [], 0
    while i < len(cols):
        if cols[i]:
            j = i
            while j < len(cols) and cols[j]:
                j += 1
            bits = "/".join("".join("#" if r[k] else "." for k in range(i, j))
                            for r in dark)
            out.append(bits)
            i = j
        else:
            i += 1
    return out


def table():
    t = {}
    if TABLE.exists():
        for line in TABLE.read_text().splitlines():
            if line.strip():
                ch, bits = line.split(" ", 1)
                t[bits] = ch
    return t


# Performance Rating dialog (Cmd-R) at its usual place: the inside of
# each test's check box (x0, y0, x1, y1), in the order of the dialog
TICKS = (("cpu", 146), ("graphics", 167), ("disk", 188), ("math", 209))


def ticks(path):
    w, h, rows = load(path)
    out = []
    for name, y in TICKS:
        dark = sum(sum(rows[yy][x * 3:x * 3 + 3]) < 200
                   for yy in range(y - 3, y + 4) for x in range(254, 262))
        if dark > 6:
            out.append(name)
    return out


def main(argv):
    if argv[:1] == ["--ticks"]:
        print(" ".join(ticks(argv[1])))
        return
    if argv[:1] == ["--learn"]:
        shot, value = argv[1], argv[2]
        g = glyphs(shot)
        if len(g) != len(value):
            sys.exit(f"{len(g)} glyphs but {len(value)} characters in {value}")
        t = table()
        for bits, ch in zip(g, value):
            if t.get(bits, ch) != ch:
                sys.exit(f"glyph already known as {t[bits]!r}, not {ch!r}")
            t[bits] = ch
        TABLE.write_text("".join(f"{c} {b}\n" for b, c in sorted(t.items(), key=lambda x: x[1])))
        print(f"learned {value}: {len(t)} glyphs known")
        return
    t = table()
    for shot in argv:
        print(shot, "".join(t.get(g, "?") for g in glyphs(shot)))


if __name__ == "__main__":
    main(sys.argv[1:])
