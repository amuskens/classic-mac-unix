# Measuring a MacBox with MacBench 4.0

Use the original Ziff-Davis MacBench 4.0 application and its matching
Results folder. Keep the software, license and data on the test machines.
The benchmark is not part of Copland or its disk builds.

## Older reference Macs

The same reader supports the original MacBench 2.0 Results files. Select
`--release 2.0` for the LC, IIci, LC III, LC 475 and Quadra 610 references.
It checks each file's model and release and rejects files from another
release. Scores entered manually must come from the selected version.

```sh
python3 tools/appmacs/macbench4.py --release 2.0 --references "$results2" run1 run2
```

Report a terminated run as incomplete. Repeating the run with a different
MacBench release gives a separate measurement with a different scale.

## Run a comparison

1. Use a real Mac and record its CPU, FPU, memory, display mode, system
   version and storage. The model Mac OS sees inside MacBox can differ
   from the physical machine. Check Linux `/proc/hardware` and
   `/proc/cpuinfo`. QEMU is useful for testing the workflow, but a score
   measured there describes the emulator on its host.
2. Expand the archive with both Mac forks intact. Launch the application
   from Finder. Allow at least 12 MB for the Mac, including room for
   the application's 9500 KB preferred partition and the System heap.
   Record the actual guest RAM. Keep the display depth and System version
   fixed across runs. Close other apps and let startup work finish.
3. Keep the application in front for the whole run. Use **Tests >
   Processor** and **Tests > Floating Point** individually. Avoid remote
   screen polling while the stopwatch runs. Record the displayed scores
   or save the results file. Record elapsed time separately if possible.
   MacBox delivers guest ticks through interrupts, which can fall behind
   under load. A score alone cannot verify the guest clock.
4. For repeatability restart the guest before each trial, then run at
   least three trials per configuration. Keep integrated windows,
   dedicated Spaces and native Mac OS in separate groups. A native run
   on the same hardware gives the best measure of MacBox overhead.

## Read the results

Pass the original Results directory and one or more result files for
**one** configuration. The directory must contain the supplied
`Quadra 900` and `Quadra 630` files. The helper also accepts pairs of
displayed Processor and Floating Point scores.

```sh
python3 tools/appmacs/macbench4.py --references "$results" run1 run2 run3
python3 tools/appmacs/macbench4.py --references "$results" --scores "$cpu" "$fpu"
python3 -B tools/appmacs/macbench4-test.py
```

The percentages divide the median by the corresponding reference score.
The reference systems differ in clock rate, memory and system software.
Neither is a native Quadra 610 baseline. Use the displayed values as is.
Only the AppleScript interface described in the Read Me returns numbers
scaled by 100.

The downloadable 4.0 archive lacks the standard graphics playback scripts.
Individual CopyBits tests can compare builds, but cannot supply the main
Graphics score. Likewise, a disk result includes the effects of the
overlay, filesystem and Linux cache. For desktop responsiveness, measure
input latency and time to redraw separately.
