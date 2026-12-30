#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Exercise the benchmark driver with recorded SSH/RFB actions, no real Mac."""
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

HERE = Path(__file__).resolve().parent


class Harness(unittest.TestCase):
    def run_case(self, *, hz=60, samples=250, score="0.780", stats=True,
                 utime=450, mode="visible", sync_fail=False, **settings):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            shutil.copy(HERE / "speedometer-cpu.sh", root)
            (root / "bin").mkdir()
            # A script shared by the fake ssh, sleep, RFB and score reader.
            stub = '''#!/usr/bin/env python3
import json, os, sys
from pathlib import Path
r = Path(os.environ["FIXTURE"])
name = Path(sys.argv[0]).name
with (r / "events").open("a") as f:
    f.write(json.dumps([name, sys.argv[1:]]) + "\\n")
if name == "ssh":
    if sys.argv[-1] == "sync":
        sys.exit(int(os.environ["SYNC_FAIL"]))
    if "@@ END" in sys.argv[-1]:
        print("@@ END")
        sys.exit(0)
    n = len(list(r.glob("snap.*")))
    (r / ("snap.%d" % n)).touch()
    print((r / ("fixture.%d" % n)).read_text(), end="")
elif name == "score-read.py":
    print("shot", os.environ["SCORE"])
'''
            for name in ("bin/ssh", "bin/sleep", "rfb.py", "score-read.py"):
                path = root / name
                path.write_text(stub)
                path.chmod(0o755)
            for n in (0, 1):
                # /proc/PID/stat: utime is field 14. Thread stat prefixes
                # from the fast snapshot must not be mistaken for it.
                proc = "42 (macbox) S " + "0 " * 10 + str(100 + n * utime)
                lines = [f"{100 + n * 50}.00 0.00", "cpu 0 0 0 0",
                         f"24: {1000 + n * 50 * hz} timer"]
                if stats:
                    lines.append(f"/proc/42/status:MacBoxSamples: user {100 + n * samples} mactrap 0")
                lines += ["/proc/42/task/42/stat:" + proc,
                          "snap-fast 100.01 0.00", proc,
                          "snap-walk 101.00 0.00"]
                (root / f"fixture.{n}").write_text("\n".join(lines) + "\n")
            env = os.environ.copy()
            for key in ("HZ", "SNAP0", "SETTLE", "PRE", "TS", "USR", "WIFI", "WIFI_S"):
                env.pop(key, None)
            env.update(PATH=str(root / "bin") + os.pathsep + env["PATH"],
                       FIXTURE=tmp, SCORE=score, SYNC_FAIL=str(int(sync_fail)))
            env.update({k: str(v) for k, v in settings.items()})
            result = subprocess.run(["sh", str(root / "speedometer-cpu.sh"),
                                     "sock", "ctl", str(root / "out"), "T", mode],
                                    env=env, text=True, capture_output=True, timeout=15)
            events = [json.loads(s) for s in (root / "events").read_text().splitlines()] if (root / "events").exists() else []
            marks = root / "out" / f"T-1-{mode}.marks"
            return result, events, marks.read_text().splitlines() if marks.exists() else []

    def test_orders_and_settle(self):
        for order in ("early", "late"):
            for mode in ("visible", "minimised"):
                with self.subTest(order=order, mode=mode):
                    r, events, marks = self.run_case(SNAP0=order, mode=mode)
                    self.assertEqual(r.returncode, 0, r.stderr)
                    self.assertIn(f"hz=60 ok snap0={order}", r.stdout)
                    self.assertEqual(events[0], ["ssh", ["-S", "ctl", "quadra", "sync"]])
                    self.assertEqual(events[1], ["sleep", ["10"]])
                    snap = next(i for i, e in enumerate(events) if e[0] == "ssh" and e[1][-1] != "sync")
                    dialog = next(i for i, e in enumerate(events) if e[0] == "rfb.py" and "cmd-r" in e[1])
                    self.assertEqual(snap < dialog, order == "early")
                    ret = next(i for i, e in enumerate(events) if e[0] == "rfb.py" and "return" in e[1])
                    self.assertGreater(ret, max(snap, dialog))
                    self.assertEqual([m.split()[0] for m in marks], ["snap0", "return", "snap1"])
                    command = events[snap][1][-1]
                    self.assertLess(command.index("/proc/interrupts"), command.index("/proc/[0-9]*/stat"))

    def test_verdicts(self):
        cases = [({}, "mac_user=250 utime=450 hz=60 ok"),
                 ({"hz": 100, "samples": 450}, "hz=100 ok"),
                 ({"samples": 53}, "hz=60 INVALID"),
                 ({"samples": 1178, "score": ""}, "hz=60 LOST"),
                 ({"score": "0.7?0"}, "hz=60 INVALID"),
                 ({"samples": 53, "score": ""}, "hz=60 INVALID"),
                 ({"HZ": 100}, "hz=100 INVALID"),
                 ({"stats": False}, "mac_user=- utime=450 hz=60 ok"),
                 ({"stats": False, "utime": 20}, "hz=60 INVALID")]
        for args, verdict in cases:
            with self.subTest(args=args):
                r, _, _ = self.run_case(**args)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn(verdict, r.stdout)

    def test_pre_wait_stays_before_return(self):
        r, events, _ = self.run_case(PRE=25, SETTLE=0)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertEqual(events[1], ["sleep", ["0"]])
        pre = events.index(["sleep", ["25"]])
        self.assertIn("return", events[pre + 1][1])

    def test_sync_failure_aborts_before_input(self):
        r, events, marks = self.run_case(sync_fail=True)
        self.assertNotEqual(r.returncode, 0)
        self.assertEqual(len(events), 1)
        self.assertEqual(marks, [])

    def test_wifi_arms_after_dialog(self):
        for arm in ("stop", "watch"):
            with self.subTest(arm=arm):
                r, events, _ = self.run_case(WIFI=arm)
                self.assertEqual(r.returncode, 0, r.stderr)
                self.assertIn(f"snap0=late wifi={arm}", r.stdout)
                dialog = next(i for i, e in enumerate(events) if e[0] == "rfb.py" and "cmd-r" in e[1])
                armed = [i for i, e in enumerate(events) if e[0] == "ssh" and f"W='{arm}'" in " ".join(e[1])]
                self.assertEqual(len(armed), 1)
                self.assertGreater(armed[0], dialog)
                self.assertEqual(sum(e == ["ssh", ["-S", "ctl", "quadra", "sync"]] for e in events), 1)

    def test_invalid_options_do_not_touch_machine(self):
        for args in ({"SETTLE": "-1"}, {"SETTLE": "x"}, {"SNAP0": "typo"},
                     {"WIFI": "stop", "SNAP0": "early"},
                     {"WIFI": "watch", "mode": "minimised"},
                     {"WIFI": "stop", "WIFI_S": 0}):
            with self.subTest(args=args):
                r, events, _ = self.run_case(**args)
                self.assertNotEqual(r.returncode, 0)
                self.assertEqual(events, [])


if __name__ == "__main__":
    unittest.main()
