#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise complete result reading and rejection of missing subtests."""
import importlib.util
from pathlib import Path
import struct
import tempfile
import unittest
import zlib

spec = importlib.util.spec_from_file_location("score_read", Path(__file__).with_name("score-read.py"))
score = importlib.util.module_from_spec(spec)
spec.loader.exec_module(score)


def frame(path, scores, iterations):
    glyphs = {char: bits.split("/") for bits, char in score.table().items()}
    rows = [bytearray(b"\xff" * (640 * 3)) for _ in range(480)]
    for fields, values in ((score.FIELDS, scores), (score.ITERATIONS, iterations)):
        for name, value in values.items():
            x, y, _, _ = fields[name]
            for char in value:
                bits = glyphs[char]
                for yy, line in enumerate(bits):
                    for xx, c in enumerate(line):
                        if c == "#":
                            rows[y + yy][(x + xx) * 3:(x + xx) * 3 + 3] = b"\x00" * 3
                x += len(bits[0]) + 2
    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" +
                     chunk(b"IHDR", struct.pack(">IIBBBBB", 640, 480, 8, 2, 0, 0, 0)) +
                     chunk(b"IDAT", zlib.compress(b"".join(b"\x00" + row for row in rows))) +
                     chunk(b"IEND", b""))


class Scores(unittest.TestCase):
    def result(self, **changes):
        values = dict(cpu="0.803", graphics="0.901", disk="1.300", math="12.341", overall="0.950")
        values.update(changes)
        iterations = dict.fromkeys(score.ITERATIONS, "1")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "result.png"
            frame(path, values, iterations)
            return score.full_rating(path), values, iterations

    def test_every_field_is_read_separately(self):
        result, values, iterations = self.result()
        self.assertEqual(result["scores"], values)
        self.assertEqual(result["iterations"], iterations)
        self.assertTrue(result["complete_fields"])

    def test_zero_disk_invalidates_old_overall(self):
        result, _, _ = self.result(disk="0.000")
        self.assertFalse(result["complete_fields"])
        self.assertEqual(result["scores"]["overall"], "0.950")

    def test_missing_math_is_not_complete(self):
        result, _, _ = self.result(math="")
        self.assertFalse(result["complete_fields"])


if __name__ == "__main__":
    unittest.main()
