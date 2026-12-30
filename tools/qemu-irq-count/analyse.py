#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read m68kcount dumps (PREFIX.dump) and print per-window differences.

  analyse.py PREFIX.dump series            one line per dump: the Mac thread's
                                           and the whole guest's instructions
  analyse.py PREFIX.dump window A B        everything between dumps labelled A and B

The Mac thread is the thread that ran the most user instructions below
lowpc (Mac RAM and ROM) between the two dumps.
"""
import collections, re, sys


def load(path):
    dumps, cur = [], None
    for line in open(path):
        w = line.split()
        if not w:
            continue
        if w[0] == "D":
            cur = {"label": w[1], "t": float(w[2]), "g": dict(zip(w[3::2], map(int, w[4::2]))),
                   "T": {}, "V": {}, "S": collections.Counter(), "R": {}}
        elif w[0] == "R":
            cur["R"] = {int(k, 16): int(v) for k, v in (x.split("=") for x in w[1:])}
        elif w[0] == "T":
            cur["T"][w[1]] = dict(zip(w[2::2], map(int, w[3::2])))
        elif w[0] == "V":
            cur["V"][w[1]] = {k: tuple(map(int, v.split("/"))) if "/" in v else int(v)
                              for k, v in (x.split("=") for x in w[2:])}
        elif w[0] == "S":
            cur["S"][(int(w[1]), int(w[2]), w[3])] = int(w[4])
        elif w[0] == "E":
            dumps.append(cur)
    return dumps


def sub(a, b):
    out = {}
    for k in set(a) | set(b):
        x, y = a.get(k, 0), b.get(k, 0)
        if isinstance(x, tuple) or isinstance(y, tuple):
            n = len(x if isinstance(x, tuple) else y)
            x = x if isinstance(x, tuple) else (0,) * n
            y = y if isinstance(y, tuple) else (0,) * n
            d = tuple(p - q for p, q in zip(x, y))
            if any(d):
                out[k] = d
        elif x - y:
            out[k] = x - y
    return out


def thr_delta(A, B):
    out = {}
    for t in set(B["T"]):
        d = sub(B["T"][t], A["T"].get(t, {}))
        v = sub(B["V"].get(t, {}), A["V"].get(t, {}))
        if d or v:
            out[t] = (d, v)
    return out


def mac_thread(td):
    return max(td, key=lambda t: td[t][0].get("ulow", 0)) if td else None


def series(dumps):
    print(f"{'label':>8} {'host_s':>7} {'mac_ulow':>11} {'mac_uhigh':>10} {'mac_s':>10} {'all_ins':>11} "
          f"{'mac_ent':>7} {'mac_irq':>7} {'stop':>6}")
    for A, B in zip(dumps, dumps[1:]):
        td = thr_delta(A, B)
        m = mac_thread(td)
        allins = sum(d.get("ulow", 0) + d.get("uhigh", 0) + d.get("s", 0) for d, v in td.values())
        stop = sum(v.get("S:stop", 0) for d, v in td.values())
        d, v = td.get(m, ({}, {}))
        ent = sum(n for k, n in v.items() if re.fullmatch(r"u\d+", k))
        irq = sum(n for k, n in v.items() if re.fullmatch(r"u(2[4-9]|3[01])", k))
        print(f"{B['label']:>8} {B['t'] - A['t']:7.2f} {d.get('ulow', 0):11d} {d.get('uhigh', 0):10d} "
              f"{d.get('s', 0):10d} {allins:11d} {ent:7d} {irq:7d} {stop:6d}")


VEC = {2: "access fault", 3: "address error", 4: "illegal", 8: "privilege", 9: "trace", 10: "A-line",
       11: "F-line", 24: "spurious", 25: "level 1", 26: "level 2", 27: "level 3", 28: "level 4",
       29: "level 5", 30: "level 6", 31: "level 7", 32: "trap #0 (syscall)", 48: "FP bsun", 49: "FP inexact",
       50: "FP div0", 51: "FP unfl", 52: "FP operr", 53: "FP ovfl", 54: "FP snan", 55: "FP unimp type"}


def window(dumps, a, b):
    A = next(x for x in dumps if x["label"] == a)
    B = next(x for x in dumps if x["label"] == b)
    td = thr_delta(A, B)
    m = mac_thread(td)
    g = sub(B["g"], A["g"])
    ins = g.pop("ins", 0)
    ticks = B["g"].get("macticks", 0) - A["g"].get("macticks", 0)
    tins = B["g"].get("ticksins", 0) - A["g"].get("ticksins", 0)
    g.pop("macticks", None); g.pop("ticksins", None)
    print(f"window {a} -> {b}: host {B['t'] - A['t']:.2f} s; guest instructions {ins}; discontinuities {g}")
    if ticks:
        print(f"Mac Ticks {ticks} over {tins} guest instructions ({tins / ticks:.0f} guest instructions per Mac tick)")
    print(f"Mac thread (kernel stack {m}):")
    d, v = td[m]
    for k in ("ulow", "uhigh", "s", "tbu", "tbs", "rteu", "redir"):
        print(f"  {k:6} {d.get(k, 0)}")
    print("  kernel entries from user mode by vector:")
    for k, n in sorted(((int(k[1:]), n) for k, n in v.items() if re.fullmatch(r"u\d+", k))):
        print(f"    {k:3} {VEC.get(k, ''):18} {n}")
    print("  exceptions/interrupts while in the kernel by vector:")
    for k, n in sorted(((int(k[1:]), n) for k, n in v.items() if re.fullmatch(r"s\d+", k))):
        print(f"    {k:3} {VEC.get(k, ''):18} {n}")
    print("  kernel episodes (entry from user to RTE to user) by entry vector and handler seen")
    print("  (flags: 1 = ADB handler macii_interrupt ran, 2 = timer handler via_timer_handler ran):")
    for k, n in sorted(((tuple(map(int, k[1:].split("."))), n) for k, n in v.items() if re.fullmatch(r"e\d+\.\d", k))):
        print(f"    vec {k[0]:3} {VEC.get(k[0], ''):18} flags {k[1]}: {n[0]:7d} episodes, {n[1]:10d} kernel instructions, "
              f"{n[1] / n[0]:7.0f} each")
    if "mi" in v:
        n, ul, uh, sv, en, ab = v["mi"]
        if n:
            print(f"  Mac interrupt episodes (irqpc to the return to the interrupted PC): {n}, aborted {ab}; per episode: "
                  f"Mac code {ul / n:.0f}, macbox user {uh / n:.0f}, kernel {sv / n:.0f} instructions, kernel entries {en / n:.2f}")
    print("  privileged / FPU-state / trap instructions executed:")
    for k, n in sorted(v.items()):
        if ":" in k:
            print(f"    {k:22} {n}")
    print("other threads (instructions, entries from user):")
    tot = collections.Counter()
    for t, (d, v) in sorted(td.items(), key=lambda kv: -sum(kv[1][0].get(k, 0) for k in ("ulow", "uhigh", "s"))):
        ins = d.get("ulow", 0) + d.get("uhigh", 0) + d.get("s", 0)
        tot["ins"] += ins
        for k, n in v.items():
            if k.startswith("S:") or k.startswith("U:"):
                tot[k] += n
        if t == m or ins < 10000:
            continue
        ent = sum(n for k, n in v.items() if re.fullmatch(r"u\d+", k))
        print(f"  {t} ulow {d.get('ulow', 0)} uhigh {d.get('uhigh', 0)} s {d.get('s', 0)} entries {ent} "
              f"stop {v.get('S:stop', 0)} fsave {v.get('S:fsave', 0)} frestore {v.get('S:frestore', 0)}")
    print(f"whole guest: instructions {tot['ins']}, " + ", ".join(
        f"{k} {n}" for k, n in sorted(tot.items()) if k in ("S:fsave", "S:frestore", "U:fsave", "U:frestore", "S:stop")))
    rg = sub(B["R"], A["R"])
    tot_r = sum(rg.values()) or 1
    print("user instructions below 32 MB by 64 KB block (block: count, share):")
    for k, n in sorted(rg.items(), key=lambda kv: -kv[1])[:12]:
        print(f"  {k << 16:08x} {n} {100 * n / tot_r:.2f}%")
    if ticks:
        d, v = td[m]
        ent = sum(n for k, n in v.items() if re.fullmatch(r"u\d+", k))
        print(f"PER MAC TICK ({ticks} ticks): Mac thread instructions user-below-lowpc {d.get('ulow', 0) / ticks:.0f}, "
              f"user-above {d.get('uhigh', 0) / ticks:.0f}, kernel {d.get('s', 0) / ticks:.0f}; "
              f"kernel entries from user {ent / ticks:.2f}; guest instructions {tins / ticks:.0f}")
        for k, n in sorted(v.items()):
            if re.fullmatch(r"u\d+", k) or k in ("U:fsave", "U:frestore", "S:fsave", "S:frestore", "U:rte", "U:emulop", "U:aline"):
                print(f"    {k:14} {n / ticks:.3f} per tick")
    print("top user-mode entry sites below lowpc (kind 1) and RTE redirect targets (kind 2):")
    s = B["S"] - A["S"]
    for (kind, vec, pc), n in s.most_common(25):
        print(f"  kind {kind} vec {vec:3} pc {pc} {n}")


if __name__ == "__main__":
    dumps = load(sys.argv[1])
    if sys.argv[2] == "series":
        series(dumps)
    else:
        window(dumps, sys.argv[3], sys.argv[4])
