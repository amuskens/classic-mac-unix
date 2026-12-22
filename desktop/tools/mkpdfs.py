#!/usr/bin/env python3
"""mkpdfs.py DIR - write the PDF files that test_pdf reads.

Each file is put together here object by object, so that every way of
storing a PDF that pdf.c reads has a small file with known contents:
old and new cross-reference tables, object streams, each filter, an
update appended to a file, and a file whose table is wrong. Needs Pillow
for the one JPEG. The results are committed.
"""
import base64
import io
import struct
import sys
import zlib

from PIL import Image

RED, GREEN, BLUE, YELLOW = (255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0)


class Pdf:
    def __init__(self):
        self.objs = []          # (kind, bytes): kind 's' for a stream

    def add(self, body, kind="o"):
        self.objs.append((kind, body if isinstance(body, bytes) else body.encode("latin-1")))
        return len(self.objs)

    def stream(self, data, extra="", pack="flate"):
        if pack == "flate":
            data, extra = zlib.compress(data), extra + " /Filter /FlateDecode"
        head = f"<< /Length {len(data)}{extra} >>\nstream\n".encode("latin-1")
        return self.add(head + data + b"\nendstream", "s")

    def reserve(self):
        self.objs.append(None)
        return len(self.objs)

    def put(self, num, body):
        self.objs[num - 1] = ("o", body.encode("latin-1"))

    def pages(self, kids, box="[0 0 200 120]", extra=""):
        """kids: (contents, resources, extra entries). Returns the catalog."""
        tree = self.reserve()
        refs = []
        for contents, resources, more in kids:
            refs.append(self.add(f"<< /Type /Page /Parent {tree} 0 R /Contents {contents} 0 R /Resources {resources} {more} >>"))
        self.put(tree, f"<< /Type /Pages /Kids [{' '.join(f'{r} 0 R' for r in refs)}] /Count {len(refs)} /MediaBox {box} {extra} >>")
        return self.add(f"<< /Type /Catalog /Pages {tree} 0 R >>")

    def classic(self, root, wrong=0):
        out = bytearray(b"%PDF-1.4\n%\xe2\xe3\xcf\xd3\n")
        offs = []
        for i, (kind, body) in enumerate(self.objs):
            offs.append(len(out))
            out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
        xref = len(out)
        out += f"xref\n0 {len(offs) + 1}\n0000000000 65535 f \n".encode()
        for o in offs:
            out += f"{o + wrong:010d} 00000 n \n".encode()
        out += f"trailer\n<< /Size {len(offs) + 1} /Root {root} 0 R >>\nstartxref\n{xref + wrong}\n%%EOF\n".encode()
        return bytes(out)

    def modern(self, root):
        """Everything but streams inside an object stream; the table is a stream with a PNG predictor."""
        out = bytearray(b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
        inside = [(i + 1, body) for i, (kind, body) in enumerate(self.objs) if kind == "o"]
        index, data = "", b""
        for num, body in inside:
            index += f"{num} {len(data)} "
            data += body + b"\n"
        packed = zlib.compress(index.encode() + data)
        stm = len(self.objs) + 1
        entries = {}
        for i, (kind, body) in enumerate(self.objs):
            if kind == "s":
                entries[i + 1] = (1, len(out), 0)
                out += f"{i + 1} 0 obj\n".encode() + body + b"\nendobj\n"
        entries[stm] = (1, len(out), 0)
        out += (f"{stm} 0 obj\n<< /Type /ObjStm /N {len(inside)} /First {len(index)} /Length {len(packed)} /Filter /FlateDecode >>\nstream\n".encode() +
                packed + b"\nendstream\nendobj\n")
        for k, (num, body) in enumerate(inside):
            entries[num] = (2, stm, k)
        xref = len(out)
        entries[stm + 1] = (1, xref, 0)
        rows = [struct.pack(">BIH", 0, 0, 65535)] + [struct.pack(">BIH", *entries[n]) for n in range(1, stm + 2)]
        raw, prev = b"", bytes(7)
        for row in rows:    # PNG "up" rows
            raw += b"\x02" + bytes((a - b) & 255 for a, b in zip(row, prev))
            prev = row
        packed = zlib.compress(raw)
        out += (f"{stm + 1} 0 obj\n<< /Type /XRef /Size {stm + 2} /W [1 4 2] /Root {root} 0 R /Length {len(packed)} /Filter /FlateDecode "
                f"/DecodeParms << /Predictor 12 /Columns 7 >> >>\nstream\n").encode() + packed + b"\nendstream\nendobj\n"
        out += f"startxref\n{xref}\n%%EOF\n".encode()
        return bytes(out)


def lzw(data):
    """PDF's LZW with the early change."""
    table = {bytes([i]): i for i in range(256)}
    bits, acc, n, width, out = 0, 0, 0, 9, bytearray()

    def emit(code):
        nonlocal acc, n
        acc = acc << width | code
        n += width
        while n >= 8:
            out.append(acc >> (n - 8) & 255)
            n -= 8

    emit(256)
    cur = b""
    for b in data:
        nxt = cur + bytes([b])
        if nxt in table:
            cur = nxt
            continue
        emit(table[cur])
        table[nxt] = len(table) + 2
        if len(table) + 2 >= (1 << width) - 1 and width < 12:
            width += 1
        if len(table) + 2 >= 4094:
            emit(256)
            table = {bytes([i]): i for i in range(256)}
            width = 9
        cur = bytes([b])
    if cur:
        emit(table[cur])
    emit(257)
    if n:
        out.append(acc << (8 - n) & 255)
    return bytes(out)


def runlength(data):
    out = bytearray()
    for i in range(0, len(data), 100):
        chunk = data[i:i + 100]
        out += bytes([len(chunk) - 1]) + chunk
    return bytes(out) + b"\x80"


def shapes():
    p = Pdf()
    content = b"""
1 0 0 rg 10 70 40 40 re f
0 1 0 rg 60 70 40 40 re f
q 0 0 1 rg 1 0 0 1 100 0 cm 10 70 40 40 re f Q
1 1 0 rg 160 70 m 190 70 l 190 110 l 160 110 l h f
0 g 10 10 m 50 10 l 30 50 l f
0.5 g 60 10 40 40 re 70 20 20 20 re f*
0 0 1 RG 4 w 115 15 30 30 re S
q 160 10 20 40 re W n 1 0 0 rg 150 0 50 60 re f Q
0 1 0 rg 20 0 0 20 30 90 cm
0.4 0 m 0.4 0.22 0.22 0.4 0 0.4 c -0.22 0.4 -0.4 0.22 -0.4 0 c -0.4 -0.22 -0.22 -0.4 0 -0.4 c 0.22 -0.4 0.4 -0.22 0.4 0 c f
"""
    c = p.stream(content, pack=None)
    return p, p.pages([(c, "<< >>", "")])


def text():
    p = Pdf()
    helv = p.add("<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>")
    bold = p.add("<< /Type /Font /Subtype /Type1 /BaseFont /Times-Bold >>")
    cour = p.add("<< /Type /Font /Subtype /Type1 /BaseFont /Courier /Encoding /MacRomanEncoding >>")
    # A font with widths, its own code for each letter and a map back to Unicode.
    cmap = b"1 begincodespacerange <00> <ff> endcodespacerange\n2 beginbfchar <01> <0050> <02> <0044> endbfchar\n1 beginbfrange <03> <04> <0046> endbfrange\n"
    tu = p.stream(cmap)
    odd = p.add(f"<< /Type /Font /Subtype /TrueType /BaseFont /ABCDEF+Odd /FirstChar 1 /LastChar 4 /Widths [600 700 500 600] /ToUnicode {tu} 0 R >>")
    form = p.stream(b"BT /F1 10 Tf 0 0 Td (inside a form) Tj ET", f" /Type /XObject /Subtype /Form /BBox [0 0 200 20] /Matrix [1 0 0 1 20 20] /Resources << /Font << /F1 {helv} 0 R >> >>")
    content = (b"BT /F1 24 Tf 20 160 Td (Large heading) Tj ET\n"
               b"BT /F1 12 Tf 14 TL 20 130 Td (The quick brown fox, caf\\351.) Tj T* [(Kerned) -300 (and) 20 (tight)] TJ (Next line) ' ET\n"
               b"BT /F2 12 Tf 1 0 0 1 20 80 Tm (Times bold words) Tj ET\n"
               b"BT /F3 10 Tf 1 0 0 rg 20 60 Td (Courier caf\\216 red) Tj ET\n"
               b"BT /F4 12 Tf 0 g 200 60 Td <01020304> Tj ET\n"
               b"BT /F1 12 Tf 3 Tr 200 130 Td (invisible words) Tj 0 Tr ET\n"
               b"/Fm1 Do\n")
    c = p.stream(content)
    res = f"<< /Font << /F1 {helv} 0 R /F2 {bold} 0 R /F3 {cour} 0 R /F4 {odd} 0 R >> /XObject << /Fm1 {form} 0 R >> >>"
    return p, p.pages([(c, res, "")], box="[0 0 300 200]")


def quarters(w=8, h=8):
    im = Image.new("RGB", (w, h))
    for i, c in enumerate((RED, GREEN, BLUE, YELLOW)):
        im.paste(c, (i % 2 * w // 2, i // 2 * h // 2, i % 2 * w // 2 + w // 2, i // 2 * h // 2 + h // 2))
    return im


def images():
    p = Pdf()
    q = quarters()
    rows = b"".join(b"\x00" + q.tobytes()[y * 24:y * 24 + 24] for y in range(8))
    rgb = p.stream(zlib.compress(rows), " /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 8 /ColorSpace /DeviceRGB "
                   "/Filter /FlateDecode /DecodeParms << /Predictor 15 /Colors 3 /Columns 8 >>", pack=None)
    gray = p.stream(bytes([0] * 8 + [255] * 8) * 4, " /Type /XObject /Subtype /Image /Width 4 /Height 8 /BitsPerComponent 8 /ColorSpace /DeviceGray")
    # 4 x 2 pixels, 4 bits each, indexes into red, green, blue, yellow.
    idx = p.stream(bytes([0x01, 0x23, 0x32, 0x10]), " /Type /XObject /Subtype /Image /Width 4 /Height 2 /BitsPerComponent 4 "
                   "/ColorSpace [/Indexed /DeviceRGB 3 <ff000000ff000000ffffff00>]")
    # A stencil: the left half is painted in the fill colour.
    mask = p.stream(bytes([0x0f] * 8), " /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 1 /ImageMask true")
    b = io.BytesIO()
    quarters(64, 64).save(b, "JPEG", quality=95, subsampling=0)
    jpg = p.stream(b.getvalue(), " /Type /XObject /Subtype /Image /Width 64 /Height 64 /BitsPerComponent 8 /ColorSpace /DeviceRGB /Filter /DCTDecode", pack=None)
    # A blue square whose soft mask shows only its top half.
    sm = p.stream(bytes([255] * 2 + [0] * 2), " /Type /XObject /Subtype /Image /Width 1 /Height 4 /BitsPerComponent 8 /ColorSpace /DeviceGray")
    soft = p.stream(bytes(BLUE), f" /Type /XObject /Subtype /Image /Width 1 /Height 1 /BitsPerComponent 8 /ColorSpace /DeviceRGB /SMask {sm} 0 R")
    fax = p.stream(b"\0" * 8, " /Type /XObject /Subtype /Image /Width 8 /Height 8 /BitsPerComponent 1 /ColorSpace /DeviceGray /Filter /CCITTFaxDecode", pack=None)
    content = (b"q 40 0 0 40 10 70 cm /Rgb Do Q\nq 40 0 0 40 60 70 cm /Gray Do Q\nq 40 0 0 40 110 70 cm /Idx Do Q\n"
               b"q 1 0 0 rg 40 0 0 40 160 70 cm /Mask Do Q\nq 40 0 0 40 10 10 cm /Jpg Do Q\nq 40 0 0 40 60 10 cm /Soft Do Q\n"
               b"q 0 40 -40 0 150 10 cm /Rgb Do Q\nq 40 0 0 40 160 10 cm /Fax Do Q\n"
               b"q 20 0 0 20 215 80 cm BI /W 2 /H 2 /BPC 8 /CS /RGB ID \xff\x00\x00\x00\xff\x00\x00\x00\xff\xff\xff\x00 EI Q\n")
    c = p.stream(content)
    res = f"<< /XObject << /Rgb {rgb} 0 R /Gray {gray} 0 R /Idx {idx} 0 R /Mask {mask} 0 R /Jpg {jpg} 0 R /Soft {soft} 0 R /Fax {fax} 0 R >> >>"
    return p, p.pages([(c, res, "")], box="[0 0 250 120]")


def rect(colour):
    return ("%g %g %g rg 0 0 200 120 re f 0 g 20 20 60 40 re f" % tuple(v / 255 for v in colour)).encode()


def modern():
    p = Pdf()
    a, b, c = p.stream(rect(RED)), p.stream(rect(GREEN)), p.stream(rect(BLUE))
    return p, p.pages([(a, "<< >>", ""), (b, "<< >>", "/Rotate 90"), (c, "<< >>", "/CropBox [0 0 100 120]")])


def filters():
    p = Pdf()
    a = p.stream(base64.a85encode(zlib.compress(rect(RED)), adobe=True)[2:], " /Filter [/ASCII85Decode /FlateDecode]", pack=None)
    b = p.stream(rect(GREEN).hex().encode() + b">", " /Filter /ASCIIHexDecode", pack=None)
    c = p.stream(runlength(rect(BLUE)), " /Filter /RunLengthDecode", pack=None)
    d = p.stream(lzw(rect(YELLOW) + b" " * 600), " /Filter /LZWDecode", pack=None)
    # Contents in two parts, the second with a wrong length.
    e1 = p.stream(b"1 0 0 rg 0 0 200", pack=None)
    e2 = p.add(b"<< /Length 3 >>\nstream\n 120 re f 0 g 20 20 60 40 re f\nendstream", "s")
    arr = p.add(f"[{e1} 0 R {e2} 0 R]")
    return p, p.pages([(n, "<< >>", "") for n in (a, b, c, d, arr)])


def update():
    """A file, and appended to it a newer page content and table."""
    p = Pdf()
    c = p.stream(rect(RED), pack=None)
    root = p.pages([(c, "<< >>", "")])
    old = p.classic(root)
    first = old.rindex(b"startxref")
    prev = int(old[first + 9:].split()[0])
    body = b"<< /Length %d >>\nstream\n" % len(rect(GREEN)) + rect(GREEN) + b"\nendstream"
    out = bytearray(old)
    off = len(out)
    out += f"{c} 0 obj\n".encode() + body + b"\nendobj\n"
    xref = len(out)
    out += f"xref\n{c} 1\n{off:010d} 00000 n \ntrailer\n<< /Size {len(p.objs) + 1} /Root {root} 0 R /Prev {prev} >>\nstartxref\n{xref}\n%%EOF\n".encode()
    return bytes(out)


out = sys.argv[1]
for name, make in (("shapes", shapes), ("text", text), ("images", images)):
    p, root = make()
    open(f"{out}/{name}.pdf", "wb").write(p.classic(root))
p, root = modern()
open(f"{out}/modern.pdf", "wb").write(p.modern(root))
p, root = filters()
open(f"{out}/filters.pdf", "wb").write(p.classic(root))
p, root = shapes()
open(f"{out}/wrong-table.pdf", "wb").write(p.classic(root, wrong=7))
open(f"{out}/update.pdf", "wb").write(update())
