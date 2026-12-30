#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""analyse.py DUMP VMLINUX A B [PER]: counts between dumps A and B.
PER names a pc= entry to normalise by (e.g. __se_sys_poll)."""
import bisect, subprocess, sys
dump, vml, A, B = sys.argv[1:5]
per = sys.argv[5] if len(sys.argv) > 5 else None
syms = []
for l in subprocess.run(["m68k-elf-nm", "-n", vml], capture_output=True, text=True).stdout.splitlines():
    p = l.split()
    if len(p) == 3 and p[1] in "tTW":
        syms.append((int(p[0], 16), p[2]))
addrs = [s[0] for s in syms]
def sym(a):
    i = bisect.bisect_right(addrs, a) - 1
    return f"{syms[i][1]}+{a - syms[i][0]:#x}" if i >= 0 else hex(a)
def load():
    d, cur = {}, None
    for l in open(dump):
        p = l.split()
        if p[0] == "D":
            cur = {"ins_s": int(p[3]), "ins_u": int(p[5]), "P": {}, "C": {}, "I": {}, "F": {}}
            d[p[1]] = cur
        elif p[0] == "P": cur["P"][p[1]] = int(p[3])
        elif p[0] == "F": cur["F"][p[1]] = int(p[3])
        elif p[0] == "C": cur["C"][(p[1], int(p[2], 16))] = int(p[3])
        elif p[0] == "I": cur["I"][int(p[1], 16)] = int(p[2])
    return d
d = load(); a, b = d[A], d[B]
def diff(k):
    return {x: b[k][x] - a[k].get(x, 0) for x in b[k] if b[k][x] - a[k].get(x, 0)}
P = diff("P")
n = P.get(per, 0) if per else 0
f = lambda v: f"{v:10d}" + (f"  {v / n:8.2f}/{per}" if n else "")
print(f"{A}..{B}: ins_s {b['ins_s'] - a['ins_s']} ins_u {b['ins_u'] - a['ins_u']}")
for k, v in sorted(P.items(), key=lambda x: -x[1]): print(f"P {k:36s}{f(v)}")
for (fn, r), v in sorted(diff("C").items(), key=lambda x: -x[1]): print(f"C {fn:20s} <- {sym(r):44s}{f(v)}")
for k, v in sorted(diff("F").items(), key=lambda x: -x[1]): print(f"F {k:36s}{f(v)}")
agg = {}
for pc, v in diff("I").items():
    s = sym(pc).split("+")[0]; agg[s] = agg.get(s, 0) + v
for s, v in sorted(agg.items(), key=lambda x: -x[1]): print(f"I {s:36s}{f(v)}")
