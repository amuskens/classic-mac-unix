"""Synthetic MacBench result fixtures, no software or score downloads required."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

import macbench4 as mb


def result(model, cpu, fpu):
    return (f"MacBench Version:\tMacBench® 4.0\rModel:  \tMacintosh {model}\r"
            f"Processor:\t{cpu}\tscore\rFloating Point:\t{fpu}\tscore\r")


class Results(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.directory = Path(tmp.name)
        for name, cpu, fpu in [("Quadra 900", 20, 10), ("Quadra 630", 30, 8)]:
            (self.directory / name).write_bytes(result(name, cpu, fpu).encode("mac_roman"))

    def test_compare(self):
        sample = self.directory / "run"
        sample.write_text(result("guest", 16, 10), encoding="utf-8-sig")
        proc = subprocess.run([sys.executable, mb.__file__, "--references", self.directory,
                               sample, "--scores", "14", "6"], check=True, capture_output=True, text=True)
        text = " ".join(proc.stdout.split())
        self.assertIn("Processor 15 14 16 75.0% of 20 50.0% of 30", text)
        self.assertIn("Floating Point 8 6 10 80.0% of 10 100.0% of 8", text)

    def test_reject(self):
        with self.assertRaises(ValueError):
            mb.read_result(self.directory / "Quadra 630", "Quadra 900")
        sample = self.directory / "run"
        raw = result("guest", 12, 4)
        for bad in [raw.replace("4.0", "3.0"), raw + "Processor:\t10\tscore\r",
                    raw.replace("12", "Test not run"), raw.replace("score", "seconds"),
                    raw.replace("12", "NaN"), raw.replace("12", "0")]:
            with self.subTest(bad=bad), self.assertRaises(ValueError):
                sample.write_text(bad)
                mb.read_result(sample)

    def test_release_2(self):
        for model in mb.MODELS_2:
            row = result(model, 1.25, 0.75).replace("MacBench® 4.0", "MacBench™ v2.0")
            (self.directory / model).write_bytes(row.encode("mac_roman"))
        with self.assertRaises(ValueError):
            mb.read_result(self.directory / "LC")
        with self.assertRaises(ValueError):
            mb.read_result(self.directory / "Quadra 630", release="2.0")
        proc = subprocess.run([sys.executable, mb.__file__, "--release", "2.0",
                               "--references", self.directory, self.directory / "LC"],
                              check=True, capture_output=True, text=True)
        self.assertIn("Quadra 610", proc.stdout)
        self.assertEqual(proc.stdout.count("100.0% of 1.25"), len(mb.MODELS_2))


if __name__ == "__main__":
    unittest.main()
