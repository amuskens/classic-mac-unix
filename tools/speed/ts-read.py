#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Read tsamp's samples (speedometer-cpu.sh TS=...) as shares of the CPU.

    ts-read.py RUN.ts [FROM TO]

Each line of RUN.ts is "uptime idle|stat|stat|...". Prints one row per
interval: seconds since the first sample and the share of the processor
taken by idle and by each process (utime + stime, in USER_HZ, 100 on m68k
whatever the kernel's HZ), then the sums
over the busy part of the run (macbox above half the processor), or over
FROM..TO seconds when given.
"""
import sys

HZ = 100  # USER_HZ: /proc/PID/stat counts in it at CONFIG_HZ 60 and 100 alike


def parse(path):
    rows = []
    for line in open(path):
        parts = line.rstrip('\n').split('|')
        up, idle = (float(x) for x in parts[0].split())
        procs = []
        for st in parts[1:]:
            if not st:
                procs.append(('?', None))  # exited, or unreadable
                continue
            name = st[st.index('(') + 1:st.rindex(')')]
            f = st[st.rindex(')') + 2:].split()
            procs.append((name, int(f[11]) + int(f[12])))  # utime, stime
        rows.append((up, idle, procs))
    return rows


def main():
    rows = parse(sys.argv[1])
    lo, hi = (float(sys.argv[2]), float(sys.argv[3])) if len(sys.argv) > 3 else (None, None)
    names = [n for n, _ in rows[0][2]]
    print('   t   idle ' + ' '.join('%8s' % n[:8] for n in names))
    t0 = rows[0][0]
    tot = [0.0] * (len(names) + 2)
    for a, b in zip(rows, rows[1:]):
        dt = b[0] - a[0]
        if dt <= 0:
            continue
        idle = (b[1] - a[1]) / dt
        # A process that exited has no reading: its share is 0, not the
        # whole count it had before going negative.
        shares = [(pb - pa) / HZ / dt if pa is not None and pb is not None else 0.0
                  for (_, pa), (_, pb) in zip(a[2], b[2])]
        t = a[0] - t0
        print('%5.1f %5.1f%% ' % (t, 100 * idle) + ' '.join('%7.1f%%' % (100 * s) for s in shares))
        mac = shares[names.index('macbox')] if 'macbox' in names else 0
        if (lo is None and mac > 0.5) or (lo is not None and lo <= t < hi):
            tot[0] += dt
            tot[1] += idle * dt
            for i, s in enumerate(shares):
                tot[2 + i] += s * dt
    if tot[0]:
        print('busy part %.1f s: idle %.1f%% ' % (tot[0], 100 * tot[1] / tot[0]) +
              ' '.join('%s %.1f%%' % (n, 100 * v / tot[0]) for n, v in zip(names, tot[2:])))


if __name__ == '__main__':
    main()
