#!/usr/bin/env python3
"""Pair quadra-menu event times with the matching desktop layout log."""
import argparse
import re
from statistics import median


def measure(lines, base):
    events = []
    layouts = []
    for line in lines:
        if m := re.fullmatch(r'([+-])(\d{10})', line.strip()):
            events.append((int(m[2]), m[1] == '+'))
        if m := re.search(r'desk\s+(\d+)\.(\d{3}): app Photoshop: (\d+) surfaces', line):
            layouts.append((int(m[1])*1000 + int(m[2]), int(m[3])))
    if len(events) != 16 or any(down != (i % 2 == 0) for i, (_, down) in enumerate(events)):
        raise ValueError('expected one complete 8-cycle trace')
    for i in range(0, len(events), 2):
        press, release = events[i][0], events[i+1][0]
        end = events[i+2][0] if i+2 < len(events) else release + 1600
        if not press < release < end:
            raise ValueError('input timestamps must increase')
        changes = [(ms, count) for ms, count in layouts if press <= ms < end]
        opens = [ms - press for ms, count in changes if count == base + 1 and ms < release]
        closes = [ms - release for ms, count in changes if count == base and ms >= release]
        if len(opens) == len(closes) == 1:
            yield opens[0], closes[0], len(changes) - 2
        else:
            # A stalled guest can stay in MenuSelect across two presses.
            # Don't pair its eventual close with an unrelated press.
            yield None, None, len(changes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('log', type=argparse.FileType('r'))
    parser.add_argument('--base', default=4, type=int, help='surface count with menu closed')
    args = parser.parse_args()
    results = list(measure(args.log, args.base))
    missing = [i+1 for i, row in enumerate(results) if row[0] is None]
    print(f'{len(results)-len(missing)}/{len(results)} complete menu cycles')
    for index, name in enumerate(('open', 'close')):
        times = [row[index] for row in results if row[index] is not None]
        if times:
            print(name, 'ms', times, 'median', median(times))
    print('Unpaired layout transitions', sum(extra for _, _, extra in results))
    if missing:
        raise SystemExit(f'Incomplete cycles {missing}. Check raw timestamps and surface count.')


if __name__ == '__main__':
    main()
