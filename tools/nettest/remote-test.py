"""Smoke-test a disposable Quadra desktop through a local SSH Unix forward."""
import argparse
import socket
import struct
import time
from pathlib import Path

parser = argparse.ArgumentParser()
parser.add_argument("socket", help="local Unix socket forwarded to /run/desk/screen")
parser.add_argument("output", type=Path)
parser.add_argument("--view-only", action="store_true")
args = parser.parse_args()
args.output.mkdir(parents=True, exist_ok=True)
s = socket.socket(socket.AF_UNIX)
s.settimeout(45)
s.connect(args.socket)
stream = s.makefile("rb")


def read(n):
    data = stream.read(n)
    if len(data) != n:
        raise EOFError(f"received {len(data)} of {n} bytes")
    return data


assert read(12) == b"RFB 003.008\n"
s.sendall(b"RFB 003.008\n")
assert read(2) == b"\x01\x01"
s.sendall(b"\x01")
assert read(4) == bytes(4)
s.sendall(b"\x01")
w, h, bits, size = struct.unpack(">HHB15xI", read(24))
assert bits == 8 and read(size) == b"Copland"
print("Connected", w, h, flush=True)


def frame(name, rgb=False):
    if rgb:
        s.sendall(struct.pack(">B3xBBBBHHHBBB3x", 0, 32, 24, 0, 1, 255, 255, 255, 16, 8, 0))
    s.sendall(struct.pack(">BBHHHH", 3, 0, 0, 0, w, h))
    assert struct.unpack(">HHHHHHI", read(16)) == (0, 1, 0, 0, w, h, 0)
    data = read(w*h*(4 if rgb else 1))
    if rgb:
        pixels = bytearray(w*h*3)
        for k in range(3):
            pixels[k::3] = data[2-k::4]
    else:
        lut = [bytes([(i >> 5)*255//7, (i >> 2 & 7)*255//7, (i & 3)*85]) for i in range(256)]
        pixels = b"".join(lut[i] for i in data)
    (args.output / (name+".ppm")).write_bytes(f"P6\n{w} {h}\n255\n".encode()+pixels)
    return pixels


def key(sym, down):
    s.sendall(struct.pack(">BB2xI", 4, down, sym))


def click(x, y, mask):
    for button in (0, mask, 0):
        s.sendall(struct.pack(">BBHH", 5, button, x, y))
        time.sleep(0.2)
    time.sleep(0.5)


before = frame("desktop")
click(100, 145, 4)
popup = frame("context")
region = slice(3*w*150, 3*w*260)
assert (popup[region] == before[region]) == args.view_only
key(0xff1b, 1)
key(0xff1b, 0)
time.sleep(0.4)
key(0xffeb, 1)
key(ord("i"), 1)
key(ord("i"), 0)
key(0xffeb, 0)
time.sleep(0.6)
info = frame("info")
region = slice(3*w*(h//2-40), 3*w*(h//2+40))
assert (info[region] == before[region]) == args.view_only
key(0xff1b, 1)
key(0xff1b, 0)
time.sleep(0.5)
assert len(set(frame("color", True))) > 3
print("PASS: RFB 8/32-bit frames and", "view-only" if args.view_only else "pointer and Command-I")
