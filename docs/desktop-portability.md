# Quadra optimization and PowerPC portability

Keep the Quadra 610 as the performance baseline. Start checking shared code
on 32-bit big-endian PowerPC now. The only physical PPC test target is the
800 MHz Power Mac G4 Quicksilver. Keep Finder, controls and window management
in one source tree so a fix reaches both machines.

## How to add a fast path

1. Measure the operation on the Quadra. Record the workload, display mode,
   CPU, memory, build flags and timing before changing it. First try reducing
   the work in shared C.
2. Keep the C implementation as the reference. Give the operation one
   interface and specify alignment, bounds, aliasing, side effects and
   return values. Put CPU selection inside that operation. Keep callers
   independent of the instruction set.
3. Guard optional assembly with the target compiler's CPU macros and
   `!defined(DESK_FORCE_C)`. Preserve the 68030 baseline for the IIcx.
   A 68040-only instruction needs a separately selected build or a capability
   check. Start PPC with C. For future AltiVec code, isolate vector compiler
   flags and verify CPU support before calling it in a generic PPC build.
4. Run identical cases on each implementation. Compare results with an
   independently calculated expectation. Measure the new build on the
   physical machine before claiming a speedup. Include the C build as a
   control and record binary size and memory changes.

This switch covers optional desktop optimizations. Kernel trap handling,
MacBox register save/restore and ROM patches belong to their respective
CPU implementations. They remain enabled in a C desktop build.

## Worked example — indexed window polling

[The row synchronizer](../desktop/src/sync_row.h) takes a visible,
possibly unaligned span of two disjoint buffers. The caller initializes
both damage offsets to -1. A Mac can rewrite the source during a poll.
Capture each group once, compare and copy the captured values, and stay
inside the span. A later poll can catch a concurrent change.

The m68k MOVEM loop and the C loop process complete 16-byte groups.
Both share the four-byte and single-byte tail. A change in byte 17 of a
19-byte span marks only byte 17. In a 32-byte span the same change marks
bytes 16 through 31. Offsets are inclusive. Unchanged rows return zero
and leave both offsets at -1.

Run the host suite from the repository root with `make -C desktop test`.
It includes pixel, damage and guard-byte checks as well as a concurrent
writer test. For a CPU-specific check, run the following in the Linux
build environment with the m68k toolchain and the additional Debian
packages `gcc-powerpc-linux-gnu`, `libc6-dev-powerpc-cross` and `qemu-user`.

```sh
make -C desktop test-sync-cross OBJ=/tmp/desk-tests
```

This runs the standalone row test under user-mode QEMU for m68k assembly,
m68k forced C and PPC C. It exercises neither a PPC kernel nor G4 hardware.
It also runs MacBox's shadow screen test (`test_shadow_expand.c`, the
[lower screen depths](desktop.md#lower-screen-depths)) for m68k both ways.

## Compare two Quadra builds

Inside the existing m68k build container, use separate output trees.

```sh
make -C desktop all OBJ=/work/desk-obj OUT=/work/desk-bin
make -C desktop portable OBJ=/work/desk-obj
```

The normal binary is `/work/desk-bin/desk`. The reference binary is
`/work/desk-obj/portable/bin/desk`. The portable target always stages under
OBJ so it cannot replace the production desktop. Install each in a separate
test image at the same path. Follow the [Phase 2 procedure](phase2.md)
with the same display depth, MacBox snapshot and page tracking settings.
Compare repeated `deskperf 12` runs, pointer response and SimpleText
scrolling. Use QEMU for correctness and the Quadra for timing.

## Port milestones

- **Emulated desktop** — the [PowerPC build](powerpc.md) boots the shared
  desktop on QEMU mac99 with its own Linux image and object cache. Keep
  running the shared tests while optimizing for the Quadra. Retro68 builds
  classic guest programs.
- **Physical bring-up** — validate Open Firmware boot, video, USB and
  storage separately on the Quicksilver.
- **MacBox** — once the Quadra repeatedly boots, launches and restores
  SimpleText, recovers from a MacBox failure and shuts down cleanly, assess
  SheepShaver's native PPC path. Keep CPU state and snapshots specific to
  each backend. Validate native execution before promising compatibility.
