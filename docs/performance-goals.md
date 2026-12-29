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
- Native Speedometer is run on the same machine (Quadra 610, IIcx) before any "% of native" is
  quoted. Until then the Quadra's 0.97 is the Centris 610 record scaled by clock.
- In Snow, quote shares for the timed window only, from the first to the last
  `_Microseconds` call. The bench does not cut this window yet; it is planned.
- On hardware, flag a run when the Mac slept with a timing loop open, or when it got less
  than 82% of the CPU in the first 5 s (#90 adds the counters for the first).

## Where each machine stands (28 December 2026, Quadra)

Speedometer 4.02 on the real Quadra 610 with the card built from main
38f975c (quadra profile, default command line, 8 bits, 6 MB MacBox), three
runs each. Native was not measured.

| Machine | MacBox CPU | Spread | Share of the Centris 610 record (0.80) |
|---|---|---|---|
| Quadra 610, window visible | 0.704 | 0.695–0.722 | 88% |
| Quadra 610, minimised | 0.715 | 0.711–0.720 | 89% |

The 0.64 checkpoint is passed with the window visible. The one complete
Performance Rating was 1.005 (CPU 0.699, Graphics 0.879, Disk 2.714, Math
12.34), 126% of the Centris 610 record. Details in
[quadra-speed.md](quadra-speed.md#28-december-2026-main-38f975c).

## Where each machine stood (22 December 2026)

| Machine | Native CPU | MacBox CPU | Share of native |
|---|---|---|---|
| Quadra 610 (68040/25), window visible | about 0.97 (not yet measured) | 0.52 | 53% |
| Quadra 610, minimised, all speed fixes | about 0.97 | 0.68 (best 0.72) | 70–74% |
| SE/30 in Snow (68030/16), window visible | 0.281 | 0.149 | 53% |
| SE/30 in Snow, minimised | 0.281 | 0.154 | 55% |

On the Quadra the full Performance Rating was 0.657 (82% of the Centris 610
record), helped by Disk (1.89) and Math (7.5).

## What costs time

The Mac's own code runs natively on the CPU. What is lost goes to the work around it. The
figures below are for the part of the Speedometer CPU test that is timed. Measuring the whole
window, including the dialogs and the idle loop after the test, gives misleading shares.

- **Linux's tick and timekeeping.** On the 68030 this is about 10% of the cycles while the Mac
  computes: the 100 Hz tick, the clock reads from the VIA and the timekeeping update.
- **Interrupts.** About 10% in Snow on the 68030. Two thirds of that is an artefact of Snow's ADB
  model; the real Quadra takes 2.4 ADB interrupts a second. On the Quadra the cost is BlueSCSI
  Wi-Fi polling: the SCSI chip waits with interrupts masked, about 4% of the CPU.
- **The Mac's 60 Hz interrupt delivered as a Linux signal,** with its FPU save and sigreturn: 2-5%
  on the 68030 and about 1% on the 68040.
- **The scheduler and copies:** about 6% and 4% on the 68030.
- **desk drawing a visible Mac.** On the Quadra desk took 33-40% of the CPU while Speedometer
  redrew, and hiding the window gained 10%.
- **Sleeps while the Mac computes.** These do not take CPU. They make the Mac's wall clock run on
  while it sleeps, and that splits Quadra scores into a fast and a slow group for the same work.
  PR #90 fixes the foreground path. The minimised path (Basilisk's fixed 10 ms sleep) needs the
  same rule. The 12% idle seen in a minimised Snow test falls after the timed part, so it does
  not lower the score.
- **Mac instructions the kernel handles** are under 1% during the CPU test. They matter more for
  Graphics and real applications.
- **On the 68040, the Mac's own code runs slower per cycle than native** by an estimated 11-25%.
  The likely cause is ATC misses, because Mac RAM has no transparent translation. This is the
  largest unexplained line.

## How far each machine can go

These are estimates, to be confirmed by measurement.

| | Quadra (68040) | SE/30, IIcx (68030) |
|---|---|---|
| Mac in a window, visible | about 75-85% of native | about 70-78% |
| Mac full screen, host quiet | about 80-85%, and 88-93% with transparent translation over all Mac RAM | about 80-85% |

95% is in reach only for a full-screen Mac on the 68040, drawing directly at the screen's depth,
with the network held quiet and the TT covering its RAM. On the 68030 the Linux tick and the
interrupt layer alone cost more than 5% of a 16 MHz CPU.

With direct drawing (#87) a full-screen Mac writes straight into video
memory, so desk has nothing to copy. What is left is Linux's own tick and
interrupts, the Mac's interrupt delivery, and the 68040's slower per-cycle
speed for Mac code, which transparent translation over the Mac's RAM may
remove.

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

The ranked work list behind this plan, with expected gains and test methods
per item, was written on 22 December 2026 from three independent design
proposals and the measurements above. Its main points: measure native on each
machine first; no sleep while the Mac computes, in the foreground and the
minimised path; a quiet host driven by the Mac's own busy state; Mac
interrupts without a Linux signal; a 60 Hz kernel tick and a cheaper
timekeeping path on the 68030; and, on the Quadra, transparent translation
over all of the Mac's RAM.
