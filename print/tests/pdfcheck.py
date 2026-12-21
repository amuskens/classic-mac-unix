#!/usr/bin/env python3
"""Second, independent check of the test PDFs with Python's zlib: xref
offsets, stream lengths, and that every Flate stream inflates fully.
Usage: pdfcheck.py DIR"""
import os
import re
import sys
import zlib


def check(path):
    d = open(path, "rb").read()
    assert d.startswith(b"%PDF-1."), "header"
    m = re.search(rb"startxref\s+(\d+)\s+%%EOF\s*$", d)
    assert m, "startxref"
    xo = int(m.group(1))
    assert d[xo:xo + 5] == b"xref\n", "xref position"
    hm = re.match(rb"xref\n0 (\d+)\n", d[xo:])
    n = int(hm.group(1))
    ent = xo + hm.end()
    offsets = {}
    for i in range(n):
        e = d[ent + 20 * i: ent + 20 * i + 20]
        assert len(e) == 20 and e[17:18] in (b"n", b"f"), "xref entry %d" % i
        if e[17:18] == b"n":
            offsets[i] = int(e[:10])
            assert d.startswith(b"%d 0 obj" % i, offsets[i]), "object %d offset" % i
    streams = 0
    for num, off in offsets.items():
        end = d.index(b"endobj", off)
        obj = d[off:end]
        s = obj.find(b"stream\n")
        if s < 0:
            continue
        lm = re.search(rb"/Length (\d+)( 0 R)?", obj[:s])
        length = int(lm.group(1))
        if lm.group(2):
            lo = offsets[length]
            length = int(re.match(rb"\d+ 0 obj\n(\d+)", d[lo:]).group(1))
        data = obj[s + 7: s + 7 + length]
        assert obj[s + 7 + length: s + 7 + length + 10] == b"\nendstream", "stream %d length" % num
        if b"/FlateDecode" in obj[:s]:
            z = zlib.decompressobj()
            z.decompress(data)
            assert z.eof and not z.unused_data, "stream %d does not inflate exactly" % num
        streams += 1
    return n - 1, streams


def main():
    bad = 0
    files = sorted(f for f in os.listdir(sys.argv[1]) if f.endswith(".pdf"))
    for f in files:
        try:
            check(os.path.join(sys.argv[1], f))
        except Exception as e:  # report every file
            print("pdfcheck.py: %s: %s" % (f, e))
            bad += 1
    print("pdfcheck.py (zlib): %d PDFs, %d bad" % (len(files), bad))
    return 1 if bad or not files else 0


if __name__ == "__main__":
    sys.exit(main())
