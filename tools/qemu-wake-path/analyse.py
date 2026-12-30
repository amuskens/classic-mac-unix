#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Per-wake figures from a wakepath dump (README.md).

  analyse.py DUMP SYSTEM.MAP WAKES_PER_WINDOW [TOP]

Window labels: 1 control, 3 thread, 5 proc. The background (tick, QEMU's
ADB autopoll, daemons) is the controls' count per guest instruction; with
-icount the guest instruction count is virtual time while the CPU never
idles. For each waker kind: (sum over its windows - background rate x its
instructions) / (its windows x WAKES_PER_WINDOW).
"""
import bisect, collections, sys

F = ["execs", "ins", "imiss", "dmiss", "dwb", "atci", "atcd", "ld", "st", "ior", "iow"]


def load_map(p):
    syms = []
    for line in open(p):
        w = line.split()
        if len(w) == 3 and w[1] in "TtWw":
            syms.append((int(w[0], 16), w[2]))
    syms.sort()
    return [a for a, _ in syms], [n for _, n in syms]


def windows(p):
    cur = None
    for line in open(p):
        w = line.split()
        if not w:
            continue
        if w[0] == "W":
            cur = {"label": int(w[1]), "ins": int(w[3]), "s": int(w[5]), "u": int(w[7]),
                   "pushdirty": int(w[9]), "P": {}, "IO": {}, "C": {}, "V": {}, "R": {}}
        elif w[0] == "P":
            cur["P"][(int(w[1]), int(w[2], 16))] = [int(x) for x in w[3:]]
        elif w[0] == "IO":
            cur["IO"][(int(w[1], 16), int(w[2], 16))] = (int(w[3]), int(w[4]))
        elif w[0] == "C":
            cur["C"][(w[1], int(w[2], 16))] = int(w[3])
        elif w[0] == "R":
            cur["R"][(int(w[1], 16), int(w[2], 16))] = int(w[3])
        elif w[0] == "V":
            cur["V"][int(w[1])] = (int(w[2]), int(w[3]))
        elif w[0] == "E":
            yield cur


def main():
    dump, smap, wpw = sys.argv[1], sys.argv[2], int(sys.argv[3])
    top = int(sys.argv[4]) if len(sys.argv) > 4 else 30
    addrs, names = load_map(smap)

    def sym(pc, s):
        if not s:
            return "(user)"
        i = bisect.bisect_right(addrs, pc) - 1
        return names[i] if i >= 0 else "?"

    def agg(ws):
        tot = collections.Counter()
        per = collections.defaultdict(lambda: [0] * len(F))
        io = collections.defaultdict(lambda: [0, 0])
        iosym = collections.defaultdict(lambda: [0, 0])
        cls = collections.Counter()
        clssym = collections.Counter()
        vec = collections.defaultdict(lambda: [0, 0])
        calls = collections.Counter()
        for w in ws:
            for (f, ret), n in w["R"].items():
                calls[(sym(f, 1), sym(ret, 1))] += n
            for k in ("ins", "s", "u", "pushdirty"):
                tot[k] += w[k]
            for (s, pc), v in w["P"].items():
                n = sym(pc, s)
                p = per[n]
                for i, x in enumerate(v):
                    p[i] += x
                    tot[("k" if s else "u") + F[i]] += x
            for (a, pc), (r, wr) in w["IO"].items():
                io[a][0] += r
                io[a][1] += wr
                n = sym(pc, 1)
                iosym[(a, n)][0] += r
                iosym[(a, n)][1] += wr
            for (c, pc), n in w["C"].items():
                cls[c] += n
                clssym[(c, sym(pc, 1))] += n
            for v, (u, s) in w["V"].items():
                vec[v][0] += u
                vec[v][1] += s
        return tot, per, io, iosym, cls, clssym, vec, calls

    ws = list(windows(dump))
    ctl = [w for w in ws if w["label"] == 1]
    C = agg(ctl)
    cins = C[0]["ins"]
    print(f"controls: {len(ctl)} windows, {cins} guest instructions, kernel {C[0]['s']} "
          f"({C[0]['s'] / cins * 1e6:.0f} per M)")
    for label, kind in ((3, "thread"), (5, "proc")):
        X = [w for w in ws if w["label"] == label]
        if not X:
            continue
        T = agg(X)
        r = T[0]["ins"] / cins
        n = len(X) * wpw
        ex = lambda xv, cv: (xv - cv * r) / n
        print(f"\n===== {kind}: {len(X)} windows x {wpw} wakes; scale of controls {r:.3f}")
        print("per wake (excess over background):")
        print(f"  kernel instructions {ex(T[0]['s'], C[0]['s']):9.0f}   user instructions (all user code) "
              f"{ex(T[0]['u'], C[0]['u']):9.0f}")
        for i, f in enumerate(F[2:], 2):
            print(f"  kernel {f:6} {ex(T[0]['k' + f], C[0]['k' + f]):8.1f}   user {f:6} "
                  f"{ex(T[0]['u' + f], C[0]['u' + f]):8.1f}")
        print(f"  kernel TB executions {ex(T[0]['kexecs'], C[0]['kexecs']):8.1f};"
              f" dirty lines pushed by CPUSH {ex(T[0]['pushdirty'], C[0]['pushdirty']):6.1f}")
        print("exceptions per wake (vector: from user, from supervisor):")
        for v in sorted(set(T[6]) | set(C[6])):
            a, b = T[6][v], C[6][v]
            eu, es = ex(a[0], b[0]), ex(a[1], b[1])
            if abs(eu) > 0.02 or abs(es) > 0.02:
                print(f"  vec {v:3}: {eu:7.3f} {es:7.3f}   (raw {a[0]}/{a[1]} vs controls {b[0]}/{b[1]})")
        print("I/O accesses per wake by address (reads, writes):")
        tio = 0
        for a in sorted(set(T[2]) | set(C[2])):
            x, c = T[2][a], C[2][a]
            er, ew = ex(x[0], c[0]), ex(x[1], c[1])
            tio += er + ew
            print(f"  {a:08x}: {er:7.3f} {ew:7.3f}   (raw {x[0]}/{x[1]} vs controls {c[0]}/{c[1]})")
        print(f"  total I/O accesses per wake {tio:.3f}")
        print("  by address and symbol (raw counts in the waker windows, then per wake excess):")
        for k in sorted(set(T[3]) | set(C[3])):
            x, c = T[3][k], C[3][k]
            print(f"    {k[0]:08x} {k[1]:32} raw {x[0]}/{x[1]}  ctl {c[0]}/{c[1]}  "
                  f"per wake {ex(x[0], c[0]):6.3f}/{ex(x[1], c[1]):6.3f}")
        print("cache/MMU/FPU-state/privileged instructions per wake:")
        for c in sorted(set(T[4]) | set(C[4])):
            print(f"  {c:10} {ex(T[4][c], C[4][c]):8.3f}   (raw {T[4][c]} vs controls {C[4][c]})")
        for k in sorted(set(T[5]) | set(C[5])):
            e = ex(T[5][k], C[5][k])
            if abs(e) >= 0.05:
                print(f"    {k[0]:10} {k[1]:32} {e:7.3f}")
        print("callers of watched functions per wake:")
        for k in sorted(set(T[7]) | set(C[7])):
            e = ex(T[7][k], C[7][k])
            if abs(e) >= 0.05:
                print(f"    {k[0]:24} from {k[1]:36} {e:7.3f}")
        print(f"top {top} kernel symbols by excess instructions per wake "
              f"(ins, TB execs, I miss, D miss, D writeback, I ATC, D ATC, loads, stores):")
        rows = []
        for nm in set(T[1]) | set(C[1]):
            x, c = T[1][nm], C[1][nm]
            rows.append((nm, [ex(x[i], c[i]) for i in range(len(F))]))
        rows.sort(key=lambda t: -t[1][1])
        for nm, v in rows[:top]:
            print(f"  {nm:34} {v[1]:7.0f} {v[0]:6.1f} {v[2]:6.1f} {v[3]:6.1f} {v[4]:5.1f} {v[5]:5.1f} {v[6]:5.1f}"
                  f" {v[7]:6.1f} {v[8]:6.1f}")
        tk = lambda f: ex(T[0]["k" + f], C[0]["k" + f]) + ex(T[0]["u" + f], C[0]["u" + f])
        kin, miss, wb = ex(T[0]["s"], C[0]["s"]), tk("imiss") + tk("dmiss"), tk("dwb")
        atc, io = tk("atci") + tk("atcd"), tio
        print(f"cycle model per wake: {kin:.0f} kernel instructions, {miss:.0f} line misses (I+D, all modes), "
              f"{wb:.0f} dirty writebacks, {atc:.0f} ATC misses, {io:.1f} I/O accesses")
        for cpi, cm, cw, ca, cio in ((1.5, 8, 6, 20, 30), (2.0, 12, 8, 35, 40), (2.5, 16, 10, 35, 50)):
            tot = kin * cpi + miss * cm + wb * cw + atc * ca + io * cio
            print(f"  CPI {cpi}, miss {cm}, writeback {cw}, ATC {ca}, I/O {cio} cycles: {tot:7.0f} cycles "
                  f"(instructions {kin * cpi:.0f}, misses {miss * cm:.0f}, writebacks {wb * cw:.0f}, "
                  f"ATC {atc * ca:.0f}, I/O {io * cio:.0f})")
        neg = sorted(rows, key=lambda t: t[1][1])[:5]
        print("  most negative (noise floor): " + ", ".join(f"{nm} {v[1]:.0f}" for nm, v in neg))


main()
