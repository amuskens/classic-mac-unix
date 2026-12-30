#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Check that network latency brackets, rather than biases, clock comparisons."""
import importlib.util
import io
import os
from pathlib import Path
from types import SimpleNamespace
import unittest
from unittest.mock import patch

spec = importlib.util.spec_from_file_location("host_clock", Path(__file__).with_name("host-clock.py"))
clock = importlib.util.module_from_spec(spec)
spec.loader.exec_module(clock)


class Brackets(unittest.TestCase):
    def measure(self, elapsed, rc=0, lines=None, interrupt=False):
        self.stopped = False
        waits = 0
        def terminate():
            self.stopped = True
        def wait(timeout):
            nonlocal waits
            waits += 1
            if interrupt and waits == 1:
                raise KeyboardInterrupt()
            return rc
        process = SimpleNamespace(stdin=io.BytesIO(), stdout=io.BytesIO(),
                                  returncode=rc, wait=wait, terminate=terminate)
        with patch.object(clock.subprocess, "Popen", return_value=process), \
             patch.object(clock, "read_line", side_effect=lines or ["1000 0", f"{1000 + elapsed} 0"]), \
             patch.object(clock.time, "monotonic", side_effect=[10, 10.2, 130.2, 130.4]), \
             patch.object(clock.time, "sleep"):
            return clock.measure("ctl", "quadra", 120)

    def test_latency_interval_contains_matching_clock(self):
        result = self.measure(120.2)
        self.assertAlmostEqual(result["client_elapsed_min"], 120)
        self.assertAlmostEqual(result["client_elapsed_max"], 120.4)
        self.assertTrue(result["consistent_with_wall_clock"])
        self.assertLess(result["ratio_min"], 1)
        self.assertGreater(result["ratio_max"], 1)

    def test_slow_target_clock_does_not_pass(self):
        self.assertFalse(self.measure(110)["consistent_with_wall_clock"])

    def test_bad_ssh_exit_cannot_report_success(self):
        with self.assertRaisesRegex(RuntimeError, "status 255"):
            self.measure(120.2, rc=255)

    def test_malformed_uptime_stops_child(self):
        with self.assertRaisesRegex(RuntimeError, "malformed"):
            self.measure(120, lines=["not uptime"])
        self.assertTrue(self.stopped)

    def test_interruption_during_final_wait_stops_child(self):
        with self.assertRaises(KeyboardInterrupt):
            self.measure(120.2, interrupt=True)
        self.assertTrue(self.stopped)

    def test_eof_and_timeout_are_bounded(self):
        for eof in (True, False):
            read, write = os.pipe()
            try:
                if eof:
                    os.close(write)
                    write = None
                with os.fdopen(read, "rb", buffering=0) as stream:
                    with self.assertRaisesRegex(RuntimeError, "closed|timed out"):
                        clock.read_line(stream, timeout=.01)
            finally:
                if write is not None:
                    os.close(write)


if __name__ == "__main__":
    unittest.main()
