#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Compare two dumps of /proc/m68k_aline_hist (kernel patch 0236) and
print the A-line traps made between them, most frequent first.

Normal kernels do not expose this proc file. The historical diagnostic
patch is archived in tools/speed/diagnostics/0236-aline-hist-54213d3.patch
and targets main 54213d3, before the separate Line-A entry. Port it before
using it on newer kernels; it is deliberately outside the build series.

  cat /proc/m68k_aline_hist > before.txt   # or: echo 0 > /proc/m68k_aline_hist
  ... run the benchmark for N seconds ...
  cat /proc/m68k_aline_hist > after.txt
  tools/speed/aline-hist.py before.txt after.txt --seconds N [--top 40]

Each dump line is "AXXX count".  A trap missing from a dump counts 0.
Counters are 32-bit and wrap: the difference is taken modulo 2^32.
"-" as the before file means "all zero" (the counters were reset).

The counts are every A-line trap the Mac personality delivered to the
guest's vector 10 (assembly fast path and C path), from every MacBox
process together (the kernel array is global), with or without
M68K_MACOS_F_STATS.  The word is the one in guest memory, flag bits
included: _NewPtr (A11E) and _NewPtrClear (A31E) are separate lines.
Names are given only for a small table of well-known traps; others
print as the hex word only.
"""
import argparse, sys

NAMES = {
    # OS traps (bit 11 clear)
    0xA000: "_Open", 0xA001: "_Close", 0xA002: "_Read", 0xA003: "_Write",
    0xA004: "_Control", 0xA005: "_Status",
    0xA11E: "_NewPtr", 0xA31E: "_NewPtrClear",
    0xA51E: "_NewPtrSys", 0xA01F: "_DisposePtr",
    0xA122: "_NewHandle", 0xA322: "_NewHandleClear", 0xA522: "_NewHandleSys",
    0xA023: "_DisposeHandle", 0xA024: "_SetHandleSize",
    0xA025: "_GetHandleSize", 0xA029: "_HLock", 0xA02A: "_HUnlock",
    0xA02E: "_BlockMove", 0xA22E: "_BlockMoveData",
    0xA030: "_OSEventAvail", 0xA031: "_GetOSEvent", 0xA02F: "_PostEvent",
    0xA03B: "_Delay", 0xA047: "_SetTrapAddress", 0xA146: "_GetTrapAddress",
    0xA055: "_StripAddress", 0xA193: "_Microseconds", 0xA198: "_HWPriv",
    0xA1AD: "_Gestalt",
    # Toolbox traps (bit 11 set)
    0xA850: "_InitCursor", 0xA851: "_SetCursor", 0xA852: "_HideCursor",
    0xA853: "_ShowCursor", 0xA860: "_WaitNextEvent", 0xA86E: "_InitGraf",
    0xA873: "_SetPort", 0xA874: "_GetPort", 0xA883: "_DrawChar",
    0xA884: "_DrawString", 0xA885: "_DrawText", 0xA891: "_LineTo",
    0xA893: "_MoveTo", 0xA8A1: "_FrameRect", 0xA8A2: "_PaintRect",
    0xA8A3: "_EraseRect", 0xA8A4: "_InverRect", 0xA8A5: "_FillRect",
    0xA8EC: "_CopyBits", 0xA8FD: "_PrGlue", 0xA8FE: "_InitFonts",
    0xA912: "_InitWindows", 0xA930: "_InitMenus", 0xA970: "_GetNextEvent",
    0xA971: "_EventAvail", 0xA972: "_GetMouse", 0xA974: "_Button",
    0xA975: "_TickCount", 0xA9A0: "_GetResource", 0xA9A2: "_LoadResource",
    0xA9A3: "_ReleaseResource", 0xA9C8: "_SysBeep", 0xA9C9: "_SysError",
    0xA9EB: "_FP68K", 0xA9EC: "_Elems68K", 0xA9F0: "_LoadSeg",
    0xA9F1: "_UnloadSeg", 0xA9F2: "_Launch", 0xA9F3: "_Chain",
    0xA9F4: "_ExitToShell", 0xA9FF: "_Debugger",
}


def load(path):
    counts = {}
    if path == "-":
        return counts
    with open(path) as f:
        for n, line in enumerate(f, 1):
            parts = line.split()
            if not parts:
                continue
            try:
                word, count = int(parts[0], 16), int(parts[1])
            except (ValueError, IndexError):
                sys.exit(f"{path}:{n}: expected 'AXXX count', got {line.rstrip()!r}")
            if not 0xA000 <= word <= 0xAFFF:
                sys.exit(f"{path}:{n}: {parts[0]} is not an A-line word")
            counts[word] = count
    return counts


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("before", help="first dump, or - for all zero")
    ap.add_argument("after", help="second dump")
    ap.add_argument("--seconds", "-s", type=float,
                    help="time between the dumps: also print traps/s")
    ap.add_argument("--top", "-n", type=int, default=30,
                    help="lines to print (0 = all; default 30)")
    a = ap.parse_args()

    before, after = load(a.before), load(a.after)
    delta = {}
    for w in set(before) | set(after):
        d = (after.get(w, 0) - before.get(w, 0)) % (1 << 32)
        if d:
            delta[w] = d
    # A real wrap of one counter takes about 10 days at 5,000/s, so a
    # difference above 2^31 almost always means the counters were reset
    # between the dumps or the two files are swapped.
    big = sorted(w for w, d in delta.items() if d >= 1 << 31)
    if big:
        print(f"warning: {len(big)} counters went down (reset between dumps, or "
              f"files swapped?): {' '.join(f'{w:04X}' if isinstance(w, int) else str(w) for w in big[:8])}; "
              "use '-' as the before file after a reset", file=sys.stderr)
    total = sum(delta.values())
    rows = sorted(delta.items(), key=lambda kv: (-kv[1], kv[0]))
    if a.top > 0:
        rows = rows[:a.top]

    head = f"{'trap':6} {'name':18} {'count':>10} {'%':>6}"
    if a.seconds:
        head += f" {'per s':>9}"
    print(head)
    cum = 0
    for w, d in rows:
        cum += d
        line = f"{w:04X}   {NAMES.get(w, ''):18} {d:10d} {100.0 * d / total:6.1f}"
        if a.seconds:
            line += f" {d / a.seconds:9.1f}"
        print(line)
    tail = f"total  {len(delta)} distinct traps {total:>10d}"
    if a.seconds:
        tail += f"  {total / a.seconds:.1f}/s over {a.seconds:g} s"
    print(tail)


if __name__ == "__main__":
    main()
