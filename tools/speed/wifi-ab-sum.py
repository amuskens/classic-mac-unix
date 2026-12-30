#!/usr/bin/env python3
"""Summarise a wifi-ab.sh series: per run, per arm, and the differences.

    python3 tools/speed/wifi-ab-sum.py OUTDIR

Reads OUTDIR/scores.txt (lines with wifi= or a bare run of the series),
OUTDIR/warmups.txt, each run's TAG-1-visible.0/.1 snapshots (ESP and timer
interrupts a second from the first snapshot to the second) and its .wifi
report (wifi-stop.sh). The arm is the letter before the launch number in
the tag (S stop, N watch, P PRE=25 watch, B bare).

Prints the S-N and P-N differences of the counted scores with a Welch 95%
interval, and per arm the counted score less the same launch's warm-up.
Runs with notes are left out of the arm statistics.
"""
import math, os, re, statistics, sys

TCRIT = {1: 12.71, 2: 4.30, 3: 3.18, 4: 2.78, 5: 2.57, 6: 2.45, 7: 2.36, 8: 2.31,
         9: 2.26, 10: 2.23, 12: 2.18, 15: 2.13, 20: 2.09, 30: 2.04}


# A CPU test takes the Mac thread about 4-5 s of processor (300 or more
# user samples at 100 Hz, plus its kernel time). Less than this in the
# job's window means the job saw something else compute and paused
# before Return arrived, which then waited for the resume.
MIN_MAC_CS = 250


def tcrit(df):
    best = 1.96
    for k in sorted(TCRIT):
        if df >= k:
            best = TCRIT[k]
    return best


def snapshot(path):
    """uptime, ESP count, timer count of a speedometer-cpu.sh snapshot."""
    try:
        lines = open(path).read().splitlines()
    except OSError:
        return None
    try:
        up = float(lines[0].split()[0])
    except (IndexError, ValueError):
        return None
    esp = tmr = None
    for l in lines:
        f = l.split()
        if len(f) >= 4 and f[0].rstrip(":").isdigit():
            if f[-1].startswith("ESP") or f[3].startswith("ESP"):
                esp = int(f[1])
            elif f[-1] == "timer":
                tmr = int(f[1])
    return up, esp, tmr


def report(path):
    try:
        t = open(path).read()
    except OSError:
        return {}
    r = {"complete": "@@ END" in t}
    m = re.search(r"computing at ([\d.]+) after (\d+) reads", t)
    if m:
        r["detect"] = float(m.group(1))
    m = re.search(r"start ([\d.]+),", t)
    if m:
        r["start"] = float(m.group(1))
    m = re.search(r"paused (\S.*?) at ([\d.]+), resumed at ([\d.]+)", t)
    if m:
        r["paused"] = m.group(1)
        r["pause_s"] = float(m.group(3)) - float(m.group(2))
    m = re.search(r"ESP (\d+) \(([\d.]+)/s\)", t)
    if m:
        r["esp_job"] = float(m.group(2))
    m = re.search(r"CPU time (\d+) -> (\d+) in the window", t)
    if m:
        r["mac_cs"] = int(m.group(2)) - int(m.group(1))
    r["bad"] = [l for l in t.splitlines() if re.match(r"@@ (NO-START|ABORT|INTERRUPTED|WATCHDOG|WARNING)", l)]
    return r


def welch(a, b):
    if len(a) < 2 or len(b) < 2:
        return None
    ma, mb = statistics.mean(a), statistics.mean(b)
    va, vb = statistics.variance(a), statistics.variance(b)
    se = math.sqrt(va / len(a) + vb / len(b))
    if se == 0:
        return ma - mb, 0.0
    df = (va / len(a) + vb / len(b)) ** 2 / ((va / len(a)) ** 2 / (len(a) - 1) + (vb / len(b)) ** 2 / (len(b) - 1))
    return ma - mb, tcrit(int(df)) * se


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    o = sys.argv[1]
    warm = {}
    for l in open(os.path.join(o, "warmups.txt")) if os.path.exists(os.path.join(o, "warmups.txt")) else []:
        f = l.split()
        if len(f) >= 4 and f[0] == "launch":
            try:
                warm[f[2]] = float(f[3])
            except ValueError:
                pass
    runs = []
    for l in open(os.path.join(o, "scores.txt")):
        f = l.split()
        if len(f) < 5:
            continue
        tag = f[1]
        m = re.match(r"^(.*?)([SNPB])(\d+)$", tag)
        if not m:
            continue
        cpu = f[4].split("=", 1)[1] if f[4].startswith("cpu=") else ""
        try:
            cpu = float(cpu)
        except ValueError:
            cpu = None
        base = os.path.join(o, f"{tag}-{f[2]}-{f[3]}")
        s0, s1 = snapshot(base + ".0"), snapshot(base + ".1")
        esp = tmr = None
        if s0 and s1 and s0[1] is not None and s1[1] is not None and s1[0] > s0[0]:
            esp = (s1[1] - s0[1]) / (s1[0] - s0[0])
            tmr = (s1[2] - s0[2]) / (s1[0] - s0[0]) if s0[2] is not None and s1[2] is not None else None
        runs.append(dict(tag=tag, arm=m.group(2), cpu=cpu, warm=warm.get(tag), esp=esp, tmr=tmr,
                         rep=report(base + ".wifi")))
    print(f"{'tag':8} {'arm':3} {'cpu':>6} {'warm':>6} {'c-w':>6} {'ESP/s':>6} {'tmr/s':>6} {'jobESP/s':>8} {'pause':>6} {'macCPU':>6}  notes")
    for r in runs:
        rep = r["rep"]
        cw = r["cpu"] - r["warm"] if r["cpu"] is not None and r["warm"] is not None else None
        fmt = lambda v, p=3: "-" if v is None else f"{v:.{p}f}"
        notes = []
        if r["arm"] != "B" and not rep.get("complete"):
            notes.append("no complete report")
        notes += rep.get("bad", [])
        if r["arm"] == "S" and "paused" not in rep:
            notes.append("paused nothing")
        if r["arm"] != "B" and rep.get("mac_cs") is not None and rep["mac_cs"] < MIN_MAC_CS:
            notes.append("little Mac CPU in the window: did the job fire before Return?")
        print(f"{r['tag']:8} {r['arm']:3} {fmt(r['cpu']):>6} {fmt(r['warm']):>6} {fmt(cw):>6} {fmt(r['esp'], 1):>6} "
              f"{fmt(r['tmr'], 1):>6} {fmt(rep.get('esp_job'), 1):>8} {fmt(rep.get('pause_s'), 1):>6} "
              f"{fmt(rep.get('mac_cs') / 100 if rep.get('mac_cs') is not None else None, 2):>6}  {'; '.join(notes)}")
    ok = lambda r: r["cpu"] is not None and (r["arm"] == "B" or (r["rep"].get("complete") and not r["rep"].get("bad")
                                                              and (r["arm"] != "S" or "paused" in r["rep"])
                                                              and r["rep"].get("mac_cs", 0) >= MIN_MAC_CS))
    arms = {}
    for r in runs:
        if ok(r):
            arms.setdefault(r["arm"], []).append(r)
    print()
    for a in "SNPB":
        rs = arms.get(a, [])
        if not rs:
            continue
        c = [r["cpu"] for r in rs]
        cw = [r["cpu"] - r["warm"] for r in rs if r["warm"] is not None]
        e = [r["esp"] for r in rs if r["esp"] is not None]
        sd = statistics.stdev(c) if len(c) > 1 else 0.0
        line = f"arm {a}: n={len(c)} mean {statistics.mean(c):.4f} median {statistics.median(c):.4f} sd {sd:.4f}"
        if cw:
            line += f"; counted-warmup mean {statistics.mean(cw):+.4f} (n={len(cw)})"
        if e:
            line += f"; ESP/s snapshot to snapshot {statistics.mean(e):.1f}"
        print(line)
    n = [r["cpu"] for r in arms.get("N", [])]
    ncw = [r["cpu"] - r["warm"] for r in arms.get("N", []) if r["warm"] is not None]
    for a, what in (("S", "Wi-Fi paused vs watch"), ("P", "PRE=25 vs watch"), ("B", "bare vs watch")):
        x = [r["cpu"] for r in arms.get(a, [])]
        w = welch(x, n)
        if w and n:
            d, h = w
            mn = statistics.mean(n)
            print(f"{a}-N ({what}): {d:+.4f} = {100 * d / mn:+.2f}% of N, 95% interval {100 * (d - h) / mn:+.2f}% to {100 * (d + h) / mn:+.2f}%")
        # The same difference on counted less the same launch's warm-up,
        # which takes out what moves a whole launch (the launch-to-launch
        # spread). The warm-up runs before the job starts, so it is the
        # same in every arm. Not for P: its point is that the counted run
        # may differ from its warm-up.
        if a == "P":
            continue
        xcw = [r["cpu"] - r["warm"] for r in arms.get(a, []) if r["warm"] is not None]
        w = welch(xcw, ncw)
        if w and n:
            d, h = w
            mn = statistics.mean(n)
            print(f"{a}-N on counted-warmup: {d:+.4f} = {100 * d / mn:+.2f}% of N, 95% interval {100 * (d - h) / mn:+.2f}% to {100 * (d + h) / mn:+.2f}%")
    # How many runs per arm the S-N interval needs, from the pooled spread
    # of S and N so far (normal approximation, t about 2.1 at those sizes).
    sn = [arms.get(a, []) for a in "SN"]
    if all(len(x) >= 2 for x in sn) and n:
        mn = statistics.mean(n)
        for key, label in (("cpu", "counted"), ("cw", "counted-warmup")):
            vals = [[r["cpu"] if key == "cpu" else (r["cpu"] - r["warm"] if r["warm"] is not None else None) for r in x] for x in sn]
            vals = [[v for v in x if v is not None] for x in vals]
            if not all(len(x) >= 2 for x in vals):
                continue
            df = sum(len(x) - 1 for x in vals)
            sp = math.sqrt(sum(statistics.variance(x) * (len(x) - 1) for x in vals) / df)
            need = lambda hw: math.ceil(2 * (2.1 * sp / (hw * mn)) ** 2)
            print(f"S,N pooled sd on {label}: {sp:.4f} ({100 * sp / mn:.2f}% of N); "
                  f"runs per arm for a 95% half-width of 1%: {need(0.01)}, of 0.7%: {need(0.007)}")


main()
