# Testing the pending wake and Wi-Fi changes together

The original validation candidate combined main `6310bbf` with drafts #241 (Wi-Fi quiet
backoff), #246 (hrtimer tick clock), and #247 (poll/select overhead).
#247 was subsequently merged into main as `adbab7a`; the tested binaries
already contain those changes. That candidate kept the Quadra profile at 100 Hz. The separate 60 Hz draft #229 is
not included, so it does not confound the first comparison. Wi-Fi's
quiet ramp remains off by default.

The earlier poll and timer test sources lived only under ignored `out/`
directories. They are now `tools/speed/pollcheck.c` and `sleeplate.c`,
with a driver that builds them, boots a disposable QEMU guest, records
each result and fails if a command or check fails:

```sh
M68K_PROFILE=quadra BUILD_VOLUME=apple-linux-work-candidate scripts/build.sh
python3 tools/speed/wake-kernel-test.py \
  --kernel out/quadra-speed/vmlinux \
  --initrd out/quadra-speed/initramfs.cpio.gz
python3 tools/nettest/bluescsi-test.py \
  --kernel out/quadra-speed/vmlinux \
  --initrd out/quadra-speed/initramfs.cpio.gz \
  --disk /path/to/your/system753.dsk
```

For a portable build, use `out/vmlinux`, `out/initramfs.cpio.gz`, and
`--tick-ns 16666667` in the wake test. QEMU still emulates a 68040;
this does not exercise a physical 68030, its cache or its SCSI controller.

The wake test covers empty and readable descriptors, stack and allocated
poll/select tables, invalid descriptors, signal interruption and restart,
relative-slack switches, nice tasks, absolute and relative sleeps, and
forward/backward clock changes. The hrtimer tests run with the tick-clock
switch off and on. They change only the disposable guest's clock and
parameters. The Wi-Fi test uses the SG_IO mock and tests its switches,
poll counts, association, DHCP and the desktop controls.

Validation on 30 December 2026:

- The combined Quadra kernel builds as `qfbf277d6`; the portable kernel
  builds as `p1f51d8a2`.
- `make -C tools/speed test` passes.
- Both profiles pass the wake test (100 Hz Quadra, 60 Hz portable):
  51 poll/select checks, all six timer
  phase scans with no early expiry, forward/backward clock tests with
  both switch settings, and no kernel oops.
- The Mac personality exception-table check finds all 36 required
  entries (16 MOVES loads and 10 stores) in both kernels, with no missing
  entry. All ten portable stores have the required following NOP.
- All 36 BlueSCSI mock checks pass on the combined build. In the test's
  five-second window the worker made 13 reads with the busy ramp, 25
  with linear backoff, and 10 with the `200 any` switch. These are QEMU
  counts, not real-card timings or measured user-visible latency.

These are functional results, not a measured hardware speedup. Before
merging the runtime changes as performance improvements, run an
interleaved comparison on the Quadra, with a known working kernel kept
in Penguin's boot volume and an agreed recovery path. Measure wake cost
with the hrtimer switch off/on, then compare against the new main
baseline. Validate Wi-Fi reply latency before enabling the quiet ramp.
Keep the IIcx on the portable profile and validate its boot, Bluebox,
display, input, and networking before collecting performance results.

The update client (#202), diagnostics (#230/#232), and whole-cache
BlockMove experiment (#233) are not part of this candidate.

## Integrated build after the draft review

The integrated build includes the 60 Hz Quadra default (#229), the
BlockMove whole-cache behavior with a ranged comparison switch (#233),
and the update client (#202). The diagnostic histogram patch (#230) is
archived outside the kernel build series, so normal kernels do not count
trap words. Wi-Fi quiet backoff remains off by default. `M68K_HZ=100`
still builds a 100 Hz comparison kernel.

The 30 December integration builds are Quadra `q90ce2bd2` and portable
`p68bb9d9e`, both at 60 Hz. Both pass the poll/select and timer suite and
the 36-entry exception-table check; all ten portable stores have the
required following NOP. The C and assembly personality suites pass on
both. One initial portable run failed the post-child tick-delivery
assertion; two subsequent runs pass. The same assertion failed in the
historical 100 Hz Quadra `q5c5b5a53` log before this integration. Its cause
has not been fixed; retain it as an intermittent test concern rather
than hiding the failed run.

Bluebox reaches ready on both profiles. Quadra checks also pass with
`MACBOX_BLOCKMOVE_FLUSH=range` (flags `1ff`), `MACBOX_KFLUSH=0` (flags
`bf`), and the new userland on the older `q9a70c6cf` kernel with the range
switch (flags `ff`, retaining FPUIDLE while dropping unsupported
BMRANGE). A host check of the actual enable logic covers all optional
flag combinations, the 68030 KFLUSH rejection and cache-permission
fallback.

The reconciled Wi-Fi measurement harness passes six host regression
groups, 12 command-generation checks and 11 QEMU protocol checks. Its
Wi-Fi arms require late snapshots, and all A/B arms use that same order.

These are build and emulator checks. No new kernel was installed on the
physical machines in this integration session. The hardware comparisons
and recovery requirements above still apply, especially real 68030
behavior and Graphics/input latency at 60 Hz.
