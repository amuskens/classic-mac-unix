# Performance goals

This page states what "fast enough" means for MacBox, how it is measured,
where each machine stands, and how far we think each machine can go. The
detailed work lives in [quadra-speed.md](quadra-speed.md),
[performance-030.md](performance-030.md) and [snow-bench.md](snow-bench.md).

## The goal

A Mac in a MacBox should run as close as possible to the speed of Mac OS
running natively on the same machine. We measure it against that machine's
own native score, not only against Speedometer's built-in records, because
Copland runs on machines from the SE/30 to the Quadra.

| Level | What it means |
|---|---|
| Aim | 95% of native, where the hardware allows it |
| Quadra 610 checkpoint | Speedometer CPU at least 0.64 (80% of the Centris 610 record 0.80) |
| 68030 checkpoint (SE/30, IIcx) | Speedometer CPU at least 0.14 in Snow's SE/30 model before testing on the IIcx |
| Longer term on the Quadra | Performance Rating at least 0.89 and Graphics at least 0.71 (95% of the Quadra 700/900 records) |

The grayscale and 1-bit Speedometer graphics tests must still run.

## How it is measured

- **Speedometer 4.02** in the Mac: the CPU test alone (window visible and
  minimised), the Graphics test at 1, 2, 4 and 8 bits, and the full
  Performance Rating.
- **Native reference on the same machine:** Mac OS booted directly, same
  Speedometer, same settings.
- **On real hardware**, report the median of 5 runs together with the Mac
  thread's CPU share and macbox's wait counters. Single runs vary too much:
  on the Quadra, equal Mac CPU time has given scores from 0.39 to 0.72.
- **In Snow's SE/30 model**, runs are deterministic in model time; one run per
  case is enough. Snow is close for CPU, reads Graphics about 28% slow, and
  its Disk score means nothing.
- QEMU and MAME timings are not measurements of a real Mac. Use them for
  correctness and event counts.

## Where each machine stands (22 December 2026)

| Machine | Native CPU | MacBox CPU | Share of native |
|---|---|---|---|
| Quadra 610 (68040/25), window visible | about 0.97 | 0.52 | 53% |
| Quadra 610, minimised, all speed fixes | about 0.97 | 0.68 (best 0.72) | 70–74% |
| SE/30 in Snow (68030/16), window visible | 0.281 | 0.149 | 53% |
| SE/30 in Snow, minimised | 0.281 | 0.154 | 55% |

On the Quadra the full Performance Rating was 0.657 (82% of the Centris 610
record), helped by Disk (1.89) and Math (7.5).

## What costs time

The Mac's own code runs natively on the CPU. What is lost goes to work
around it:

- **desk drawing a visible Mac.** desk copies the Mac's screen into the
  desktop. On the Quadra it took 33–40% of the CPU while Speedometer redrew.
- **Sleeps while the Mac computes.** Time the Mac thread spends asleep counts
  against Speedometer, which times itself with the wall clock. In Snow the CPU
  sat idle 12% of a minimised test. PR #90 targets this.
- **Host services.** Wi-Fi polling over SCSI, the Finder and the daemons cost
  about 4–5% on the Quadra. The quiet hint (#84, #88) targets this.
- **Linux's tick and interrupts.** On the 68030, timekeeping alone is about
  4% and interrupt handling about 10% (#89 and the work after it).
- **Mac instructions the kernel handles, and the Mac's 60 Hz interrupt
  delivered as a signal.** These are small on the 68040 and larger on the
  68030, where every kernel entry costs about 5–6 times as much and the small
  caches lose the Mac's code afterwards.

## How far each machine can go

These are estimates, to be confirmed by measurement.

| | Quadra (68040) | SE/30, IIcx (68030) |
|---|---|---|
| Mac in a window, visible | about 80–85% of native | about 65–75% |
| Mac full screen, host quiet | about 90–95% | about 80–88% |

A full-screen Mac is the case where 95% may be reachable. With direct drawing
(#87) the Mac writes straight into video memory, so desk has nothing to copy.
With the host quiet, what remains is Linux's own tick and interrupts and the
few Mac instructions the kernel handles: a few percent on the 68040.

A Mac in a window cannot reach that, because desk must copy what the Mac
draws. The work there is to copy less and less often.

## The plan

1. **Full-speed mode for a front Mac that is computing.** desk stops polling,
   Wi-Fi and the services hold back, the Mac never sleeps while it works, and
   its thread runs first.
2. **Full-screen direct drawing** (#87), made smooth enough to be the normal
   way to run a Mac full screen.
3. **A cheaper tick and interrupt path,** above all on the 68030: the
   timekeeping fast path, fewer interrupt checks, quieter ADB polling.
4. **Copy less for a Mac in a window:** only the rows that changed, no depth
   conversion when depths match, fewer system calls per update.
5. **Native against MacBox on the same machine,** with a cost per event, so
   every remaining percent has a name, and a Snow check so gains do not slip
   back.
