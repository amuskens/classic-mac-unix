#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Count what one traced wake does (m68kwake.c's trace). Counts only.

  analyse.py TRACE VMLINUX [TOP]

Prints, per window (one timed wake) and per baseline episode (mostly
plain ticks): instructions in supervisor and user mode, distinct 16-byte
I and D lines, lines written, I/O accesses (0x50000000-0x5fffffff, the
q800's VIA/SCC/SCSI/ASC space), privileged and FPU-state instructions,
kernel entries; then the window's instructions by kernel function; then a
68040-like cache model (4 KB I and 4 KB D, 4-way, 64 sets of 16 bytes,
LRU, copyback with write allocate) run over the whole recorded sequence
in order, giving misses and dirty pushes per window in steady state.
The model is QEMU's sequence, not the 040's timing.
"""
import bisect, collections, struct, subprocess, sys

trace, vml = sys.argv[1:3]
top = int(sys.argv[3]) if len(sys.argv) > 3 else 45

syms = []
for line in subprocess.run(["m68k-elf-nm", "-n", vml], capture_output=True, text=True).stdout.splitlines():
    p = line.split()
    if len(p) == 3 and p[1] in "tTwW":
        syms.append((int(p[0], 16), p[2]))
saddr = [a for a, _ in syms]


def sym(pc):
    i = bisect.bisect_right(saddr, pc) - 1
    return syms[i][1] if i >= 0 else "?"


def classify(w):
    if (w & 0xffc0) == 0x40c0: return "move_from_sr"
    if (w & 0xffc0) == 0x46c0: return "move_to_sr"
    if w in (0x027c, 0x007c, 0x0a7c): return "andi/ori/eori_sr"
    if (w & 0xfff0) == 0x4e60: return "move_usp"
    if w == 0x4e73: return "rte"
    if w == 0x4e72: return "stop"
    if (w & 0xfffe) == 0x4e7a: return "movec"
    if (w & 0xff00) == 0x0e00 and (w & 0xc0) != 0xc0: return "moves"
    if (w & 0xff00) == 0xf400: return "cinv_cpush"
    if (w & 0xff80) == 0xf500: return "pflush_ptest"
    if (w & 0xffc0) == 0xf300: return "fsave"
    if (w & 0xffc0) == 0xf340: return "frestore"
    if (w & 0xffc0) == 0xf200: return "fpu_gen/fmovem"
    if (w & 0xfff0) == 0x4e40: return "trap"
    if (w & 0xff80) == 0x4880 and (w & 0x38) != 0: return "movem_store"
    if (w & 0xff80) == 0x4c80: return "movem_load"
    return None


class Cache:
    def __init__(self):
        self.sets = [collections.OrderedDict() for _ in range(64)]
        self.miss = self.push = 0

    def access(self, line, write=False):
        s = self.sets[line & 63]
        if line in s:
            s.move_to_end(line)
            if write:
                s[line] = True
            return
        self.miss += 1
        if len(s) >= 4:
            _, dirty = s.popitem(last=False)
            if dirty:
                self.push += 1
        s[line] = write


blocks = []
with open(trace, "rb") as f:
    while True:
        h = f.read(8)
        if len(h) < 8:
            break
        kind, n = struct.unpack("=II", h)
        data = f.read(8 * n)
        blocks.append((kind, struct.unpack(f"={2 * n}I", data)))

icache, dcache = Cache(), Cache()
stats = {0: [], 1: []}
fn = collections.Counter()
fnlines = collections.defaultdict(set)
priv_w = collections.Counter()
io_w = collections.Counter()
nw = 0
WARM = 20
for bi, (kind, r) in enumerate(blocks):
    st = collections.Counter()
    il, dl, wl = set(), set(), set()
    ilu, dlu = set(), set()
    m0i, m0d, p0 = icache.miss, dcache.miss, dcache.push
    s = 0
    for k in range(0, len(r), 2):
        a, b = r[k], r[k + 1]
        t = b >> 28
        if t == 1:
            s = (b >> 24) & 1
            size = (b >> 16) & 0xff
            op = b & 0xffff
            st["ins_s" if s else "ins_u"] += 1
            for ln in range(a >> 4, ((a + max(size, 2) - 1) >> 4) + 1):
                (il if s else ilu).add(ln)
                icache.access(ln)
            c = classify(op)
            if c:
                st["p_" + c] += 1
                if kind == 1 and s:
                    priv_w[c] += 1
            if kind == 1 and s:
                fn[sym(a)] += 1
                fnlines[sym(a)].add(a >> 4)
        elif t == 2:
            ws = (b >> 1) & 1
            sz = (b >> 8) & 0xff
            if 0x50000000 <= a < 0x60000000:
                st["io"] += 1
                if kind == 1:
                    io_w[a & ~0xff] += 1
                continue
            for ln in range(a >> 4, ((a + max(sz, 1) - 1) >> 4) + 1):
                (dl if (b >> 24) & 1 else dlu).add(ln)
                if ws:
                    wl.add(ln)
                dcache.access(ln, bool(ws))
            st["mem_s" if (b >> 24) & 1 else "mem_u"] += 1
        elif t == 3:
            st["entries"] += 1
            st[f"vec{a}"] += 1
        elif t == 4:
            st["rte_user"] += 1
    st["Ilines_s"], st["Dlines_s"], st["Dwritten"] = len(il), len(dl), len(wl)
    st["Ilines_u"], st["Dlines_u"] = len(ilu), len(dlu)
    if bi >= WARM:
        st["sim_Imiss"] = icache.miss - m0i
        st["sim_Dmiss"] = dcache.miss - m0d
        st["sim_push"] = dcache.push - p0
    stats[kind].append(st)
    nw += kind == 1


def summary(name, L):
    if not L:
        print(f"{name}: none")
        return
    keys = sorted(set().union(*L))
    print(f"{name}: n={len(L)}")
    for k in keys:
        v = sorted(x.get(k, 0) for x in L)
        print(f"  {k:24s} mean {sum(v) / len(v):9.1f}  median {v[len(v) // 2]:7d}  min {v[0]:7d}  max {v[-1]:7d}")


# baseline episodes: separate by entry vector of their first entry
summary("WINDOWS (one timed wake: tick + switch + waker poll + switch back)", stats[1])
by = collections.defaultdict(list)
for x in stats[0]:
    v = [k for k in x if k.startswith("vec")]
    by[",".join(sorted(v))].append(x)
for k, L in sorted(by.items(), key=lambda kv: -len(kv[1])):
    if len(L) >= 5:
        summary(f"BASELINE episodes with entries {k}", L)
print(f"\nKernel instructions per window by function (top {top}), mean over {nw} windows; lines = distinct 16-byte I lines")
tot = sum(fn.values())
for f_, c in fn.most_common(top):
    print(f"  {c / nw:8.1f}  {100 * c / tot:5.1f}%  lines {len(fnlines[f_]):4d}  {f_}")
print(f"  total {tot / nw:.1f} per window, {len(fn)} functions, "
      f"{sum(len(v) for v in fnlines.values())} distinct lines over all windows")
print("\nprivileged / FPU-state / movem instructions per window (supervisor):")
for c, n in priv_w.most_common():
    print(f"  {n / nw:8.2f}  {c}")
print("\nI/O accesses per window by 256-byte block:")
for a, n in io_w.most_common(20):
    print(f"  {n / nw:8.2f}  {a:08x}")
