# Quadra full Performance Rating validation

The December 30 overnight target is Speedometer 4.02 **overall Performance
Rating**, at least 0.801: 90% of the owner's supplied native reference of
0.89. This is separate from the CPU-only series in [quadra-speed.md](quadra-speed.md).
That page also contains a native CPU score of 0.89; the equal numbers do
not establish that they measure the same thing.

## Conditions

The integrated deployment uses kernel `q90ce2bd2`, userland `3bc83b1`, and
the boot hook `af51faa` (integration `b8240d2`). The Quadra 610 runs a
6 MB MacBox with a 68040 and FPU, 60 Hz Linux tick, 8-bit 640 by 480 desktop,
and the merged default fast paths. The current boot has no Linux frame
buffer: the desktop uses memory and Remote Access. These results therefore
do not establish performance with the physical display. Native comparison
also requires matching the owner's OS, display, memory, and disk settings.

Speedometer's Performance Rating dialog must have CPU, Graphics, Disk,
and Math selected, each with one iteration. The disk is **Copland System**,
the normal `appbase.dsk` disk with its copy-on-write layer. The initial
dialog defaults to Unix because the application was opened from the shared
folder; select Copland System explicitly. Record all five displayed
figures, including the overall rating. A missing subtest, Disk zero, or
zero iterations makes a run invalid even if an old overall rating remains.

## Measurement protocol

1. Record the kernel, MacBox command line and startup log. There must be
   just one MacBox. Save the four checked tests and selected disk as images.
2. Compare Linux uptime with client monotonic time through one SSH command,
   using `tools/speed/host-clock.py CTL quadra --seconds 120`. Stop screen
   transfers and other SSH traffic. Its lower and upper elapsed-time bounds
   account for request/response latency; an interval that merely includes
   1.0 but is very wide is not a precise clock validation.
3. Use `tools/appmacs/clock-probe.sh` outside counted tests to check guest
   Ticks, monotonic versus realtime, and the guest Microseconds trap.
   A warm-up bracket should show increasing Microseconds calls and normal
   tick progress. Signal dumps must not occur in a counted timed test.
4. Run one full warm-up. Sync before opening a counted run, let writeback
   settle, and then repeat five complete full ratings with the same disk,
   iteration counts and window state. Do not mix CPU-only scores into this
   series, and do not minimise the window for the Graphics tests.
5. Send the drive dialog's OK, then leave the machine alone for the full
   timed interval. No SSH command, screenshot, sampler, signal dump or
   another MacBox may compete with the counted run. Keep timing marks and
   CPU counters immediately before the final Return and after the wait,
   both outside the timed interval. Keep earlier setup accounting separate:
   opening the dialogs can consume several seconds of CPU by itself.
6. Save each completed result screen and the subtest values. Report all
   attempts, with reasons for invalid attempts, and the median and range
   of five valid overall ratings. The comparison to the owner's supplied
   baseline is distinct from a new, matched native benchmark.

For slow links, `RFB_BPP=8` in `tools/speed/rfb.py` transfers RGB332 pixels
instead of BGRX. This reduces bytes by four and preserves black and white
score glyphs. It changes only the client transfer format, not the desktop
or MacBox display depth. Even the smaller captures belong outside timed
tests.

## Existing evidence

The December 28 run on `38f975c` reported an overall 1.005, CPU 0.699,
Graphics 0.879, Disk 2.714 and Math 12.341. Another attempt had Disk zero
and no valid overall rating. The old successful result suggests measuring
the current complete suite before choosing further optimisations; it does
not replace five runs of the current deployment and matched settings.

## December 30 diagnostics

The isolated 120-second Linux uptime check returned 121.06 seconds against
a client latency bracket of 120.006–122.561 seconds (target/client ratio
0.98775–1.00879). A 301.133-second guest clock bracket across the first
full attempt measured Ticks at 60.16/s, heartbeat at 60.15/s and Linux
interrupts at 60.08/s. Monotonic and realtime differed by 1 ms. The guest
used MacBox's Microseconds trap, with 32 calls, and personality flags `ff`.

| Attempt | Disk | CPU | Graphics | Disk score | Math | Displayed overall |
|---|---|---:|---:|---:|---:|---:|
| Initial full warm-up | Copland System root | 0.783 | 0.898 | 0 / 0 iterations | 14.034 | 0 |
| Disk-only diagnostic | Unix root | previous | previous | 2.772 / 1 iteration | previous | 1.082 |
| Fresh full retry, keyboard confirmation | Copland System root | 0.784 | 0.909 | 0 / 0 iterations | 13.682 | 1.082 |

Both HFS attempts are invalid. The Unix diagnostic combines subtests from
different attempts. The second HFS attempt retained that old overall
value despite Disk failing. None establishes a fresh full rating.

The second HFS Standard File reply was accepted (`sfGood=1`), with volume
reference -1 and the expected temporary filename. The active copy-on-write
layer's HFS MDB had 59,278 free blocks of 3,584 bytes and no hardware or
software volume lock flags. The base image's MDB alone is insufficient:
sector 2 is present in the active layer's bitmap. File-operation diagnosis
remains necessary. Unix storage also differs from native HFS semantics.

`score-read.py --all` reports field completeness only. Positive fields do
not prove a fresh full test. `speedometer-rating.py` additionally requires
all four tests checked, the inspected disk label and OK button, completion
alert, one iteration per subtest, the same MacBox process, and new CPU time.
It refuses to overwrite existing run artifacts. The HFS failures and the
headless display mean no five-run acceptance series is established yet.

Snapshot SSH commands have a 45-second bound; an unsuccessful snapshot
leaves the attempt incomplete with its error in the JSON record. The
pre-Return snapshot is deliberately later than the CPU-only harness's
default snapshot. Compare runs using the same full-rating protocol.
