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

## December 31: fresh guest and HFS diagnosis

The monitor-connected reboot returned to the same `q90ce2bd2` build, but
Mac OS again supplied a 32 by 32 screen at `0x76b0`. Linux rejected that
address inside its kernel image, `/proc/fb` was empty, and `/dev/fb0` was
absent. The physical display was not restored. After the controller Mac's
software update, the Quadra reconnected with that same boot and MacBox
PID 253, a 6 MB guest using `box501-db0707dead1abfd6` and its persistent
`system.delta`. No new kernel or MacBox binary was deployed for these tests.

A Disk-and-Math diagnostic selected the inspected **Copland System root**
and completed both tests: Disk 3.237 and Math 14.052, one iteration each.
CPU and Graphics were unchecked, so this is not a full rating.

`HFSProbe` then ran in that same process and overlay. It reported volume
reference -1, driver reference -63, filesystem ID 0, attributes `0040`,
and 59,278 free allocation blocks of 3,584 bytes. Speedometer's temporary
file was absent (`GetFInfo` returned -43). For the probe's separate owned
file, Create, Open, contiguous allocation, Close and Delete all returned
zero. The 1 MiB allocation rounded to 1,050,112 bytes. Fallback allocation
was not needed. The visible probe window was clipped in the integrated
desktop. An early low-memory mailbox read did not contain its magic;
its complete report was later recovered through a read-only search of the
same guest's memory. The initial read may have preceded application startup;
no mailbox context-switching defect was established.

The next fresh full warm-up completed all four tests, with one iteration
per component and a new overall rating:

| Condition | CPU | Graphics | Disk | Math | Overall |
|---|---:|---:|---:|---:|---:|
| Headless HFS full warm-up | 0.799 | 0.916 | 3.576 | 13.909 | 1.122 |

The same process/start time and 14.4 seconds of new user CPU time were
recorded around this warm-up. Across 302.395 seconds, guest Ticks advanced
at 60.1564/s and heartbeat at 60.1498/s. Monotonic and realtime elapsed
values agreed exactly to the logged millisecond; the correct MacBox
Microseconds trap received 32 calls. A separate isolated host-clock check
measured 120.350 seconds against a client latency bracket of
120.0021–121.1154 seconds, a target/client ratio of 0.99368–1.00290.

These observations exclude a permanent inability to allocate the HFS test
file in this guest. They do not identify the earlier failure's cause:
there was a clean guest exit and reboot before this successful diagnostic,
and the earlier failing file-operation state was not captured. The result
is a single headless warm-up, not a five-run series or a matched native
physical-display comparison.

The first following counted attempt failed again: CPU 0.802, Graphics
0.899 and Math 14.015 each completed one iteration, but Disk recorded
0 with zero iterations. The displayed overall 1.122 was retained from
the warm-up. The driver rejected it and stopped the series; there were
no valid counted runs at that point.

A probe launched immediately afterward in the same guest again found no
existing benchmark temporary file and succeeded at all its owned-file
operations. The absence of that file does not distinguish an early
setup failure from cleanup after a later error. Read-only inspection
while Speedometer's own modal dialog was active confirmed its saved
Standard File reply: accepted, volume -1, and the expected 13-byte
filename. The known constant filename separately validated the A5-relative
address interpretation. Sampling CurrentA5 while another application is
active is insufficient; an earlier idle-context read returned unrelated
zero-filled data and was discarded.

Inspection of the application's `RunTests` code found an earlier possible
skip: it allocates a 64 KiB handle before the CPU and Graphics stages;
Disk is skipped if that handle register is null. A read-only heap capture
after the failure walked coherently through 496 blocks to the zone limit.
Its free-block sum matched the zone's 935,168-byte free count, and its
largest free block was 927,216 bytes. There was no allocated block with a
64 KiB payload. This does not establish that the earlier allocation
failed: the snapshot was later, and the handle can also be disposed
normally. No out-of-memory or register-clobber cause has been proved.
The requested-iteration words were all one when subsequently inspected
in the reopened dialog; the original pre-run screenshot also showed one
for every field. Exact allocation and File Manager return values during
a failing attempt remain the needed discriminator.
