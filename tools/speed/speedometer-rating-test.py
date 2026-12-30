#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check that full-suite automation cannot measure the wrong UI state."""
import importlib.util
import json
from pathlib import Path
import sys
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("rating", Path(__file__).with_name("speedometer-rating.py"))
rating = importlib.util.module_from_spec(spec)
spec.loader.exec_module(rating)


class Harness(unittest.TestCase):
    def run_case(self, *, ticks=None, disk_match=True, complete=True, existing=False,
                 activity=1000, timeout=False):
        events = []
        snapshots = 0
        class Client:
            def __init__(self, socket):
                self.f = self.s = SimpleNamespace(close=lambda: None)
            def chord(self, key): events.append(("key", key))
            def pointer(self, *args): events.append(("pointer",))
            def shot(self, path): events.append(("shot", path.name))
        def snapshot(args, path, sync=False):
            nonlocal snapshots
            snapshots += 1
            events.append(("ssh", sync))
            if timeout and snapshots == 2:
                raise subprocess.TimeoutExpired(["ssh"], 45)
            # A large amount of setup CPU must not count as timed activity.
            utime = 0 if sync else 10000 if snapshots == 2 else 10000 + activity
            return dict(pid=333, starttime=100, utime=utime, stime=1)
        def crop(path, box):
            if not disk_match and path.name.endswith(".drive.png"):
                return b"wrong volume"
            return b"matching pixels"
        result = dict(complete_fields=complete, iterations=dict.fromkeys(("cpu", "graphics", "disk", "math"), "1"),
                      scores=dict(cpu="0.800", graphics="0.900", disk="2.000", math="12.000", overall="1.000"))
        with tempfile.TemporaryDirectory() as tmp:
            if existing:
                (Path(tmp) / "run-1.json").write_text('{"status":"preserved"}')
            args = ["rating", "sock", "ctl", tmp, "run", "--count", "1",
                    "--drive-reference", "drive-ref.png", "--result-reference", "result-ref.png"]
            with patch.object(sys, "argv", args), patch.object(rating, "crop", side_effect=crop), \
                 patch.object(rating, "snapshot", side_effect=snapshot), \
                 patch.object(rating.rfb, "RFB", Client), \
                 patch.object(rating.score, "ticks", return_value=ticks if ticks is not None else ["cpu", "graphics", "disk", "math"]), \
                 patch.object(rating.score, "full_rating", return_value=result), \
                 patch.object(rating.time, "sleep", side_effect=lambda n: events.append(("wait", n))), \
                 patch("builtins.print"):
                try:
                    rating.main()
                    error = None
                except RuntimeError as caught:
                    error = str(caught)
            record = json.loads((Path(tmp) / "run-1.json").read_text())
        return events, error, record

    def test_timed_interval_contains_no_ssh_or_screen_capture(self):
        events, error, record = self.run_case()
        self.assertIsNone(error)
        timed = events.index(("wait", 240))
        self.assertEqual(events[timed - 1], ("key", "return"))
        self.assertEqual(events[timed + 1], ("ssh", False))
        self.assertEqual(record["status"], "complete")

    def test_cpu_only_cannot_start(self):
        events, error, record = self.run_case(ticks=["cpu"])
        self.assertIn("four tests", error)
        self.assertNotIn(("wait", 240), events)
        self.assertEqual(record["status"], "incomplete")

    def test_wrong_drive_cannot_start(self):
        events, error, record = self.run_case(disk_match=False)
        self.assertIn("disk label", error)
        self.assertNotIn(("wait", 240), events)

    def test_incomplete_score_is_not_reported_complete(self):
        _, error, record = self.run_case(complete=False)
        self.assertIn("missing score", error)
        self.assertEqual(record["status"], "incomplete")

    def test_existing_run_is_not_overwritten(self):
        events, error, record = self.run_case(existing=True)
        self.assertIn("overwrite", error)
        self.assertEqual(record["status"], "preserved")
        self.assertEqual(events, [])

    def test_setup_cpu_does_not_make_an_old_result_valid(self):
        _, error, record = self.run_case(activity=0)
        self.assertIn("insufficient new", error)
        self.assertEqual(record["status"], "incomplete")
        self.assertIn("error", record)

    def test_snapshot_timeout_records_failure_without_starting_test(self):
        events, error, record = self.run_case(timeout=True)
        self.assertIn("timed out", error)
        self.assertEqual(record["error"], error)
        self.assertNotIn(("wait", 240), events)


if __name__ == "__main__":
    unittest.main()
