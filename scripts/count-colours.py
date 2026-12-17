#!/usr/bin/env python3
"""Count the colours in a QEMU screendump (binary PPM, P6): distinct
non-grey colours and non-grey pixels (r != g or g != b). Used to tell a Mac
screen in 256 colours from one in 256 grays (docs/macbox-robustness.md).

  scripts/count-colours.py SHOT.ppm [...]
"""
import sys

def read_ppm(path):
    data = open(path, "rb").read()
    fields, pos = [], 0
    while len(fields) < 4:                  # magic, width, height, maxval
        while data[pos:pos + 1].isspace(): pos += 1
        if data[pos:pos + 1] == b"#":
            pos = data.index(b"\n", pos) + 1; continue
        end = pos
        while not data[end:end + 1].isspace(): end += 1
        fields.append(data[pos:end]); pos = end
    if fields[0] != b"P6" or int(fields[3]) > 255:
        sys.exit(f"{path}: not an 8-bit binary PPM")
    w, h = int(fields[1]), int(fields[2])
    return w, h, data[pos + 1:pos + 1 + 3 * w * h]

for path in sys.argv[1:]:
    w, h, px = read_ppm(path)
    colours, n = set(), 0
    for i in range(0, len(px), 3):
        r, g, b = px[i], px[i + 1], px[i + 2]
        if r != g or g != b:
            n += 1; colours.add((r, g, b))
    print(f"{path}: {w}x{h}, {len(colours)} non-grey colours, {n} non-grey pixels")
