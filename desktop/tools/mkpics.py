#!/usr/bin/env python3
"""Make the pictures that src/test_pic.c decodes (desktop/tests/pics).

Needs Pillow. Run it again only to add a case: the files are committed so
that `make -C desktop test` needs nothing but a C compiler.

  python3 desktop/tools/mkpics.py desktop/tests/pics

flat.*    a few flat colours: every lossless format must give them back
smooth.*  gradients, for JPEG (compared with a tolerance) and deep pixels
"""
import struct, sys
from pathlib import Path
from PIL import Image, ImageDraw

out = Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
W, H = 52, 37

def flat():
    im = Image.new("RGB", (W, H), (255, 255, 255))
    d = ImageDraw.Draw(im)
    cols = [(255, 0, 0), (0, 255, 0), (0, 0, 255), (255, 255, 0), (0, 0, 0), (136, 136, 136), (255, 102, 0), (51, 102, 153)]
    for i, c in enumerate(cols):
        d.rectangle([i * 6 + 2, 3 + i * 2, i * 6 + 9, 30], fill=c)
    d.line([0, H - 1, W - 1, 0], fill=(0, 0, 0))
    d.ellipse([30, 18, 50, 35], outline=(204, 0, 204))
    return im

def smooth():
    im = Image.new("RGB", (W, H))
    px = im.load()
    for y in range(H):
        for x in range(W):
            px[x, y] = (x * 255 // (W - 1), y * 255 // (H - 1), (x + y) * 255 // (W + H - 2))
    return im

def packbits(row):
    o, i = bytearray(), 0
    while i < len(row):
        j = i
        while j + 1 < len(row) and row[j + 1] == row[i] and j - i < 127: j += 1
        if j > i:
            o += bytes([257 - (j - i + 1), row[i]]); i = j + 1
        else:
            j = i
            while j < len(row) and j - i < 128 and not (j + 1 < len(row) and row[j] == row[j + 1]): j += 1
            o += bytes([j - i - 1]) + bytes(row[i:j]); i = j
    return bytes(o)

def pict(im, kind):
    """A version 2 picture file with one pixel map: kind 8 (indexed,
    PackBitsRect) or 32 (DirectBitsRect, packed by component), or a
    version 1 picture with a one-bit BitsRect (kind 1)."""
    w, h = im.size
    rect = struct.pack(">4h", 0, 0, h, w)
    if kind == 1:
        bits = im.convert("1")
        rb = (w + 15) // 16 * 2
        body = b"\x11\x01\x90" + struct.pack(">H", rb) + rect + rect + rect + struct.pack(">H", 0)
        px = bits.load()
        for y in range(h):
            row = bytearray(rb)
            for x in range(w):
                if not px[x, y]: row[x >> 3] |= 0x80 >> (x & 7)
            p = packbits(row) if rb >= 8 else bytes(row)   # rows of 8 bytes and more are packed
            body += (bytes([len(p)]) if rb >= 8 else b"") + p
        body += b"\xff"
        return bytes(512) + struct.pack(">H", 0) + rect + body
    head = struct.pack(">HH", 0x0011, 0x02ff) + struct.pack(">HhH", 0x0c00, -1, 0) + bytes(20)
    def pixmap(rowbytes, packtype, pixelsize, cmpcount, cmpsize):
        return (struct.pack(">H", rowbytes | 0x8000) + rect + struct.pack(">HHIII", 0, packtype, 0, 0x480000, 0x480000) +
                struct.pack(">HHHH", 16 if pixelsize > 8 else 0, pixelsize, cmpcount, cmpsize) + bytes(12))
    body = b""
    if kind == 8:
        q = im.convert("P", palette=Image.ADAPTIVE, colors=256)
        pal = (q.getpalette() + [0] * 768)[:768]
        body += struct.pack(">H", 0x0098) + pixmap(w, 0, 8, 1, 8)
        body += struct.pack(">IHH", 0, 0, 255)
        for i in range(256):
            r, g, b = pal[3 * i:3 * i + 3]
            body += struct.pack(">HHHH", i, r * 257, g * 257, b * 257)
        body += rect + rect + struct.pack(">H", 0)
        data = q.tobytes()
        for y in range(h):
            p = packbits(data[y * w:(y + 1) * w])
            body += bytes([len(p)]) + p
    else:
        body += struct.pack(">H", 0x009a) + struct.pack(">I", 0xff) + pixmap(w * 4, 4, 32, 3, 8)
        body += rect + rect + struct.pack(">H", 0)
        r, g, b = [c.tobytes() for c in im.split()]
        for y in range(h):
            p = packbits(r[y * w:(y + 1) * w] + g[y * w:(y + 1) * w] + b[y * w:(y + 1) * w])
            body += bytes([len(p)]) + p
    if len(body) & 1: body += b"\0"
    body += struct.pack(">H", 0x00ff)
    return bytes(512) + struct.pack(">H", 0) + rect + head + body

def macpaint(im):
    canvas = Image.new("1", (576, 720), 1)
    canvas.paste(im.convert("1"), (0, 0))
    px = canvas.load()
    o = bytearray(512)
    for y in range(720):
        row = bytearray(72)
        for x in range(576):
            if not px[x, y]: row[x >> 3] |= 0x80 >> (x & 7)
        o += packbits(row)
    return bytes(o)

f, s = flat(), smooth()
f.save(out / "flat.ppm"); s.save(out / "smooth.ppm")
f.convert("L").save(out / "flat-gray.pgm"); s.convert("L").save(out / "smooth-gray.pgm")
f.convert("1").convert("L").save(out / "flat-mono.pgm")
# PNG
f.save(out / "flat.rgb.png"); f.convert("P", palette=Image.ADAPTIVE).save(out / "flat.pal.png")
def adam7(im):
    """Pillow cannot write an interlaced PNG."""
    import zlib
    px, raw = im.tobytes(), b""
    for xs, ys, dx, dy in [(0, 0, 8, 8), (4, 0, 8, 8), (0, 4, 4, 8), (2, 0, 4, 4), (0, 2, 2, 4), (1, 0, 2, 2), (0, 1, 1, 2)]:
        for y in range(ys, H, dy):
            row = b"".join(px[(y * W + x) * 3:(y * W + x) * 3 + 3] for x in range(xs, W, dx))
            if row: raw += b"\0" + row
    def chunk(t, d): return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", W, H, 8, 2, 0, 0, 1)) +
            chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))
(out / "flat.adam7.png").write_bytes(adam7(f))
s.save(out / "smooth.rgb.png")
s.convert("L").save(out / "smooth-gray.g8.png")
f.convert("1").save(out / "flat-mono.g1.png")
rgba = s.convert("RGBA"); rgba.putalpha(255); rgba.save(out / "smooth.rgba.png")
Image.frombytes("I;16", (W, H), b"".join(struct.pack("<H", v * 257) for v in s.convert("L").tobytes())).save(out / "smooth-gray.g16.png")
# JPEG
s.save(out / "smooth.444.jpg", quality=92, subsampling=0)
s.save(out / "smooth.420.jpg", quality=92, subsampling=2)
s.save(out / "smooth.422.jpg", quality=92, subsampling=1)
s.save(out / "smooth.prog.jpg", quality=92, progressive=True)
s.save(out / "smooth.rst.jpg", quality=92, restart_marker_blocks=2)
s.convert("L").save(out / "smooth-gray.gray.jpg", quality=92)
s.convert("L").save(out / "smooth-gray.grayprog.jpg", quality=92, progressive=True)
s.convert("CMYK").save(out / "smooth.cmyk.jpg", quality=95)
# GIF
f.save(out / "flat.gif"); f.save(out / "flat.lace.gif", interlace=True)
# BMP
f.save(out / "flat.24.bmp"); f.convert("P", palette=Image.ADAPTIVE).save(out / "flat.8.bmp")
f.convert("1").save(out / "flat-mono.1.bmp")
# PNM
f.convert("1").save(out / "flat-mono.pbm")
# TIFF
s.save(out / "smooth.none.tif"); s.save(out / "smooth.lzw.tif", compression="tiff_lzw")
s.save(out / "smooth.lzwpred.tif", compression="tiff_lzw", tiffinfo={317: 2})
s.save(out / "smooth.deflate.tif", compression="tiff_adobe_deflate")
f.save(out / "flat.packbits.tif", compression="packbits")
f.convert("P", palette=Image.ADAPTIVE).save(out / "flat.pal.tif")
f.convert("1").save(out / "flat-mono.1.tif")
s.convert("L").save(out / "smooth-gray.lzw.tif", compression="tiff_lzw")
# PICT and MacPaint
(out / "flat.8.pict").write_bytes(pict(f, 8)); (out / "smooth.32.pict").write_bytes(pict(s, 32))
(out / "flat-mono.1.pict").write_bytes(pict(f, 1)); (out / "flat-mono.pntg").write_bytes(macpaint(f))
