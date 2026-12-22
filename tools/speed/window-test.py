#!/usr/bin/env python3
"""Host test for snow-bench's step window of a CPU test
(cpu_step_window in tools/speed/snow-bench.py) on synthetic Mac code
share timelines shaped like the stored runs: no Snow, no guest.

  python3 tools/speed/window-test.py
"""
import importlib.util
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("snowbench", HERE / "snow-bench.py")
sb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(sb)

FAILS = 0


def check(cond, what):
    global FAILS
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        FAILS += 1


IDLE = [0.05, 0.06, 0.05, 0.07, 0.05, 0.06, 0.05, 0.06, 0.05, 0.06, 0.05, 0.06, 0.05, 0.06]

# Minimised CPU test on the 030 (out/snow-bench/o2-*): steps 0-2 are the
# dialog close and desk's minimise animation, the test is busy in steps
# 3-8, then a long idle tail. The two stored patterns differ only in
# step 1's share (and step 3's, which the animation can still reach).
START3 = [0.058, 0.085, 0.031, 0.429, 0.534, 0.516, 0.533, 0.534, 0.53, 0.247, 0.158] + IDLE  # o2-main
START1 = [0.06, 0.112, 0.046, 0.509, 0.534, 0.538, 0.53, 0.542, 0.515, 0.17, 0.157] + IDLE    # o2-pr92
EDGE = [0.06, 0.06, 0.04, 0.47, 0.55, 0.53, 0.55, 0.52, 0.51, 0.23, 0.16] + IDLE              # o2-irq-off


def old_rule(tl):
    """The rule before this test was written, for contrast."""
    import statistics
    ref = statistics.median(tl[4:15]) if len(tl) > 15 else 0
    first = next((i for i, v in enumerate(tl) if ref and v >= 0.5 * ref), 0)
    end = next((i for i in range(max(15, first), len(tl) - 1)
                if ref and tl[i] < 0.5 * ref and tl[i + 1] < 0.5 * ref), None)
    return first, end


check(old_rule(START3) == (3, 15) and old_rule(START1) == (1, 15),
      "the old rule starts the two patterns at steps 3 and 1 and ends both at 15")
for name, tl in (("start-at-3 pattern", START3), ("start-at-1 pattern", START1),
                 ("step 3 near 0.85 of the busy share", EDGE)):
    check(sb.cpu_step_window(tl) == (4, 9), f"{name}: window is steps 4-8, {sb.cpu_step_window(tl)}")

# Jitter in the animation steps and in the falling step must not move the
# window: step 1 anywhere up to just below half the busy share, step 9
# anywhere below half.
moved = []
for s1 in (0.03, 0.08, 0.12, 0.2, 0.26):
    for s9 in (0.05, 0.15, 0.25):
        tl = list(START1)
        tl[1], tl[9] = s1, s9
        if sb.cpu_step_window(tl) != (4, 9):
            moved.append((s1, s9, sb.cpu_step_window(tl)))
check(not moved, f"jitter in steps 1 and 9 leaves the window at 4-8 {moved}")

# Short busy run: busy in steps 3-5 only, idle to the end. The end must
# not wait for step 15.
SHORT = [0.06, 0.09, 0.03, 0.5, 0.55, 0.54, 0.1] + IDLE
check(sb.cpu_step_window(SHORT) == (4, 6), f"short busy run: steps 4-5, {sb.cpu_step_window(SHORT)}")

# Long idle tail (100 s minimised wait): the end is the first drop.
LONG = START3 + IDLE * 4
check(sb.cpu_step_window(LONG) == (4, 9), f"long idle tail: steps 4-8, {sb.cpu_step_window(LONG)}")

# A one-step dip inside the busy run is not an end.
DIP = list(START3)
DIP[6] = 0.2
check(sb.cpu_step_window(DIP) == (4, 9), f"one-step dip is not an end, {sb.cpu_step_window(DIP)}")

# Visible test on the 030: 12 steps, the screen shows the result at 11.
VIS = [0.076, 0.11, 0.468, 0.512, 0.523, 0.541, 0.525, 0.528, 0.172, 0.064, 0.147, 0.049]
check(sb.cpu_step_window(VIS) == (3, 8), f"visible 030 test: steps 3-7, {sb.cpu_step_window(VIS)}")

# Slow test (a busy share of ~0.1 starting at step 6, out/snow-bench/hq
# era): starts after the rise, ends at the drop past step 15.
SLOW = [0.01, 0.02, 0.0, 0.04, 0.02, 0.03] + [0.1, 0.1, 0.09, 0.11, 0.12, 0.09] * 6 + [0.02, 0.01, 0.03]
f, e = sb.cpu_step_window(SLOW)
check((f, e) == (7, 42), f"slow test: steps 7-41, {(f, e)}")

# Slow, noisy tests (out/snow-bench/host-quiet, scores 0.014-0.023): the
# share dips below half for several steps in the middle of the test, or
# comes in bursts. The window must run to the last busy steps, not stop at
# the first dip (the first-drop rule gave steps 7-11 of a test that runs to
# step 45). A lone busy step in the idle tail does not extend it.
DIPS = [0.01, 0.02, 0.02, 0.03, 0.01, 0.02, 0.06, 0.11, 0.10, 0.09, 0.10, 0.05, 0.05, 0.05, 0.06, 0.05,
        0.05, 0.04, 0.08, 0.07, 0.09, 0.10, 0.09, 0.10, 0.10, 0.09, 0.10, 0.08, 0.11, 0.10, 0.09, 0.12,
        0.09, 0.08, 0.10, 0.08, 0.07, 0.09, 0.09, 0.09, 0.10, 0.08, 0.10, 0.09, 0.09, 0.06, 0.01, 0.02,
        0.01, 0.01, 0.01, 0.01, 0.01]  # sshwatch-b60, visible
check(sb.cpu_step_window(DIPS) == (7, 46), f"slow test with a long dip: steps 7-45, {sb.cpu_step_window(DIPS)}")
BURSTS = [0.01, 0.01, 0.01, 0.01, 0.03, 0.02, 0.01, 0.0, 0.0, 0.0, 0.02, 0.06, 0.16, 0.16, 0.17, 0.12,
          0.0, 0.0, 0.0, 0.0, 0.0, 0.11, 0.15, 0.18, 0.17, 0.15, 0.04, 0.0, 0.0, 0.0, 0.0, 0.01, 0.15,
          0.18, 0.15, 0.16, 0.14, 0.0, 0.0, 0.0, 0.0, 0.01, 0.05, 0.17, 0.17, 0.17, 0.16, 0.13, 0.0,
          0.0, 0.0, 0.0]  # sshwatch, minimised: the test runs in bursts
check(sb.cpu_step_window(BURSTS) == (13, 48), f"test in bursts: steps 13-47, {sb.cpu_step_window(BURSTS)}")
TAIL = START3[:11] + [0.05, 0.06, 0.3, 0.05, 0.06] + IDLE  # one busy step in the idle tail
check(sb.cpu_step_window(TAIL) == (4, 9), f"a lone busy step in the tail: steps 4-8, {sb.cpu_step_window(TAIL)}")

# The two visible starts seen in comb-xlt (old rule: step 2 or 3).
XLT2 = [0.04, 0.06, 0.21, 0.34, 0.34, 0.31, 0.33, 0.33, 0.30, 0.33, 0.35, 0.32, 0.13, 0.05, 0.05, 0.13, 0.04]
XLT3 = [0.03, 0.06, 0.07, 0.31, 0.33, 0.34, 0.31, 0.33, 0.35, 0.33, 0.34, 0.34, 0.28, 0.04, 0.06, 0.14, 0.03]
check(old_rule(XLT2)[0] == 2 and old_rule(XLT3)[0] == 3, "the old rule starts comb-xlt runs at 2 and 3")
check(sb.cpu_step_window(XLT2) == (3, 12) and sb.cpu_step_window(XLT3) == (4, 13),
      f"comb-xlt: one step after each rise, {sb.cpu_step_window(XLT2)} {sb.cpu_step_window(XLT3)}")

# Nothing busy, or an empty profile: the whole run.
check(sb.cpu_step_window([0.0, 0.01, 0.0]) == (0, None), "no busy step: from step 0, no end")
check(sb.cpu_step_window([]) == (0, None), "empty timeline")

print("window-test:", "FAILED" if FAILS else "passed")
sys.exit(1 if FAILS else 0)
