# Historical kernel diagnostics

These patches are research records, not part of `patches/kernel/` and not
applied by the build. Their base commits and assumptions matter.

`0236-aline-hist-54213d3.patch` targets main `54213d3`, before the separate
Line-A kernel entry. It counts trap words unconditionally, adding work to
every A-line trap and 16 KB of counters. Do not copy it into the current
build series without porting and validating both the assembly and C paths.
Its original motivation in the patch header was superseded by the findings
in `docs/quadra-speed.md`: most CPU-test trap traffic came from surrounding
dialogs, not the measured computation.

`tools/speed/aline-hist.py` can still compare saved dumps, including
32-bit counter wrap and reset warnings. Kernel timing from an instrumented
run is not comparable to an uninstrumented performance baseline.
