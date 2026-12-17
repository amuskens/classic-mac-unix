#!/usr/bin/env python3
"""Summarise MACBOX_PROFILE dumps (docs/performance-030.md).

  tools/speed/profile.py SERIAL_LOG [--from N] [--to M] [--top K] [--rom-base HEX]

serial.log holds "==prof /var/log/macbox.prof.N" sections (tools/speed/
trapload.sh prints them), each the cumulative SIGILL count per (pc, opcode).
--from/--to pick two dumps and show the difference (default: 0 = start ->
the last dump). Prints the totals per kind (A-line, EMUL_OP, SR
instructions, other privileged) and the top sites, with ROM offsets.
"""
import argparse, collections, re, sys

ap = argparse.ArgumentParser()
ap.add_argument("log")
ap.add_argument("--from", dest="frm", type=int, default=0)
ap.add_argument("--to", type=int, default=-1)
ap.add_argument("--top", type=int, default=40)
ap.add_argument("--rom-base", type=lambda x: int(x, 16), default=None)
a = ap.parse_args()

dumps = {}
cur = None
rom_base = a.rom_base
for line in open(a.log, errors="replace"):
    m = re.match(r"==prof /var/log/macbox\.prof\.(\d+)", line)
    if m:
        cur = dumps.setdefault(int(m.group(1)), {})
        continue
    if line.startswith("=="):
        cur = None
        continue
    if cur is None:
        continue
    m = re.match(r"# pc op count .*rom base ([0-9a-f]+)", line)
    if m:
        rom_base = rom_base or int(m.group(1), 16)
        continue
    m = re.match(r"([0-9a-f]{8}) ([0-9a-f]{4}) (\d+)$", line.strip())
    if m:
        cur[(int(m.group(1), 16), int(m.group(2), 16))] = int(m.group(3))
if not dumps:
    sys.exit("no profile dumps in " + a.log)
keys = sorted(dumps)
to = keys[a.to] if a.to < 0 else a.to
base = dumps.get(a.frm, {})
d = {k: v - base.get(k, 0) for k, v in dumps[to].items() if v - base.get(k, 0) > 0}

def kind(op):
    if op & 0xF000 == 0xA000: return "A-line"
    if op & 0xFF00 == 0x7100: return "EMUL_OP"
    if op in (0x40E7, 0x46DF, 0x007C, 0x027C, 0x0A7C, 0x46FC) or op & 0xFFC0 in (0x40C0, 0x46C0):
        return "SR"
    if op == 0x4E73: return "RTE"
    return "other"

tot = collections.Counter()
for (pc, op), n in d.items():
    tot[kind(op)] += n
print(f"profile {a.frm} -> {to}: {sum(tot.values())} SIGILLs: " +
      ", ".join(f"{k} {v}" for k, v in tot.most_common()))
def where(pc):
    if rom_base and rom_base <= pc < rom_base + 0x100000:
        return f"ROM+{pc - rom_base:05x}"
    return f"RAM {pc:08x}"
for k in ("SR", "RTE", "other", "EMUL_OP", "A-line"):
    items = sorted(((n, pc, op) for (pc, op), n in d.items() if kind(op) == k), reverse=True)
    if not items:
        continue
    s = sum(n for n, _, _ in items)
    print(f"\n{k}: {s} in {len(items)} sites; top {min(a.top, len(items))}:")
    acc = 0
    for n, pc, op in items[:a.top]:
        acc += n
        print(f"  {where(pc):14s} {op:04x} {n:8d} {100.0 * n / s:5.1f}%  (cum {100.0 * acc / s:5.1f}%)")
