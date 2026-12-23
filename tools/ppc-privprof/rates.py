#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Per-second rates between consecutive lines of a privprof .tot file.

usage: rates.py PREFIX.tot [key,key,...]

Keys are the field names of the .tot line: ins_s, ins_u (guest instructions
by mode), s:<class> and u:<class> (privileged instruction counts), and
Xs<vec> / Xu<vec> (exceptions by vector, from supervisor or user code).
The last two columns are all supervisor privileged instructions per second
(rfi counted, sc not) and per million guest instructions.
"""
import sys


def parse(line):
    w = line.split()
    d = {'t': float(w[1])}
    for k, v in zip(w[2::2], w[3::2]):
        d[k] = float(v)
    return d


rows = [parse(l) for l in open(sys.argv[1]) if l.startswith('T ')]
keys = (sys.argv[2].split(',') if len(sys.argv) > 2 else
        ['ins_s', 'ins_u', 'u:sc', 's:rfi', 'Xu700', 'Xu800', 'Xu900',
         'Xs900', 'Xu500', 'Xu300', 'Xs300', 'Xu400', 'Xuc00'])
print('t      ' + ' '.join('%10s' % k for k in keys) + '   priv_s/s  priv_s/Mins')
for a, b in zip(rows, rows[1:]):
    dt = b['t'] - a['t']
    if dt <= 0:
        continue
    ps = sum(b.get(k, 0) - a.get(k, 0) for k in b
             if k.startswith('s:') and k != 's:sc')
    ins = (b['ins_s'] - a['ins_s']) + (b['ins_u'] - a['ins_u'])
    print('%6.1f ' % b['t'] +
          ' '.join('%10.0f' % ((b.get(k, 0) - a.get(k, 0)) / dt) for k in keys),
          '%10.0f %8.0f' % (ps / dt, ps / ins * 1e6 if ins else 0))
