#!/usr/bin/env python3
"""Drive the Copland desktop over desk's RFB socket, one action per call.

Connect through a local Unix socket that an SSH master forwards to
/run/desk/screen (docs/remote-access.md), so each call costs the Mac no
new SSH login:

    ssh -fN -M -S CTL -L SOCK:/run/desk/screen quadra

Actions, run in order:

    shot FILE.png            capture the screen (true colour)
    move X Y                 move the pointer
    click X Y                press and release button 1
    dclick X Y               double-click
    drag X1 Y1 X2 Y2         drag with button 1
    key SPEC                 a key or chord: return, esc, tab, space,
                             cmd-r, cmd-m, shift-cmd-q, left, a ...
    type TEXT                type ASCII text
    wait SECONDS             sleep between actions

Example:  rfb.py SOCK click 320 200 wait 1 key cmd-r wait 2 shot r.png

Asking for a frame makes desk copy the screen, so take no shot while a
timed test runs. RFB_BPP=8 requests RGB332 colour, using one quarter of
the default transfer size while preserving black/white score glyphs.
The pointer is left where the last action put it.
"""
import os
import socket
import struct
import sys
import time
import zlib

KEYS = {
    "return": 0xff0d, "enter": 0xff8d, "esc": 0xff1b, "tab": 0xff09,
    "space": 0x20, "backspace": 0xff08, "delete": 0xffff,
    "left": 0xff51, "up": 0xff52, "right": 0xff53, "down": 0xff54,
    "cmd": 0xffeb, "shift": 0xffe1, "ctrl": 0xffe3, "opt": 0xffe9,
}


class RFB:
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.settimeout(60)
        self.s.connect(path)
        self.f = self.s.makefile("rb")
        assert self.read(12).startswith(b"RFB 003.")
        self.s.sendall(b"RFB 003.008\n")
        n = self.read(1)[0]
        types = self.read(n)
        assert 1 in types, "desk asked for authentication"
        self.s.sendall(b"\x01")
        assert self.read(4) == bytes(4), "security handshake failed"
        self.s.sendall(b"\x01")  # shared
        self.w, self.h, _bits, size = struct.unpack(">HHB15xI", self.read(24))
        self.read(size)
        # RGB332 cuts a screen transfer by four on the real Mac's slow
        # network. Black/white glyphs remain exact; colour is quantised.
        self.bpp = int(os.environ.get("RFB_BPP", "32"))
        if self.bpp not in (8, 32):
            raise ValueError("RFB_BPP must be 8 or 32")
        fmt = (8, 8, 0, 1, 7, 7, 3, 5, 2, 0) if self.bpp == 8 else (
            32, 24, 0, 1, 255, 255, 255, 16, 8, 0)
        self.s.sendall(struct.pack(">B3xBBBBHHHBBB3x", 0, *fmt))
        self.x = self.y = 0

    def read(self, n):
        data = self.f.read(n)
        if len(data) != n:
            raise EOFError(f"received {len(data)} of {n} bytes")
        return data

    def shot(self, path):
        w, h = self.w, self.h
        self.s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))
        size = self.bpp // 8
        buf = bytearray(w * h * size)
        while True:
            msg = self.read(1)[0]
            if msg == 0:
                break
            if msg == 2:      # bell
                continue
            if msg == 3:      # cut text
                self.read(3)
                self.read(struct.unpack(">I", self.read(4))[0])
                continue
            raise ValueError(f"unexpected server message {msg}")
        self.read(1)
        for _ in range(struct.unpack(">H", self.read(2))[0]):
            x, y, rw, rh, enc = struct.unpack(">HHHHi", self.read(12))
            assert enc == 0, f"encoding {enc}"
            data = self.read(rw * rh * size)
            for r in range(rh):
                o = ((y + r) * w + x) * size
                buf[o:o + rw * size] = data[r * rw * size:(r + 1) * rw * size]
        rows = bytearray()
        for r in range(h):
            row = buf[r * w * size:(r + 1) * w * size]
            line = bytearray(w * 3)
            if self.bpp == 8:
                for x, pixel in enumerate(row):
                    line[x * 3:x * 3 + 3] = bytes((
                        (pixel >> 5) * 255 // 7,
                        ((pixel >> 2) & 7) * 255 // 7,
                        (pixel & 3) * 255 // 3))
            else:
                line[0::3] = row[2::4]
                line[1::3] = row[1::4]
                line[2::3] = row[0::4]
            rows += b"\x00" + line
        def chunk(t, d):
            c = t + d
            return struct.pack(">I", len(d)) + c + struct.pack(">I", zlib.crc32(c))
        png = (b"\x89PNG\r\n\x1a\n"
               + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
               + chunk(b"IDAT", zlib.compress(bytes(rows), 6))
               + chunk(b"IEND", b""))
        with open(path, "wb") as out:
            out.write(png)

    def pointer(self, buttons, x, y):
        self.x, self.y = x, y
        self.s.sendall(struct.pack(">BBHH", 5, buttons, x, y))

    def click(self, x, y, n=1):
        self.pointer(0, x, y)
        time.sleep(0.15)
        for _ in range(n):
            self.pointer(1, x, y)
            time.sleep(0.12)
            self.pointer(0, x, y)
            time.sleep(0.12)

    def drag(self, x1, y1, x2, y2):
        self.pointer(0, x1, y1)
        time.sleep(0.15)
        self.pointer(1, x1, y1)
        time.sleep(0.3)
        steps = 12
        for i in range(1, steps + 1):
            self.pointer(1, x1 + (x2 - x1) * i // steps, y1 + (y2 - y1) * i // steps)
            time.sleep(0.05)
        time.sleep(0.3)
        self.pointer(0, x2, y2)

    def keysym(self, sym, down):
        self.s.sendall(struct.pack(">BB2xI", 4, 1 if down else 0, sym))

    def chord(self, spec):
        parts = spec.split("-") if len(spec) > 1 else [spec]
        syms = []
        for p in parts:
            if p.lower() in KEYS:
                syms.append(KEYS[p.lower()])
            elif len(p) == 1:
                syms.append(ord(p))
            else:
                raise ValueError(f"unknown key {p!r}")
        for s in syms:
            self.keysym(s, True)
            time.sleep(0.05)
        time.sleep(0.08)
        for s in reversed(syms):
            self.keysym(s, False)
            time.sleep(0.05)

    def type(self, text):
        for ch in text:
            self.keysym(ord(ch), True)
            self.keysym(ord(ch), False)
            time.sleep(0.06)


def main(argv):
    if len(argv) < 2:
        sys.exit(__doc__)
    r = RFB(argv[0])
    a = argv[1:]
    i = 0
    num = lambda k: int(a[i + k])
    while i < len(a):
        op = a[i]
        if op == "shot":
            r.shot(a[i + 1]); i += 2
        elif op == "move":
            r.pointer(0, num(1), num(2)); i += 3
        elif op == "click":
            r.click(num(1), num(2)); i += 3
        elif op == "dclick":
            r.click(num(1), num(2), 2); i += 3
        elif op == "drag":
            r.drag(num(1), num(2), num(3), num(4)); i += 5
        elif op == "key":
            r.chord(a[i + 1]); i += 2
        elif op == "type":
            r.type(a[i + 1]); i += 2
        elif op == "wait":
            time.sleep(float(a[i + 1])); i += 2
        else:
            sys.exit(f"rfb.py: unknown action {op}")
    time.sleep(0.2)


if __name__ == "__main__":
    main(sys.argv[1:])
