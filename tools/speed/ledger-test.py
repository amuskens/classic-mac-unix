#!/usr/bin/env python3
"""Host tests for snow-bench's scored window and the cycle ledger
(tools/speed/snow-bench.py, tools/speed/ledger.py) on a small synthetic
run: no Snow, no guest.

  python3 tools/speed/ledger-test.py
"""
import importlib.util
import io
import json
import random
import struct
import sys
import tempfile
import contextlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
spec = importlib.util.spec_from_file_location("ledger", HERE / "ledger.py")
L = importlib.util.module_from_spec(spec)
spec.loader.exec_module(L)
sb = L.sb
HZ = sb.CPU_HZ

FAILS = 0


def check(cond, what):
    global FAILS
    print(("ok   " if cond else "FAIL ") + what)
    if not cond:
        FAILS += 1


# Kernel layout of the fixture
TEXT = 0x1000
MACTRAP = 0x6300
SYSCALL = 0x6770
TIMEKEEP = 0x7000
SCHED = 0x7100
EMULOP_AT = 0x6618        # where the opcode test sits in mactrap


def fake_vmlinux(path):
    """A 32-bit big-endian ELF with one executable section that holds
    mactrap's emulator-trap test at EMULOP_AT."""
    text = bytearray(0x8000 - TEXT)
    code = sb.EMULOP_CODE + bytes.fromhex("660000820ea94000")
    text[EMULOP_AT - TEXT:EMULOP_AT - TEXT + len(code)] = code
    shstr = b"\0.text\0.shstrtab\0"
    off_text = 52
    off_str = off_text + len(text)
    shoff = off_str + len(shstr)
    eh = b"\x7fELF" + bytes([1, 2, 1]) + bytes(9)
    eh += struct.pack(">HHIIIIIHHHHHH", 2, 4, 1, TEXT, 0, shoff, 0, 52, 0, 0, 40, 3, 2)
    sh = bytes(40)
    sh += struct.pack(">IIIIIIIIII", 1, 1, 6, TEXT, off_text, len(text), 0, 0, 4, 0)
    sh += struct.pack(">IIIIIIIIII", 7, 3, 0, 0, off_str, len(shstr), 0, 0, 1, 0)
    Path(path).write_bytes(eh + bytes(text) + shstr + sh)


def make_run(root, exact=True, seed=1):
    """out/snow-bench/fix/run-1/min1 with a profile whose test runs from
    6.0 s to 18.0 s after the key press: 55% Mac code in one hot page then,
    10% Mac code in scattered pages before and after."""
    rnd = random.Random(seed)
    work = root / "fix"
    d = work / "run-1"
    f = d / "min1"
    f.mkdir(parents=True)
    (work / "System.map").write_text(
        f"{TEXT:08x} T _stext\n{MACTRAP:08x} T mactrap\n{SYSCALL:08x} T system_call\n"
        f"{TIMEKEEP:08x} T __timekeeping_advance\n{SCHED:08x} T __schedule\n00007200 T memset\n"
        "00007300 T some_driver\n00380000 D init_task\n")
    fake_vmlinux(work / "vmlinux")
    t0 = 1_000_000_000
    a, b = t0 + 6 * HZ, t0 + 18 * HZ
    tasks = {"a7d900": "macbox", "a67900": "desk", "383440": "idle (swapper)"}
    (f / "tasks.json").write_text(json.dumps(tasks))
    lines = ["# snowdrive profile 1", "# model SE30 macii 1 cpu_hz 15667200 start 0 stop 0 samples 0"]
    c = t0
    while c < t0 + 40 * HZ:
        c += rnd.randint(10000, 30000)
        r = rnd.random()
        task, sr = "00A7D900", "0000"
        if a <= c < b:
            if r < 0.55:
                pc = 0x339000 + rnd.randrange(0, 1024, 2)                 # Speedometer's hot page
            elif r < 0.65:
                pc, sr = TIMEKEEP + 4, "2000"
            elif r < 0.70:
                pc, sr = SCHED + 4, "2000"
            elif r < 0.72:
                pc = 0x80001000                                            # macbox host code
            elif r < 0.73:
                pc, task = 0x80002000, "00A67900"                          # desk
            else:
                pc, sr = 0x7304, "2000"                                    # other kernel
        else:
            if r < 0.10:
                pc = 0x10000 + rnd.randrange(0, 0x100000, 2)               # event loop, dialogs
            elif r < 0.11:
                pc = 0x339000 + rnd.randrange(0, 1024, 2)
            elif r < 0.40:
                pc, sr, task = 0x6000, "2000", "00383440"                  # idle
            else:
                pc, sr = 0x7304, "2000"
        lines.append(f"S {c} {pc & 0x7fffffff:08X} {sr} 0 0 L:{pc:08X}:00B8E000:00A8CC00:{task}")
    (f / "profile.txt").write_text("\n".join(lines) + "\n")
    # count files of 2 s steps; _Microseconds ($7127) at 6.01 s and 17.99 s
    # (exact runs), the Mac's 60 Hz interrupt trap all along
    step = 2 * HZ
    for i in range(1, 21):
        s0, s1 = t0 + (i - 1) * step, t0 + i * step
        rows = [f"# cycles {s0} {s1}", f"H {SYSCALL:X} 50 193 A7D900 0"]
        irq = f"H {EMULOP_AT:X} 120 7129 4A0010 A7D900"
        mic = None
        if exact and s0 <= a + HZ // 100 < s1:
            mic = (a + HZ // 100, s1 - 1000)
        elif exact and s0 <= b - HZ // 100 < s1:
            mic = (s0 + 1000, b - HZ // 100)
        elif exact and a < s0 and s1 < b:
            mic = (s0 + 1000, s1 - 1000)
        if exact:
            irq += f" {s0 + 500} {s1 - 500}"
            rows.append(irq)
            if mic:
                rows.append(f"H {EMULOP_AT:X} 40 7127 4A1F20 A7D900 {mic[0]} {mic[1]}")
        else:
            rows.append(irq)
        (f / f"count-{i:03d}.txt").write_text("\n".join(rows) + "\n")
    res = {"variant": "fix", "run": "run-1", "options": {"chunk_ms": 2000},
           "tests": [{"test": "min1", "window": "minimised", "start_cycles": t0, "cpu": 0.154,
                      "measured": {"from_step": 3, "to_step": 15}}]}
    (d / "result.json").write_text(json.dumps(res))
    return work, d, f, t0, a, b


def main():
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        # 1. the emulator-trap watch address from vmlinux
        work, d, f, t0, a, b = make_run(root / "exact")
        smap = sb.SymMap(work / "System.map")
        check(sb.emulop_watch_addr(smap, work / "vmlinux") == EMULOP_AT, "emulator-trap test found in mactrap")
        check(sb.emulop_watch_addr(smap, None) is None, "no vmlinux: no watch")
        watch = sb.watch_file(smap, root / "watch.txt", work / "vmlinux", True)
        text = (root / "watch.txt").read_text()
        check(f"{EMULOP_AT:X} d3,d0,task" in text, "watch file asks for d3,d0,task at the opcode test")
        check(EMULOP_AT not in sb.watch_file(smap, None, work / "vmlinux", False),
              "an old snowdrive gets no d3 watch")
        check(sb.watch_file(smap, None)[SYSCALL][1] == "syscall", "watch_file without a path only returns the map")

        # 2. count files, old and v2
        rows = sb.read_count_times(f / "count-004.txt")
        check(any(r[0] == EMULOP_AT and r[2][0] == 0x7127 and r[3] is not None for r in rows),
              "v2 count lines carry first and last cycles")
        check(all(len(r) == 3 for r in sb.read_counts(f / "count-004.txt")), "read_counts still gives 3 fields")

        # 3. the exact window
        w = sb.microseconds_window(f, watch)
        check(w is not None and w["start_cycles"] == a + HZ // 100 and w["end_cycles"] == b - HZ // 100,
              "exact window: first to last _Microseconds call")
        tasks = sb.Tasks("/nonexistent", smap, f / "tasks.json")
        samples = sb.read_profile(f / "profile.txt", t0, t0 + 10 ** 13)
        sw = sb.scored_window(f, watch, samples, tasks, t0 + 6 * 2 * HZ // 2, t0 + 30 * HZ)
        check(sw["method"].startswith("_Microseconds"), "scored_window prefers the exact window")
        check(abs(sw["proxy_start_cycles"] - a) < HZ // 20 and abs(sw["proxy_end_cycles"] - b) < HZ // 20,
              "the proxy agrees with the exact window to 50 ms")

        # 4. the proxy alone (an old run), with a long step window
        work2, d2, f2, t02, a2, b2 = make_run(root / "proxy", exact=False, seed=2)
        smap2 = sb.SymMap(work2 / "System.map")
        watch2 = sb.watch_file(smap2, None, work2 / "vmlinux", True)
        check(sb.microseconds_window(f2, watch2) is None, "no v2 counts: no exact window")
        tasks2 = sb.Tasks("/nonexistent", smap2, f2 / "tasks.json")
        s2 = sb.read_profile(f2 / "profile.txt", t02, t02 + 10 ** 13)
        hw = sb.hot_code_window(s2, tasks2, t02, t02 + 40 * HZ)
        check(hw is not None and hw["hot_pages"] == ["$339000"], "hot page found")
        check(hw and abs(hw["start_cycles"] - a2) < HZ // 20 and abs(hw["end_cycles"] - b2) < HZ // 20,
              "hot-code window within 50 ms of the test's edges, step window 40 s")

        # 5. the ledger
        led = L.variant_ledger("fix", root / "exact")
        check(len(led["passes"]) == 1, "one pass")
        p = led["passes"][0]
        check(abs(sum(p["mcycles"].values()) - p["cycles"] / 1e6) < 1e-6, "lines add up to the window")
        sh = p["share"]
        check(abs(sh.get("Mac code (RAM)", 0) - 0.55) < 0.02, "Mac code share 55%")
        check(abs(sh.get("kernel: timekeeping, clock, timers", 0) - 0.10) < 0.015, "timekeeping 10%")
        check(abs(sh.get("kernel: scheduler", 0) - 0.05) < 0.01, "scheduler 5%")
        check(abs(sh.get("macbox host (C/C++)", 0) - 0.02) < 0.007, "macbox host code 2%")
        check(abs(sh.get("desk, deskfinder (user)", 0) - 0.01) < 0.005, "desk 1%")
        check(sh.get("idle", 0) == 0, "no idle inside the window")
        s = L.summarise(led["passes"], 0.281)["minimised"]
        nat = (b - a - 2 * (HZ // 100)) * 0.154 / 0.281 / 1e6
        check(abs(s["native_mcycles"] - nat) < 1e-6, "native pass = window x score / native score")
        check(abs(s["mac_code_vs_native"] - s["mcycles"]["Mac code (RAM)"] / nat) < 0.01,
              "Mac code against native")
        pv = L.plan_view(s)
        check(abs(sum(v[1] for v in pv.values()) - 100) < 1e-6, "plan lines cover every sample")
        led2 = L.variant_ledger("fix", root / "proxy", window="steps")
        check(led2["passes"][0]["window"]["method"] == "step window", "--window steps uses the step window")

        # 6. the printed report and a diff
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            L.main(["fix", "fix", "--out", str(root / "exact"), "--plan"])
        out = buf.getvalue()
        check("| Mac code (the work) |" in out and "fix -> fix" in out and "+0.00" in out, "report and diff print")
    print("ledger-test:", "FAILED" if FAILS else "passed")
    return 1 if FAILS else 0


if __name__ == "__main__":
    sys.exit(main())
