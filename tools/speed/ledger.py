#!/usr/bin/env python3
"""Cycle ledger of Speedometer's scored window in snow-bench runs: where
the cycles of one CPU-test pass go, by category, for one variant or the
change from one variant to another, and against native. See
docs/snow-bench.md ("Cycle ledger").

  tools/speed/ledger.py VARIANT [OTHER] [--plan] [--tests] [--json]
  tools/speed/ledger.py comb/run-10,run-11 tk-base --native-score 0.281

VARIANT is a folder under out/snow-bench (SNOW_BENCH_OUT), optionally
with /run-K[,run-L...] to take only those runs. Every test of every run
with a profile counts as one pass.

The scored window of each test is the one snow-bench.py cuts: exact (the
first to the last _Microseconds emulator trap, from a pccount v2 run) or,
for older runs, the hot-code proxy (the profile's Speedometer code). The
ledger only reads the runs' raw files; it writes nothing beside them.

Native: Speedometer's score is inversely proportional to the time of a
pass, so a native pass takes WINDOW x SCORE / NATIVE_SCORE cycles of the
same model. --native-score gives that score (default 0.281: native System
7.5.3 in Snow's SE/30, out/se30cmp/REPORT.md); --native VARIANT takes the
mean CPU score of a native run in snow-bench's format.
"""
import argparse
import collections
import importlib.util
import json
import os
import statistics
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
_spec = importlib.util.spec_from_file_location("snow_bench", HERE / "snow-bench.py")
sb = importlib.util.module_from_spec(_spec)
_spec.loader.exec_module(sb)

NATIVE_SE30_SNOW = 0.281

# Ledger lines, in the order they are printed: user regions, then the
# kernel by snow-bench's categories (first match wins), then the rest.
USER_LINES = ["Mac code (RAM)", "Mac ROM", "macbox PVSR, other user", "macbox host (C/C++)"]
KERNEL_LINES = ["kernel: " + n for n, _ in sb.KCATS] + ["kernel: other kernel"]
REST_LINES = ["desk, deskfinder (user)", "other threads (user)", "idle"]
LINES = USER_LINES + KERNEL_LINES + REST_LINES

# The lines of docs PLAN section 2.1 (out/native-95/PLAN.md), from the
# ledger's lines.
PLAN = [
    ("Mac code (the work)", ["Mac code (RAM)", "Mac ROM", "macbox PVSR, other user"]),
    ("Timekeeping, clock, timers", ["kernel: timekeeping, clock, timers"]),
    ("Interrupts, softirq", ["kernel: interrupts (VIA, ADB, SCSI, SCC), softirq"]),
    ("Scheduler", ["kernel: scheduler"]),
    ("Exception entry/exit, signals", ["kernel: exception entry/exit, signals"]),
    ("memset / memcpy / copy_*_user", ["kernel: memcpy/memset/copy to user"]),
    ("Other kernel (syscalls, poll, mm, libgcc, rest)",
     ["kernel: syscall entry + seccomp", "kernel: poll/select/futex/pipes/sockets/fs",
      "kernel: memory management, page faults", "kernel: libgcc 64-bit helpers", "kernel: other kernel"]),
    ("mactrap (Mac trap fast path)", ["kernel: mac trap fast path"]),
    ("macbox host code (C/C++)", ["macbox host (C/C++)"]),
    ("desk, deskfinder (user)", ["desk, deskfinder (user)"]),
    ("other threads (user)", ["other threads (user)"]),
    ("idle", ["idle"]),
]


def classify(x, smap, tasks):
    """The ledger line of one profile sample (snow-bench read_profile)."""
    cyc, pc, sr, crp, t = x
    comm = tasks.comm(t)
    if sr & 0x2000:
        if comm == "idle (swapper)":
            return "idle"
        return "kernel: " + sb.kcat(smap.lookup(pc))
    if comm.startswith("macbox"):
        if pc < 0x00400000:
            return "Mac code (RAM)"
        if pc < 0x00500000:
            return "Mac ROM"
        if pc >= 0x80000000:
            return "macbox host (C/C++)"
        return "macbox PVSR, other user"
    if comm.startswith("desk"):
        return "desk, deskfinder (user)"
    return "other threads (user)"


def test_ledger(work, rundir, res, chunk_ms=2000, window="auto"):
    """One test's pass: its scored window and cycles by line, or None
    without a profile. RES is the test's entry in result.json."""
    folder = rundir / res["test"]
    prof = folder / "profile.txt"
    if not prof.exists() or "start_cycles" not in res:
        return None
    smap = sb.SymMap(work / "System.map")
    tasks = sb.Tasks(str(prof) + ".ram", smap, folder / "tasks.json")
    t0 = res["start_cycles"]
    samples = sb.read_profile(prof, t0, t0 + 10 ** 13)
    if not samples:
        return None
    step = chunk_ms * sb.CPU_HZ // 1000
    m = res.get("measured") or {}
    ta = t0 + m.get("from_step", 0) * step
    tb = t0 + m.get("to_step", 0) * step if m.get("to_step") else samples[-1][0]
    sw = None
    if window != "steps":
        watch = sb.watch_file(smap, None, work / "vmlinux", True)
        sw = sb.scored_window(folder, watch, samples, tasks, ta, tb)
    if sw is None:
        sw = {"method": "step window", "start_cycles": ta, "end_cycles": tb,
              "seconds": round((tb - ta) / sb.CPU_HZ, 3)}
    a, b = sw["start_cycles"], sw["end_cycles"]
    cut = [x for x in samples if a <= x[0] <= b]
    if not cut:
        return None
    lines = collections.Counter(classify(x, smap, tasks) for x in cut)
    cycles = b - a
    return {"variant": work.name, "run": rundir.name, "test": res["test"],
            "state": res.get("window", "?"), "cpu": res.get("cpu"),
            "window": sw, "cycles": cycles, "samples": len(cut),
            "share": {k: v / len(cut) for k, v in lines.items()},
            "mcycles": {k: v / len(cut) * cycles / 1e6 for k, v in lines.items()}}


def parse_spec(spec, out):
    """VARIANT[/run-K[,run-L]] -> (work folder, [run folders])."""
    name, _, runs = spec.partition("/")
    work = out / name
    if not work.is_dir():
        sys.exit(f"no {work}")
    if runs:
        dirs = [work / r for r in runs.split(",")]
    else:
        dirs = sorted((p for p in work.glob("run-*") if p.name[4:].isdigit()), key=lambda p: int(p.name[4:]))
    return work, [d for d in dirs if (d / "result.json").exists()]


def variant_ledger(spec, out, window="auto", only=None):
    work, dirs = parse_spec(spec, out)
    passes = []
    for d in dirs:
        r = json.loads((d / "result.json").read_text())
        chunk = (r.get("options") or {}).get("chunk_ms") or 2000
        for t in r.get("tests", []):
            if only and t["test"] not in only:
                continue
            p = test_ledger(work, d, t, chunk, window)
            if p:
                passes.append(p)
    return {"spec": spec, "passes": passes}


def summarise(passes, native_score=None):
    """Mean pass per window state: cycles and shares by line, score."""
    out = {}
    for state in ("visible", "minimised"):
        ps = [p for p in passes if p["state"] == state]
        if not ps:
            continue
        mean = lambda vals: statistics.mean(vals) if vals else None
        s = {"passes": len(ps),
             "methods": dict(collections.Counter(p["window"]["method"] for p in ps)),
             "cpu": mean([p["cpu"] for p in ps if p["cpu"] is not None]),
             "seconds": mean([p["cycles"] / sb.CPU_HZ for p in ps]),
             "mcycles_total": mean([p["cycles"] / 1e6 for p in ps]),
             "mcycles": {k: mean([p["mcycles"].get(k, 0.0) for p in ps]) for k in LINES},
             "pct": {k: 100 * mean([p["share"].get(k, 0.0) for p in ps]) for k in LINES}}
        mac = s["pct"]["Mac code (RAM)"] + s["pct"]["Mac ROM"] + s["pct"]["macbox PVSR, other user"]
        s["mac_pct"] = mac
        if s["cpu"]:
            s["score_per_mac_share"] = s["cpu"] / (mac / 100) if mac else None
            if native_score:
                # A native pass, in cycles of the same model, from the scores.
                nat = mean([p["cycles"] * p["cpu"] / native_score / 1e6 for p in ps if p["cpu"]])
                s["native_score"] = native_score
                s["native_mcycles"] = nat
                s["pct_of_native"] = 100 * s["cpu"] / native_score
                mac_mc = sum(s["mcycles"][k] for k in ("Mac code (RAM)", "Mac ROM", "macbox PVSR, other user"))
                s["mac_code_vs_native"] = mac_mc / nat if nat else None
                s["overhead_mcycles"] = s["mcycles_total"] - nat
        out[state] = s
    return out


def plan_view(s):
    return {name: (sum(s["mcycles"][k] for k in keys), sum(s["pct"][k] for k in keys)) for name, keys in PLAN}


def fmt(v, nd=1):
    return "" if v is None else f"{v:.{nd}f}"


def print_one(title, summ, plan=False):
    states = [w for w in ("visible", "minimised") if w in summ]
    print(f"### {title}\n")
    hdr = "| Line | " + " | ".join(f"{w} Mcycles/pass | {w} %" for w in states) + " |"
    print(hdr)
    print("|---|" + "---:|---:|" * len(states))
    rows = [(name, {w: plan_view(summ[w])[name] for w in states}) for name, _ in PLAN] if plan else \
        [(k, {w: (summ[w]["mcycles"][k], summ[w]["pct"][k]) for w in states}) for k in LINES]
    for name, v in rows:
        if all(v[w][0] < 0.005 for w in states):
            continue
        print(f"| {name} | " + " | ".join(f"{v[w][0]:.2f} | {v[w][1]:.1f}" for w in states) + " |")
    print("| **pass (scored window)** | " + " | ".join(f"**{summ[w]['mcycles_total']:.1f}** | 100" for w in states) + " |")
    print()
    for w in states:
        s = summ[w]
        line = (f"- {w}: {s['passes']} passes ({', '.join(f'{k} x{n}' for k, n in s['methods'].items())}), "
                f"window {s['seconds']:.2f} s, CPU {fmt(s['cpu'], 4)}, Mac code {s['mac_pct']:.1f}%")
        if s.get("score_per_mac_share"):
            line += f", score / Mac share {s['score_per_mac_share']:.3f}"
        if s.get("native_mcycles"):
            line += (f"; native pass {s['native_mcycles']:.1f} Mcycles (score {s['native_score']}): "
                     f"{s['pct_of_native']:.1f}% of native, Mac code {s['mac_code_vs_native']:.3f} x native, "
                     f"overhead {s['overhead_mcycles']:.1f} Mcycles")
        print(line)
    print()


def print_diff(t1, s1, t2, s2, plan=False):
    print(f"### {t1} -> {t2}\n")
    for w in ("visible", "minimised"):
        if w not in s1 or w not in s2:
            continue
        a, b = s1[w], s2[w]
        print(f"{w}: CPU {fmt(a['cpu'], 4)} -> {fmt(b['cpu'], 4)}, window {a['seconds']:.2f} -> {b['seconds']:.2f} s, "
              f"pass {a['mcycles_total']:.1f} -> {b['mcycles_total']:.1f} Mcycles\n")
        print(f"| Line | {t1} Mcycles | {t2} Mcycles | change | {t1} % | {t2} % | change, points |")
        print("|---|---:|---:|---:|---:|---:|---:|")
        if plan:
            va, vb = plan_view(a), plan_view(b)
            names = [n for n, _ in PLAN]
        else:
            va = {k: (a["mcycles"][k], a["pct"][k]) for k in LINES}
            vb = {k: (b["mcycles"][k], b["pct"][k]) for k in LINES}
            names = LINES
        for n in names:
            if va[n][0] < 0.005 and vb[n][0] < 0.005:
                continue
            print(f"| {n} | {va[n][0]:.2f} | {vb[n][0]:.2f} | {vb[n][0] - va[n][0]:+.2f} | "
                  f"{va[n][1]:.1f} | {vb[n][1]:.1f} | {vb[n][1] - va[n][1]:+.1f} |")
        print()


def print_tests(passes):
    print("| variant | run | test | method | window s | CPU | Mac code % | Mac code Mcycles | samples |")
    print("|---|---|---|---|---:|---:|---:|---:|---:|")
    for p in passes:
        mac = 100 * sum(p["share"].get(k, 0) for k in ("Mac code (RAM)", "Mac ROM", "macbox PVSR, other user"))
        print(f"| {p['variant']} | {p['run']} | {p['test']} | {p['window']['method']} | "
              f"{p['cycles'] / sb.CPU_HZ:.2f} | {fmt(p['cpu'], 3)} | {mac:.1f} | "
              f"{mac / 100 * p['cycles'] / 1e6:.1f} | {p['samples']} |")
    print()


def native_score_of(spec, out):
    work, dirs = parse_spec(spec, out)
    cpu = [t["cpu"] for d in dirs for t in json.loads((d / "result.json").read_text()).get("tests", [])
           if t.get("cpu")]
    if not cpu:
        sys.exit(f"{spec}: no CPU scores")
    return statistics.mean(cpu)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("variant")
    ap.add_argument("other", nargs="?")
    ap.add_argument("--out", default=str(sb.OUT), help="snow-bench results (default %(default)s)")
    ap.add_argument("--window", choices=("auto", "steps"), default="auto",
                    help="auto: exact or hot-code scored window; steps: snow-bench's step window")
    ap.add_argument("--only", help="only these tests (e.g. min1,vis1)")
    ap.add_argument("--native-score", type=float, default=NATIVE_SE30_SNOW)
    ap.add_argument("--native", help="native run (snow-bench format) whose mean CPU score is native")
    ap.add_argument("--plan", action="store_true", help="the lines of PLAN.md section 2.1")
    ap.add_argument("--tests", action="store_true", help="also list every pass")
    ap.add_argument("--json", action="store_true")
    a = ap.parse_args(argv)
    out = Path(a.out)
    only = set(a.only.split(",")) if a.only else None
    nat = native_score_of(a.native, out) if a.native else a.native_score
    res = []
    for spec in filter(None, (a.variant, a.other)):
        v = variant_ledger(spec, out, a.window, only)
        v["summary"] = summarise(v["passes"], nat)
        res.append(v)
    if a.json:
        json.dump([{"spec": v["spec"], "summary": v["summary"],
                    "passes": [{k: p[k] for k in ("run", "test", "state", "cpu", "window", "cycles", "samples", "mcycles")}
                               for p in v["passes"]]} for v in res], sys.stdout, indent=1)
        print()
        return res
    for v in res:
        if not v["passes"]:
            print(f"{v['spec']}: no passes with a profile")
            continue
        if a.tests:
            print_tests(v["passes"])
        print_one(v["spec"], v["summary"], a.plan)
    if len(res) == 2 and res[0]["passes"] and res[1]["passes"]:
        print_diff(res[0]["spec"], res[0]["summary"], res[1]["spec"], res[1]["summary"], a.plan)
    return res


if __name__ == "__main__":
    main()
