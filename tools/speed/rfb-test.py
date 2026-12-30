#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check real RFB frame decoding without a desktop or network."""
import importlib.util
import io
from pathlib import Path
import struct
import tempfile
import unittest

import rfb

spec = importlib.util.spec_from_file_location("score_read", Path(__file__).with_name("score-read.py"))
score = importlib.util.module_from_spec(spec)
spec.loader.exec_module(score)


class Sink:
    def sendall(self, data):
        pass


class Frame(unittest.TestCase):
    def decode(self, bpp, data):
        client = rfb.RFB.__new__(rfb.RFB)
        client.w, client.h, client.bpp = 3, 2, bpp
        client.s = Sink()
        # Two separate rectangles exercise stride and destination offsets.
        wire = b"\x00\x00\x00\x02"
        wire += struct.pack(">HHHHi", 0, 0, 3, 1, 0) + data[:len(data)//2]
        wire += struct.pack(">HHHHi", 0, 1, 3, 1, 0) + data[len(data)//2:]
        client.f = io.BytesIO(wire)
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "frame.png"
            client.shot(path)
            return score.load(path)

    def test_rgb332_and_bgrx_match_primary_colours(self):
        rgb = [(0, 0, 0), (255, 255, 255), (255, 0, 0),
               (0, 255, 0), (0, 0, 255), (255, 255, 0)]
        packed8 = bytes([0, 255, 224, 28, 3, 252])
        packed32 = b"".join(bytes((b, g, r, 0)) for r, g, b in rgb)
        expected = (3, 2, [b"".join(bytes(p) for p in rgb[:3]),
                            b"".join(bytes(p) for p in rgb[3:])])
        self.assertEqual(self.decode(8, packed8), expected)
        self.assertEqual(self.decode(32, packed32), expected)


if __name__ == "__main__":
    unittest.main()
