# macbox speed on a 68030

Goal: make System 7 under macbox usable on the minimum spec (SE/30, IIcx,
LC II: 16 MHz 68030). Everything the macbox costs on top of native Mac OS is
in traps: every Toolbox call (A-line), every interrupt mask change
(privileged SR instructions), and every Basilisk emulator call (EMUL_OP,
`$71xx`). This document measures where the traps are, then cuts their cost in
three places, each switchable off:

| what | where | switch |
|---|---|---|
| assembly fast path for A-line and the common SR instructions, before `SAVE_ALL_INT` | kernel, `patches/kernel/0070-*` (`M68K_MACOS_F_FASTASM`) | `MACBOX_KASM=0` |
| EMUL_OPs sent by the kernel straight to a user-mode entry, no signal | kernel, `patches/kernel/0071-*` (`M68K_MACOS_F_EMULOP`) | `MACBOX_KEMULOP=0` |
| paravirtual SR: the hottest ROM interrupt-masking sequences rewritten at startup into user-mode code on the virtual SR | macbox, `macbox/basilisk/pvsr_macbox.cpp`, `pvsr_sites.h` | `MACBOX_PVSR=0` |

Measurement aids: `MACBOX_PROFILE=1` (a per-site histogram of every trap,
dumped on SIGUSR2 to `/var/log/macbox.prof.N`; it forces the SIGILL path so
that it sees everything), `tools/speed/profile.py` (reads the dumps),
`tools/speed/trapload.sh` (TrapLoad with a chosen kernel, initramfs, icount
and `MACBOX_*` words), and `personality_test --asm` (per-trap costs and the
correctness checks for all three paths).

The `MACBOX_*` switches are environment variables of macbox. On the kernel
command line, unknown `NAME=value` words become init's environment, so
`macbox MACBOX_PVSR=0` on the QEMU/Penguin command line reaches macbox
through `/usr/sbin/macbox-start` (that is how `tools/speed/trapload.sh` uses them).


## 1. How it was measured

There is no 68030 in QEMU: `qemu-system-m68k -M q800 -cpu m68030` stops with
"Invalid CPU model: m68030 / The only valid type is: m68040" (the q800 board
accepts only the 68040; QEMU's m68k target has no 68030 PMMU either, so a
Linux 030 kernel could not run on it anyway). The numbers here therefore come
from two places:

- **QEMU q800 with `-icount`** (`scripts/qemu-test.py --icount N`): guest
  time = instructions x 2^N ns, independent of host load. Shift 6 = 15.6 MIPS,
  shift 8 = 3.9 MIPS (68030 class: a 16 MHz 68030 runs 2-4 MIPS). icount
  counts instructions, not cycles: exception processing, MOVES, cache misses
  and wait states of a real 68030 are not in it. Section 5 has real 68030 timings
  per trap from Snow.
- **Snow (SE/30, a real 68030 + 68882 model)**: macbox itself cannot run
  there (an 8 MB SE/30 leaves Linux about 4.2 MB, the Mac needs 4 MB more;
  the IIcx model needs a video card ROM that we do not have, and Snow has no
  bigger 030 machine). `personality_test` does run there, which gives real
  68030 timings for each trap path and forces a fault on each user access of
  the new assembly path on a 68030 (section 5).

Tools:

- `personality_test N` (in the initramfs) runs every check on the C path and
  again with `--asm` (F_FASTASM + F_EMULOP), and times N traps of each kind:
  slow path (SIGILL), C fast path, assembly fast path.
- `tools/speed/trapload.sh OUT [MACBOX_*=...]` boots QEMU with
  `out/trapload/sys-load.dsk` (TrapLoad in Startup Items: 6 rounds x 4000
  iterations, each about 24 A-line traps and 4.4 SR instructions, see
  docs/kernel-personality.md section 10), prints "macbox start -> TrapLoad
  launch" (boot to the Finder plus an application launch) and the rounds'
  guest time, macbox CPU time and the trap counters. `KERNEL=`, `INITRD=`,
  `ICOUNT=` choose the rest.
- `MACBOX_PROFILE=1` + `tools/speed/profile.py out/.../serial.log
  --rom-base 02000000`: where the traps are, by kind and by site.

## 2. Where the traps are (profile)

`MACBOX_PROFILE=1`, the whole TrapLoad run from macbox start (boot, Finder,
TrapLoad, 24,000 iterations; `out/r/b1-prof/serial.log`):

| kind | count | sites | notes |
|---|---|---|---|
| A-line | 654,111 | 4,891 | spread over the application, System and ROM; the top 40 sites are the TrapLoad loop itself |
| SR instructions | 160,730 | 184 | 4 ROM sites are 60%, 25 sites 95% |
| EMUL_OP (`$71xx`) | 39,371 | 31 | 59% is `$7129` (the 60 Hz interrupt, ROM+0a29a), 30% `$7130` |
| CPUSHA (BlockMove's cache flush) | 29,271 | 1 | ROM+85032 |
| RTE | 23,285 | 2 | all at ROM+09b88: the interrupt return. **No RTE from the A-trap dispatcher** |

Two findings change the plan in docs/kernel-personality.md section 6:

1. The Quadra ROM's A-trap dispatcher (vector 10 -> ROM+0x99b0) returns with
   RTS/RTD, not RTE: a Toolbox call is already one kernel entry, not two.
   Patching the dispatcher would gain nothing; the A-line entry itself has to
   get cheaper (section 3.1).
2. SR traffic is concentrated: a handful of ROM critical sections (the VBL /
   deferred-task queue at $14A, Enqueue/Dequeue, the interrupt dispatcher's
   `MOVE #$2000,SR`) are most of it. That makes a small hand-checked
   whitelist worthwhile (section 3.3). The rest (12% at three System sites in
   RAM, `0003ca80`, `00095822`, ...) is System code loaded from resources.

## 3. The three changes

### 3.1 Assembly fast path (kernel, F_FASTASM, patch 0070)

`mactrap` (entry.S) now starts with a check for a user-mode trap of a task
with `M68K_MACOS_F_FASTASM` (since patch 0237, Line-A enters at its own
`mac_aline`: "A Line-A entry of its own" below). It saves eight registers (no `SAVE_ALL_INT`, no
switch stack, no C call), reads the vcpu word (virtual SR : pending) with one
`moves.l`, and handles:

- Line-A: push the format $0 frame {SR, PC, $0028} on the guest stack, PC =
  vbr[10];
- privilege violations of `MOVE SR,-(SP)`, `MOVE (SP)+,SR`, `ORI.W #,SR`,
  `ANDI.W #,SR`, `MOVE #,SR`.

It only takes the common case: virtual S set, no virtual or real trace, a new
SR that keeps S, and no pending interrupt above the (new) mask. Everything
else, and any fault on a user access (exception-table entries), restores the
registers and continues into the unchanged C path, which handles it exactly
as before (delivers the interrupt, switches stacks, declines to SIGILL). The
commit order is the C path's: the vcpu SR word first, then CCR, USP and PC.
Counters are updated after the commit; a fault there only skips the count.
Before returning it checks the thread flags like `ret_from_exception`
(signals, reschedule) and goes the normal way if anything is set.

Exception table: every `moves` load has an entry, and every `moves` store has
two, one for itself and one for the instruction after it, as the kernel's own
`__put_user_asm` does. A 68040 completes stores through its write-back
buffers, and a store that fails there may be reported with the PC of the next
instruction (`access_error040`, `do_040writebacks`); without the second entry
such a fault would be an oops in `mactrap` (the first version of 0070 lacked
them: found in review). The next instruction has not run yet, so the fixup
sees the same registers either way. QEMU and Snow both report the fault at
the store itself, so this case cannot be forced in an emulator;
`tools/speed/check-mactrap-extable.py out/vmlinux` checks the table of a
built kernel instead (every load: 1 entry, every store: 2, all fixups inside
`mactrap`). On the current kernel: 9 loads, 8 stores, 24 entries, none
missing (`out/r/extable-011a323.log`); on the old one it reports the 7
missing entries. Real 68040 hardware (the Quadra 610) has not run it yet.

Traps taken in supervisor mode (a kernel `BUG()` on the illegal-instruction
vector, which 0071 points at `mactrap`) go from `mactrap`'s first test
straight to `trap`, the handler they had before.

On a vcpu block that is read-only or partly unmapped (only a broken process
can have one), the two paths may end differently: the assembly path neither
writes back an unchanged virtual SR (A-line) nor reads `vbr`/`alt_sp` for an
SR instruction, so it can complete a trap where `mac_fast()` raises SIGSEGV
or declines to SIGILL. `personality_test` checks both outcomes.

Per trap, at 15.6 MIPS (`personality_test 2000`, `out/r/pt3/serial.log`):

| | C path (0001) | assembly (0070) | instructions (C -> asm) |
|---|---|---|---|
| A-line, handler returns with RTS | 14.5 µs | 4.3 µs | 227 -> 67 |
| A-line + RTE (RTE stays in C) | 28.7 µs | 20.7 µs | 448 -> 323 |
| SR instruction (ORI/ANDI) | 14.0 µs | 5.0 µs | 219 -> 78 |
| `MOVE SR,-(SP); ORI #$700,SR; MOVE (SP)+,SR` | 46.1 µs | 13.1 µs | 720 -> 205 |
| SIGILL path, for comparison | 340-470 µs | | 5,300-7,300 |

### 3.2 EMUL_OPs without a signal (kernel, F_EMULOP, patch 0071)

Basilisk's emulator calls (`$71xx`: disk and serial I/O, the 60 Hz tick,
BlockMove patches, ...) were full SIGILLs. With F_EMULOP, an illegal
instruction whose opcode is `$71xx`, at a PC inside the
`PR_M68K_MACOS_TRAPS` range (Mac RAM + ROM), in virtual supervisor mode, is
reflected by the assembly path: the address of the opcode is pushed on the
guest stack and the PC set to `vcpu.emulop_entry` (two new vcpu fields after
`n_trap`: `n_emulop`, `emulop_entry`). macbox's `EmulOpEntry`
(asm_support.S) builds the same `M68kRegisters` frame the SIGILL handler
built and falls into the existing `EmulOpTrampoline`, so `EmulOp()` sees no
difference. Everything else illegal (other opcodes, outside the range, entry
0 or odd, virtual user mode, unwritable stack) goes to `trap_c()` and SIGILL
as before; `VEC_ILLEGAL` now points at `mactrap` only if it was `trap`.

| | SIGILL | F_EMULOP |
|---|---|---|
| EMUL_OP `$7123` round trip (`personality_test`, 15.6 MIPS) | 343 µs (~5,360 instructions) | 4.0 µs (~62) |

The new remote-Toolbox EMUL_OPs (`$71E8-$71EC`, another stream) use the same
`$71xx` path and need nothing extra.

### 3.3 Paravirtual SR in the ROM (macbox, MACBOX_PVSR)

`pvsr_macbox.cpp` runs once after `InitAll()` (after Basilisk's own ROM
patches). For each entry of `pvsr_sites.h` (ROM offset, window length,
expected words) it

1. checks that the ROM has exactly those words (another ROM version, or a
   Basilisk patch on top, makes the site skip);
2. checks that no **PC-relative** branch in the ROM lands inside the window
   (every even offset decoded as Bcc/BRA/BSR/DBcc and JMP/JSR/LEA/PEA
   (d16,PC)); what this does not see is listed below;
3. emits a trampoline into a 64 KB mapping at ROM + 1 MB (fixed address, so
   identical in every macbox with the same RAM size): the privileged
   instructions become user-mode code on `macbox_vcpu.sr`, the copyable
   instructions between them (a short whitelist, none PC-relative) are
   copied, and a final JMP returns after the window (or the window's RTS
   ends it);
4. replaces the window with `JMP tramp.L`, then `ILLEGAL` ($4AFC) words up to
   the window's end (never executed on the normal path; a stray entry there
   becomes an illegal-instruction exception instead of running on).

The trampolines keep the semantics of the real instruction:

- `MOVE SR,-(SP)` pushes virtual system byte : live CCR; `ORI #$700,SR` is
  one read-modify-write of the virtual SR (a host signal sees the old or the
  new mask, never a torn one); CCR results are as on the CPU.
- Lowering the mask (`MOVE (SP)+,SR`, `ANDI`, `MOVE #,SR`, `MOVE Dn,SR`)
  writes the new mask first and then tests `vcpu.pending`. If any level is
  pending the trampoline executes the original privileged instruction, so
  the kernel (or the SIGILL path) delivers the interrupt exactly where the
  CPU would. An interrupt raised after the test is delivered by macbox's
  SIGUSR1 handler, which sees the lowered mask; `mac_deliver` accepts a PC
  in the trampoline area for that.
- Virtual user mode, a new SR without S, with T or M: the original
  instruction (kernel path) instead.
- Trampolines use only the guest stack (one word below SP, like the CPU's
  own push) and no registers.

The whitelist (`pvsr_sites.h`, 14 windows, all executed in place in the ROM)
came from the profile and a disassembly; each window was checked by hand for
instruction boundaries. Two candidates are listed only as comments: ROM+a41e
fails check 2, and ROM+a3e4 lies in code that Basilisk's own ROM patches
replace (EMUL_OP `$7123` at a3e2), so its bytes differ at run time (check 1
caught that in the first macbox runs: "14 ROM sites (1 skipped)").
`MACBOX_PVSR_DEBUG=1` lists every site and its trampoline; skipped sites are
always logged with the reason.

**What the branch scan does not cover, and why the 14 windows are taken as
safe.** A jump into a window's interior would run the patched bytes: at +2
or +4 the JMP's address words (`$0210` is `ANDI.B #,(A0)`: silent memory
corruption), from +6 on an `ILLEGAL`. The ROM scan in step 2 finds only
PC-relative branches inside the ROM. It does not see

- absolute jumps or calls into the ROM (`JMP/JSR abs.L`, or addresses
  computed from `ROMBase` at run time), in particular System 7 patches that
  call or jump back into ROM code;
- PC-indexed jump tables and the ROM's own offset tables;
- the OS and Toolbox trap dispatch tables (`$400`, `$E00`);
- System code in RAM.

What covers them, in part:

- `PvsrAfterStartup()` runs once at the end of startup (Basilisk's
  `PatchAfterStartup()`, the first Sony accRun, after the System and its
  extensions have installed their patches). It scans low memory (both trap
  tables) and the System heap for any 32-bit word, at any even address, that
  holds the address of a window's interior, and puts the original ROM bytes
  back at such a window (logged). Every macbox run so far scanned about 1.1 MB
  and found no such pointer (`out/r/b6-all`, `out/r/soak2`); the restore path
  was exercised with the test hook `MACBOX_PVSR_FAKEPTR=b41e`
  (`out/r/b6-fake`: the window restored, its SR traps back on the kernel path,
  TrapLoad completed, `glitches 0`).
- By construction: each window is an interrupt-masking sequence
  (`MOVE SR,-(SP); ORI #$700,SR`, or the matching restore and its RTS).
  Entering one after its first instruction would skip saving or masking the
  SR, which is a bug in the original code as well, so callers enter at the
  start. A hand disassembly of all 14 (by the builder, repeated by the
  reviewer) found the code before each window falling through to its start,
  and the four that are branch or call targets (Enqueue exit ROM+9950,
  ROM+b596, ROM+b5d8, ROM+b616) targeted at their first instruction.

Not covered: a jump into a window before the end of startup, or through an
address that is computed rather than stored; System versions other than
7.5.3 (the site list is keyed on the ROM's bytes, not on the System); and
code loaded later into an application heap. A ROM other than F1ACAD13 fails
check 1 and patches nothing. `MACBOX_PVSR=0` turns all of it off. System code in RAM is not patched:
it is loaded from resources (and may be moved or purged), and its three hot
sites are 12% of the SR traffic; a CheckLoad-time patch would be the way, see
section 7.

Effect on the SR traps: 174,216 -> 65,560 per TrapLoad run (-62%).

**The 60 Hz handler's EMUL_OP, by JSR.** One more window, outside
`pvsr_sites.h`: Basilisk's `patch_rom_32` writes `NOP; NOP; EMUL_OP_IRQ`
($7129) at ROM+a296, so every 60 Hz interrupt took a kernel entry (the
personality's EMUL_OP path, `M68K_MACOS_F_EMULOP`) only to come back to
`EmulOpEntry` in user mode. `pv_install_irq_call()` replaces those six
bytes with `JSR stub.L`; the stub, in the trampoline area (so the ROM holds
no address of macbox's code and the snapshot's PVSR CRC covers it), is
`JMP EmulOpIrqEntry.L` (`asm_support.S`). The JSR pushes ROM+a29c, the PC
after the EMUL_OP, and `EmulOpIrqEntry` builds the same register block as
`EmulOpEntry` (same saved A7, same saved virtual SR below it), so `EmulOp()`
and the `TST.L D0; BEQ.S` after it see what they saw before. The same
checks apply (exact bytes, no branch into the window, the after-startup
pointer scan, which puts the original bytes back). `macbox_irq_jsr` counts
the calls; the SIGUSR2 sample prints it with its rate ("60 Hz EMUL_OP_IRQ
by JSR"), one per level-1 interrupt the Mac takes, so it follows the
kernel's `irq` count rather than Ticks: one interrupt can carry several
elapsed periods. The kernel's `emulop` counter drops by the same amount.
In QEMU (q800, quadra build, Bluebox idle at the Finder, 30 s between two
samples): with the JSR, Ticks 60.16/s, JSR 54.5/s, kernel irq 54/s,
kernel emulop 68/s; with `MACBOX_PVSR_IRQ=0`, Ticks 60.11/s, kernel irq
58/s, kernel emulop 127/s. `MACBOX_PVSR_IRQ=0` keeps the EMUL_OP;
`MACBOX_PVSR=0` turns it off with the rest. Estimated gain on the Quadra
610: one kernel entry and exit per interrupt, about 380 cycles, 0.08-0.1%
of the CPU; not measured on a real Mac.

## 4. Results: TrapLoad, boot to Finder + application launch

All with `out/vmlinux` = 0001 + 0002 + 0070 + 0071 except "base" (main's kernel,
`out/base/vmlinux`), same initramfs, `tools/speed/trapload.sh`.

**icount 6 (15.6 MIPS)**, logs `out/r/b1-base`, `out/r/b2-*`:

| config | switches | start -> TrapLoad launched | rounds (guest s) | macbox CPU user / sys | SR traps (whole run) |
|---|---|---|---|---|---|
| base kernel (main) | `MACBOX_PVSR=0` | 19.3 s | 39.9 s | 22.45 / 12.03 s | 173,609 |
| new kernel, C path | `MACBOX_KASM=0 MACBOX_PVSR=0` | 20.5 s | 42.4 s | 23.13 / 12.64 s | 174,216 |
| + assembly path | `MACBOX_KEMULOP=0 MACBOX_PVSR=0` | 18.0 s | 31.5 s | 22.06 / 4.60 s | 172,731 |
| + EMUL_OPs in kernel | `MACBOX_PVSR=0` | 11.6 s | 30.3 s | 22.10 / 3.89 s | 171,598 |
| + paravirtual SR (**all, default**) | (none) | **11.5 s** | **30.3 s** | 22.01 / **3.31 s** | **65,560** |
| paravirtual SR only, main kernel | `MACBOX_PVSR=1` | 20.4 s | 39.9 s | 22.39 / 11.50 s | 68,454 |

**icount 8 (3.9 MIPS, 68030 class)**, logs `out/r/b2i8-*`:

| config | start -> TrapLoad launched | rounds (guest s) | macbox CPU user / sys |
|---|---|---|---|
| base kernel, `MACBOX_PVSR=0` | 159.5 s | 380.8 s | 151.5 / 78.9 s |
| all (default) | **74.6 s** (2.1x) | **250.5 s** (1.52x) | 131.2 / **20.4 s** |

Reading them:

- System time drops 3.6x (12.0 -> 3.3 s at icount 6, 78.9 -> 20.4 s at
  icount 8). User time is the Mac code itself and stays.
- Boot to the Finder plus launching an application is 1.7x faster at
  15.6 MIPS and 2.1x at 3.9 MIPS; that is mostly the EMUL_OPs (disk I/O and
  the tick were SIGILLs, each ~5,000 instructions).
- The paravirtual SR sites remove 62% of the SR traps but hardly show in
  QEMU time once the kernel path is in assembly (~78 instructions per trap).
  On a real 68030 they are worth more (section 5).
- Repeat runs scatter by about 5% (base vs C-path rows: the same code). A
  second default run (`out/r/b4-all`) gave 11.6 s, 30.3 s, 22.05 / 3.32 s,
  65,579.

## 5. Real 68030 numbers (Snow SE/30)

`personality_test 300` booted as init on an emulated **8 MB SE/30** in Snow
(68030 + 68882 at 15.67 MHz; kernel: `CPU: 68030, MMU: 68030, FPU: 68882`),
same kernel and initramfs as above (0001 + 0002 + 0070 + 0071), root file
system on a second SCSI disk (docs/se30-boot.md). Both paths pass all
checks on the 68030 as well, including the forced faults on each user access
(section 6), which go through the assembly path's exception-table fixups on
the 68030's bus error frames (`out/r/snow-se30/serial-a.log`; repeated with
the fixed kernel and the fault tests, from commit 011a323/b165a69:
`out/r/snow2-se30/serial-a.log`: per-trap times equal or up to 10% lower,
within Snow's run-to-run spread; the table keeps the first run; recipe in
section 7):

| per trap, 68030 @ 15.67 MHz | SIGILL path | C fast path (0001) | assembly (0070/0071) |
|---|---|---|---|
| A-line, RTS return | 3,532 µs | 205.4 µs | **54.0 µs** (3.8x) |
| A-line + RTE (RTE on the C path) | | 392.3 µs | 274.9 µs |
| SR instruction (ORI/ANDI) | 3,540 µs | 187.7 µs | **47.8 µs** (3.9x) |
| `MOVE SR,-(SP); ORI; MOVE (SP)+,SR` | 10,717 µs | 631.1 µs | **145.3 µs** (4.3x) |
| EMUL_OP `$7123` | 3,542 µs | (SIGILL) | **50.3 µs** (70x) |

The 68030 is much slower per instruction than the icount model assumed: the
C path's ~220 instructions take ~3,200 clocks (about 14 clocks each: MOVES,
`moveml`, the 256-byte I-cache missing on every entry, the SE/30's slow
RAM), and a SIGILL costs 3.5 ms (55,000 clocks; the signal frame includes
the 68882 state). The assembly path is ~850 clocks per trap, of which the
exception and RTE are about 50.

Applied to one TrapLoad run (about 660k A-line traps, 174k -> 66k SR traps
plus 108k SR instructions in trampolines, about 19.5k EMUL_OPs, from the
QEMU counters; trampoline cost estimated at ~9 instructions x 12 clocks =
7 µs):

| trap overhead on a 15.67 MHz 68030 | before (main) | after (default) |
|---|---|---|
| A-line | 660k x 205 µs = 135 s | 660k x 54 µs = 36 s |
| SR | 174k x 188 µs = 33 s | 66k x 48 µs + 108k x 7 µs = 4 s |
| EMUL_OP | 19.5k x 3.54 ms = 69 s | 19.5k x 50 µs = 1 s |
| **total** | **~237 s** | **~41 s** (5.8x less) |

The Mac code itself (about 344M instructions per run, from the icount user
time) is another ~200-260 s on such a machine at 9-12 clocks per
instruction, so TrapLoad as a whole should be about 1.7-2x faster on a
68030, with trap overhead going from about half the CPU to about 15%.

At desktop rates the gain is larger, because there the EMUL_OPs dominate.
The 11-minute idle soak (section 6) ran at about 470 A-line, 360 SR and
136 EMUL_OPs per second (the 60 Hz tick is an EMUL_OP), with the
paravirtual sites already on. With the Snow costs that is
470 x 54 + 360 x 48 + 136 x 50 µs = ~50 ms per second, 5% of a 68030; the
same counts on main's paths cost 470 x 205 + 360 x 188 + 136 x 3,540 µs =
~650 ms per second, two thirds of the machine before the Finder does
anything (an upper bound for "before": without the trampolines there would
be more SR traps, not fewer).

Limits: Snow models the 68030's timing approximately (it is not
cycle-exact for every bus cycle), the trap counts come from the 68040 ROM
path in QEMU (on a 68030 the ROM flushes caches with MOVEC CACR instead of
CPUSHA; both stay on the C path, ~29k per TrapLoad run, about 5.5 s at
~190 µs), and the trampoline cost is an estimate (they are not used by
`personality_test`). macbox itself cannot be timed on a 68030 yet: see
section 1.

## 6. Correctness

All with the default configuration (all three changes on, kernel
0001+0002+0070+0071), QEMU q800 unless noted, 2026-12-17.

After review (commits 011a323..b165a69: the 68040 exception-table entries,
the fault tests, the pvsr checks), built from the committed tree and run
again (kernel from 011a323, which later commits do not change; initramfs
from b165a69, whose `personality_test` source is that of 88e8d16 used for
the QEMU run):

| test | result | evidence |
|---|---|---|
| `tools/speed/check-mactrap-extable.py out/vmlinux` | 9 MOVES loads, 8 stores, 24 entries, 0 missing (the old kernel: 7 missing) | `out/r/extable-011a323.log` |
| `personality_test 2000`, both paths, with the fault tests | PASS, 82 checks (C path) and 88 (`--asm`), 0 failures | `out/r/pt4/serial.log` |
| `personality_test 300` on a 68030 (Snow SE/30), both paths, with the fault tests | PASS, 0 failures | `out/r/snow2-se30/serial-a.log` |
| TrapLoad, default configuration | 12.4 s to launch, rounds 30.3 s, sys 3.30 s, `glitches 0`; 14 sites patched, 0 skipped; after-startup scan: 1102 KB, 0 pointers into windows | `out/r/b6-all` |
| TrapLoad with `MACBOX_PVSR_FAKEPTR=b41e` | window ROM+b41c restored after startup; 115k SR traps instead of 65k; completed, `glitches 0` | `out/r/b6-fake` |
| desktop boot + 7 min idle (System 7.5.3) | Finder desktop, `glitches 0`, scan found nothing, 6 declined | `out/r/soak2/shot-400s.png`, `out/r/soak2/serial.log` |

Before review (builds that still listed the never-patched ROM+a3e4 site, and
without the fixes above):

| test | result | evidence |
|---|---|---|
| `personality_test 2000`, C path and `--asm` path | PASS, 67 checks (C path) and 71 (`--asm`), 0 failures | `out/r/pt3/serial.log` |
| `personality_test 300` on a 68030 (Snow SE/30, 8 MB), both paths | PASS, 0 failures | `out/r/snow-se30/serial-a.log` |
| desktop boot + 11 min idle soak (`macbox` on the command line, System 7.5.3 disk) | Finder desktop, clock running, `glitches 0`; 14 ROM sites patched; 94k EMUL_OPs and 250k SR traps on the kernel paths, 6 declined | `out/r/soak/shot-*.png`, `out/r/soak/serial.log` |
| `tools/nettest/run.sh` | PASS: 10/10 pings, DNS, HTTP 200, 256 KB each way (230 KB/s down, 78 KB/s up) | `out/r/net.log` |
| `tools/terminal/qemu-test.py` | PASS, all 15 steps (vi, top, Control-C, Command-period, hang-up, no zombies, idle 0.4% CPU) | `out/r/term.log` |
| TrapLoad, every switch combination of section 4 | 24,000 iterations completed, `glitches 0` in each | `out/r/b2-*`, `out/r/b2i8-*` |

The new `personality_test` checks, run on both paths:

- interrupt ordering: `MOVE (SP)+,SR` and `MOVE #$2000,SR` lowering the IPL
  take a pending level 2 before the next instruction; IPL 3 -> 2 keeps it
  held off, 2 -> 0 takes it; at IPL 7 `ORI` and `MOVE SR,-(SP)` never take it;
- a fault forced on each user access of the trap path (labels `[mfN]` are
  the `moves` in entry.S that faults first): the vcpu block unreadable or
  read-only; a block that straddles a page boundary so that only `vbr`, the
  counters, `n_ipl0` or `emulop_entry` fault; `MOVE (SP)+,SR` from an
  unreadable page; `MOVE SR,-(SP)` with A7 at the start of a page whose
  predecessor is read-only; A-line frames cut by a page boundary at the
  format word, the PC and the SR; `MOVE SR,-(SP)` as the last word of a page
  before an unmapped one (the fast path's 4-byte opcode read faults, the C
  path pushes); an EMUL_OP push on a read-only stack. Each must end as the C
  path decides (handled, SIGILL or SIGSEGV), with A7 and the virtual SR
  kept, and without an oops. The one access not forced is the opcode read of
  an EMUL_OP (`[mf15]`; the instruction was just executed, so the page is
  readable). The 68040 report-at-the-next-PC case is covered only by the
  static check above;
- EMUL_OPs: `$71xx` goes to `emulop_entry` with the opcode address on the
  stack; `ILLEGAL` ($4AFC), entry 0, and a `$71xx` outside the TRAPS range
  stay SIGILLs.

A bug found on the way: the first version of 0071 put the EMUL_OP block
directly after the A-line block, so a Line-A trap fell through into the
EMUL_OP checks after it had already committed, and from there into the C
path, which pushed a second frame. macbox died in Enqueue during the boot
(`out/r/b1-kasm`); fixed with the missing `jra .Lmac_count`. The test that
would have caught it (A-line on the `--asm` path) had not run because the
old SIGILL benchmark spent the whole time budget printing; both are fixed.

The paravirtual SR trampolines are not exercised by `personality_test` (they
are macbox code on a ROM). Their encodings were checked by assembling each
window on the host and disassembling the result (`m68k-elf-objdump -m
m68k:68030`), and they run in every macbox test above.

## 7. Switches, compatibility, next steps, recipes

| switch | default | effect |
|---|---|---|
| `MACBOX_KASM=0` | on | no F_FASTASM (C fast path only); also turns off F_EMULOP |
| `MACBOX_KEMULOP=0` | on | EMUL_OPs by SIGILL |
| `MACBOX_PVSR=0` | on | no ROM rewriting |
| `MACBOX_PVSR_DEBUG=1` | off | list every site and its trampoline (skipped sites are always logged) |
| `MACBOX_PVSR_FAKEPTR=<ROM offset>` | off | test hook: the after-startup scan acts as if it had found a pointer there |
| `MACBOX_PROFILE=1` | off | per-site trap histogram on SIGUSR2 (forces the SIGILL path) |
| `MACBOX_PERSONALITY=0` / `nomacpers` | on | everything by SIGILL, as before |
| `MACBOX_FAST_TP=0` | on | macbox's threads read their thread pointer with `get_thread_area` again (fast_tp.h) |
| `seccomp_cache_first=0` (kernel) | 2 | sandboxed system calls take the full seccomp entry path again (patch 0124; `1` keeps only the C check; at run time in `/sys/module/kernel/parameters/seccomp_cache_first`) |
| `m68k_sysexit_sched=always` (kernel) | off | `schedule()` after every system call with exit work, as before patch 0112 ([sched-overhead.md](sched-overhead.md)) |
| `sched_pelt=on` (kernel) | off | keep PELT load averages, as before patch 0114 |
| `mac_entropy=clock` (kernel) | off | interrupt entropy from a full clocksource read again, as before patch 0140 |
| `mac_irqdebug` (kernel) | off | the VIA1 timer and ADB interrupts go through `note_interrupt()` again, as before patch 0141 |
| `timekeeping_tick_fastpath=0` (kernel) | on | every tick takes the NO_HZ doubling loop in `__timekeeping_advance()` again, as before patch 0142 (also at run time in `/sys/module/kernel/parameters/timekeeping_tick_fastpath`) |
| `MACBOX_VIRQ=0` / `/etc/macbox/no-virq` / `nomacvirq` | on | the Mac's interrupt signal always runs macbox's handler, as before patch 0150 |
| `MACBOX_TICK_VIRQ=0` / `/etc/macbox/no-tick-virq` / `nomactickvirq` | on | a POSIX timer times the Mac's 60 Hz interrupt, as before patch 0151 |
| `MACBOX_TIMER_BOUND=0` / `/etc/macbox/no-timer-bound` / `nomactimerbound` | on | the Time Manager's 60 Hz handler reads the clock on every interrupt with an active task again (see "The Time Manager's clock read" below) |
| `MACBOX_QUIET_SCAN=0` / `/etc/macbox/no-quiet-scan` | on | a whole Mac's input thread scans every 100 ms even when nothing has come from desk for a second (see "The input thread of a quiet Mac") |
| `M68K_HZ=100 scripts/build.sh` (build) | 60 (both profiles) | the kernel's tick rate; see "A 60 Hz kernel tick" below |
| `timekeeping_shadow_full=1` (kernel) | off | every tick copies the whole shadow timekeeper again, as before patch 0176 (also at run time); see "The lean tick" below |
| `hrtimer_lowres_skip=0` (kernel) | on | every tick reads the clock and walks the hrtimer queues again, as before patch 0177 (also at run time) |
| `hrtimer_lowres_tick_clock=0` (kernel) | on | the tick's hrtimer run reads the clock again and skips only with nothing due within three ticks, as with 0177 before patch 0240 (also at run time); see "The hrtimer run at the tick's clock read" below |
| `hrtimer_lowres_tick_window_us=N` (kernel) | a sixteenth of a tick | with 0240, a tick whose earliest expiry is within N µs of the tick's clock read reads the clock again; 0 trusts the read alone (also at run time) |
| `cgroup_cputime=on` (kernel) | off (portable), on (quadra) | cgroup base CPU time accounting again, as before patch 0178 ([sched-overhead.md](sched-overhead.md)) |
| `fair_server=on` (kernel) | lazy | the fair server starts with the first fair task again, as before patch 0179 ([sched-overhead.md](sched-overhead.md)) |
| `tcp_orphan_timer=on` (kernel) | off | the 100 ms TCP orphan count timer again, as before patch 0180 |
| `MACBOX_LEAN_IRQ=0` / `/etc/macbox/no-lean-irq` / `nomacleanirq` | on | the level-1 EMUL_OP calls every interrupt routine and tests every flag again; see "The lean tick" below |
| `MACBOX_BLOCKMOVE_FLUSH=range` | `all` | BlockMove's flush pushes only the moved range (kernel flag `F_BMRANGE`), and disk reads are not pushed, as before patch 0239; see "Returning from traps and flushing caches" below |

- A kernel without 0070/0071 rejects the new flags with EINVAL; macbox retries
  without them (logged as "flags f" instead of "flags 3f"), so a new macbox
  runs on an old kernel and vice versa.
- The vcpu block grew by two words (`n_emulop`, `emulop_entry`) at the end;
  the old fields keep their offsets.
- Snapshots: the trampolines live outside Mac RAM and are regenerated at
  every start; the ROM JMPs into them are at fixed addresses. A snapshot
  taken with `MACBOX_PVSR` on must be restored with it on (and the same
  RAM size), or the ROM image must be re-read on restore.
- Snapshots must also know that the after-startup scan may have restored
  windows (logged); a snapshot taken after it holds the ROM as it is then.
- Not yet done: `personality_test --asm` on real 68040 hardware (the Quadra
  610), which is where the next-instruction store faults happen.
- Patch 0083 adds fast RTE and cache operations. The timing tables above
  predate this change. See the measurements below.
- Remaining work on the 68030
  1. The System's SR sites in RAM (12% of the SR traffic) via a
     CheckLoad-time patch with the same window checks, keyed on resource
     type/ID and byte patterns.
  2. Virtual-user-mode traps (vS=0) and EMUL_OPs from them still take the
     C path; they are rare in the profile.

Recipes:

```
# per-trap costs in a temporary QEMU guest with the full initramfs
python3 scripts/qemu-test.py --ram 64 --append rootshell --icount 6 -c "personality_test 2500" --out out/r/pt
python3 tools/speed/check-mactrap-extable.py out/vmlinux
# TrapLoad with a configuration (needs out/trapload/sys-load.dsk: tools/trapload/make-disk.sh)
ICOUNT=6 tools/speed/trapload.sh out/r/all
ICOUNT=6 KERNEL=out/base/vmlinux tools/speed/trapload.sh out/r/base MACBOX_PVSR=0
# profile: every trap by site (SIGILL path), then
ICOUNT=6 tools/speed/trapload.sh out/r/prof MACBOX_PROFILE=1
python3 tools/speed/profile.py out/r/prof/serial.log --rom-base 02000000
# Snow SE/30, 8 MB, ext2 root on SCSI 1
tools/speed/snow-traps.sh
```

## Returning from traps and flushing caches (patch 0083)

With the assembly personality enabled, a virtual RTE from a format 0
or 2 frame can use the existing SR checks and commit. All three frame
loads use fault-protected MOVES instructions before any guest state is
changed. Stack switches, trace, interrupt delivery and malformed frames
still go through C. With cache emulation enabled, MOVEC reads of CACR
into D0 or D1 return the virtual value. Writes and supported CINV and
CPUSH requests use the kernel's instruction cache flush. The guest
cannot set the hardware CACR. Set `MACBOX_KASM=0` to use the C path.

The table gives emulated microseconds per instruction pair in the
assembly run of the same `personality_test` binary before and after the
kernel update. The baseline was a674a36. QEMU used a 64 MB q800 with
`-icount 6` and 2,500 iterations. Snow used an 8 MB SE/30 with 200
iterations. Set `SKIP_DIRTY=1` for the Snow baseline without patch 0084.

| Emulator and CPU | Operation | Before | After |
|---|---|---:|---:|
| Snow 68030 | A-line + RTE | 300.0 | 123.8 |
| Snow 68030 | CACR read + write | 427.7 | 113.1 |
| QEMU 68040 | A-line + RTE | 20.8 | 9.6 |
| QEMU 68040 | CACR read + write | 34.3 | 9.9 |

Both emulators passed the assembly tests, including faulting frame
loads, format 2 returns and an interrupt pending on return. QEMU also
passed the C tests. These are isolated instruction costs. Measure app
startup and display latency separately on the physical machines.

On a 68040, patch 0100 (`F_KFLUSH`) took BlockMove's flush (EmulOp
`$7130`) and the guest's line and page `CINV`/`CPUSH` into the trap, as
precise pushes of the range they name. Patch 0239 makes BlockMove's flush
`CPUSHA BC` again, as the 68040 ROM's own BlockMove does after every move,
because Mac code may rely on that incidental push for code it did not
flush itself (the Speedometer crash on the Quadra 610 in
[kernel-personality.md](kernel-personality.md#27-cache-instructions-m68k_macos_f_cache)).
It is still one trap with no signal or system call; the price is the
emptied caches. The line and page instructions keep their precise
pushes. `MACBOX_BLOCKMOVE_FLUSH=range` gives the 0100 behaviour for an A/B
timing on the Quadra, which has not been done yet. On a 68020/030 nothing
changes: the cache flush there was already the whole instruction cache.

## Timing an application launch on a Quadra

Inspect the instance log, for example
`/var/log/macbox-app-mac-SimpleText-1.log`. A cold snapshot producer and
the first restored instance share this log. Each process has its own
start time. Use a single application at a time when comparing builds.

* `startup phases (ms)` separates configuration and snapshot checks,
  memory and ROM setup, Basilisk initialization and SR patch installation.
  Base disk identity checks can be part of initialization. Their own
  timing is already included in the containing stage.
* `snapshot taken` gives the time from the producer's start to the
  beginning of the save, including its settling interval. The save
  duration in parentheses is additional. `snapshot phases (ms)` splits
  the main file into serialized state, memory and ROM, and final header
  write, sync and commit. Disk layers have their own timing.
* `restore: first idle point` measures guest progress since the restored
  process started. For an integrated application, `sent first active
  window layout` records when MacBox submitted a nonempty layout to the
  desktop. To confirm the window appeared, inspect the display directly
  or use [Remote Access](remote-access.md).

For repeatable emulator comparisons use a fresh disposable disk overlay
per run and the same RAM, display depth, launch order and snapshot
preferences. Allow the first application to reach idle before opening
the next one. QEMU wall times depend on the host. Record the actual 610
timings separately. The empty-page optimization can be checked against
the original running sums with `tools/snapshot/test-page.cpp`.

For physical Quadra 610 menu timings, RGB canvas tests and optional
Toolbox counters, see [Photoshop on the 610](photoshop-quadra.md).

## System calls under the sandbox (patch 0124, fast thread pointer)

Every thread of a sandboxed macbox runs under a seccomp filter
(sandbox.md 2.3). On the Snow SE/30 bench (docs/snow-bench.md, 68030 at
15.67 MHz, 16 MB, `mac_ram=16M`, Speedometer 4.02 CPU test) macbox made
about 440 system calls a second, 320 of them through the filter. Three
changes make them cheaper or fewer:

1. **Kernel patch 0112**: the m68k
   system-call exit path called `schedule()` after every system call of a
   seccomp task. Fixing it took `__schedule` from 427 to about 150 calls a
   second.
2. **Kernel patch 0124** (cache first): `system_call` asks the filter's
   action cache first (`seccomp_cache_allows()`). A cached allow runs the
   system call at once; anything else takes the old path, which now also
   tests the cache before filling in `seccomp_data`. With it on, the bench
   counted no call of `__seccomp_filter` at all. Off switch:
   `seccomp_cache_first=0` (sandbox.md section 5, "Cache first"). The
   figures below were measured with patch 0113, an earlier version of the
   same change (switch `seccomp.fast_cache`) that 0124 replaced; both test
   the same cache bitmap at the same two places.
3. **macbox's thread pointer** (`macbox/basilisk/fast_tp.h`): m68k glibc
   reads the thread pointer with the system call `get_thread_area`, for
   errno, malloc, mutex owners and poll's cancellation state. macbox
   defines `__m68k_read_tp` itself and looks the pointer up by stack
   pointer in a 12-slot table: Mac RAM (EMUL_OPs run macbox's C code on
   the Mac's stack), the main stack and the signal stack of the Mac
   thread, and the stack of every thread made with `pthread_create`
   (wrapped at link time). Off switch: `MACBOX_FAST_TP=0`.

`TimerInterrupt` also reads the clock only when a Time Manager task is
active. Under Speedometer one always is, so it changes nothing there
("The Time Manager's clock read" below removes most of those reads).

Results, CPU score in model time (two or three runs each; the score's
resolution is 0.001):

| image | window visible | window minimised | macbox `get_thread_area`/s | system calls/s |
|---|---|---|---|---|
| main 6382d3e | 0.026 | 0.047 | 50 | 390 |
| + 0112, with 0113 and the fast thread pointer off | 0.040 | 0.0635 | 60 | 422 |
| + 0112 + 0113 + fast thread pointer (Mac thread only) | 0.042-0.043 | 0.068-0.070 | 58-61 | 440 |
| + 0112 + 0113 + fast thread pointer (all threads) | 0.0423 | 0.0687 | 3-13 | 388 |

- 0113 (now 0124) gains 6 % with the window visible and 8 % minimised over 0112
  alone, measured in one image with the switches on and off.
- The fast thread pointer removes 50 system calls a second. That is
  about 0.5 % of the 68030's cycles, below the score's resolution.
- On the Quadra 610 the same kernel work is about 5.7 times cheaper
  (an A-line trap costs 54 us on the Snow 68030 and 9.5 us on the
  Quadra), so expect about 1 % from 0124 there and a few tenths of a
  percent from the thread pointer. This is arithmetic, not a
  measurement; 0112 is worth about 1.3 % more by the same arithmetic.

`tools/sandbox/seccomp-cache-test` checked 0113 and now reads 0124's switch: cached allows, errno,
trap and argument rules, stacked filters, and arguments and bad numbers
through the short path. In QEMU (q800, `-icount 6`, kernel with 0112) a filtered `getpid`
cost 25.9 us with the cache test off and 11.0 us with it on, against
7.3 us without a filter. These are QEMU timings, not a real Mac's.

## Timekeeping on the 68030 (patch 0140)

Snow SE/30, 16 MB, Speedometer 4.02 CPU test, `tools/speed/snow-bench.py`
with n=1 (model time, so the score repeats to about ±0.001). Main 2771dbc
spends about 10.7 % of all cycles (window visible) in timekeeping:

| function | share | calls/s | cycles per call |
|---|---|---|---|
| `__timekeeping_advance` | 2.8 % | 100 (the tick) | about 4300 |
| `timekeeping_update_from_shadow` | 1.65 % | 100 | about 2600 |
| `mac_read_clk` | 1.13 % | 803 | about 220 (14 us) |
| `ktime_get_update_offsets_now` | 0.6 % | 100 | |

Who reads the clock 800 times a second: interrupts. The Macs set no
`mach_random_get_entropy`, so `random_get_entropy()` falls back to a
clocksource read, and `add_interrupt_randomness()` calls it for every
interrupt. That is about 400 of the 800 reads. The rest are the tick
(`update_wall_time` and `hrtimer_run_queues`, 100 each) and system calls
(`clock_gettime`, `clock_nanosleep`, poll timeouts: about 200). The
scheduler does not read the VIA: m68k has no `sched_clock`, so
`update_rq_clock` uses the jiffies-based default.

Patch 0140 gives the entropy pool jiffies and the timer 1 counter high
byte: one VIA access with interrupts on, and no wrap or monotonic checks.
vT1CH does not clear the timer interrupt flag. The pool also mixes in the
interrupted PC and credits one bit per 64 interrupts, so the quality
needed is low. `mac_entropy=clock` turns it off.

| image | visible | minimised | VIA clock reads/s (visible) | `mac_read_clk` (visible) |
|---|---|---|---|---|
| main 2771dbc | 0.149 | 0.154 | 803 | 1.13 % |
| + 0140 | 0.150 | 0.155 | 410 | 0.77 % |
| + 0140, `mac_entropy=clock` | 0.151 | 0.154 | 810 | 1.26 % |
| main, `noirqdebug` | 0.151 | 0.156 | 810 | 1.14 % |
| + 0140, `noirqdebug` | 0.154 | 0.158 | 399 | 0.67 % |

0140 halves the clock reads and saves about 0.4 % of the cycles. That
is below what the score resolves: the same 0140 kernel with the switch
off scored 0.151, so images that differ only in their command line
already move the score by ±0.002. The off switch works (810 reads a
second again).

`noirqdebug` skips `note_interrupt()`, the spurious interrupt detector,
for every interrupt (0.7-0.8 % of the cycles). With 0140 the two
together scored +0.005 visible and +0.004 minimised over main, about
3 %, more than their profile shares add up to; read it as a gain of
1-3 % until more images are measured. `noirqdebug` also turns off the
"nobody cared" protection against a stuck interrupt line, so it is not
on by default.

Score divided by the Mac RAM code share stays at 0.43-0.51 in every
image (0.445 main, 0.448 with 0140, visible), so no image has a broken
clock.

Why the tick itself is expensive: `__timekeeping_advance` is about 880
instructions of straight-line code with 64-bit arithmetic (no libgcc
calls on the common path: 9 helper calls a second), and
`timekeeping_update_from_shadow` copies the whole timekeeper and both
fast timekeepers. On the SE/30 the code does not fit the 68030's 256-byte
instruction cache, so it runs at memory speed: about 6900 cycles, 0.44
ms, per tick. Lowering HZ below 100 would halve that but would quantise
macbox's 60 Hz timer (hrtimers run from the tick without high-resolution
timers), so it was not tried.

Not tested on a real SE/30 or IIcx. QEMU q800 (6.18 kernel with 0140):
`date` matched the host's UTC, `/proc/uptime` advanced 19.97 s in 20 s of
host time, `/dev/urandom` reads and `crng init done`.

## Interrupt and tick overhead (patch 0141)

Every interrupt that goes through `handle_simple_irq()` ends in
`note_interrupt()`, the detector for stuck and unhandled interrupt lines. In
Snow's SE/30 model that was 0.7-0.8 % of all cycles. Patch 0141 asks for
`IRQF_NO_DEBUG` on the two busy on-board VIA1 sources, the timer and the ADB
shift register. Every other source keeps the detector: NuBus, SCSI, SCC and
the rest of VIA1 and VIA2. `noirqdebug` would turn it off for all of them.
6.18's `__setup_irq()` honoured `IRQF_NO_DEBUG` only together with
`IRQF_PERCPU`, so the patch also makes it work for any interrupt. Without
that change, the flag alone changed nothing (image o2-irq below).
`mac_irqdebug` on the command line turns the change off.

Snow SE/30, 16 MB, snow-bench n=1, model time. These are not real-Mac figures:

| image | visible | minimised | `note_interrupt` % (vis / min) |
|---|---|---|---|
| main 9cb26cb | 0.146 | 0.154 | 0.71 / 0.77 |
| main, `noirqdebug` | 0.152 | 0.156 | - |
| flag only (no effect), two builds | 0.150 / 0.150 | 0.153 / 0.154 | 0.72-0.79 |
| + 0141 | 0.151 | 0.156 | - |

Builds with the same behaviour differ by up to 0.004 on the visible score, so
the score alone cannot show a gain this small. The profile shows it:
`note_interrupt()` is gone, about 0.75 % of the cycles.

**ADB interrupts in Snow.** About 300 of the 400 VIA1 interrupts a second in
Snow come from the ADB shift register while the bus is idle. Snow 1.5.0
(`core/src/mac/via.rs`) shifts again every 3 ms for as long as the shift
register is in shift-in mode. via-macii leaves it in that mode when idle, and
each of these interrupts takes the idle "bus timeout" branch and does nothing.
On a real SE/30 the ADB transceiver clocks the shift register only when it
moves a byte, so these interrupts very likely do not happen there. This has
not been checked on a real SE/30. The whole interrupt path for them (about
3-4 % of the cycles in Snow) is the model's cost, not Linux's. On real
hardware 0141 saves the timer's share only, about a quarter of the figure
above. Snow's ADB model now behaves like the real transceiver and is quiet at
idle (see the ADB model section in [snow-bench.md](snow-bench.md)); the figures
here were measured with the old model.

## The timekeeping tick (patch 0142)

The tick's `__timekeeping_advance()` took about 2.7 % of all cycles in
Snow's SE/30 model: about 4300 cycles per tick at HZ=100. Most of it was
64-bit arithmetic for the NO_HZ catch-up loop: two `ilog2()`s, a call to
`ntp_tick_length()`, and shifts by a variable count. A periodic tick always
has exactly one interval to accumulate. Patch 0142 accumulates that one
interval directly, with `logarithmic_accumulation()` inlined at shift 0. The
result is the same as the loop's: the loop would make the same single call.
`timekeeping_tick_fastpath=0` turns it off.

Snow SE/30, 16 MB, snow-bench n=1, model time. These are not real-Mac
figures. Both rows use the same build; only the command line differs:

| image | visible | minimised | `__timekeeping_advance` % (vis / min) | timekeeping category % vis |
|---|---|---|---|---|
| + 0142, `timekeeping_tick_fastpath=0` | 0.146 | 0.154 | 2.82 / 2.86 | 10.90 |
| + 0142 | 0.151 | 0.157 | 1.41 / 1.56 | 9.68 |

Main 9cb26cb scores 0.146 / 0.154, with 2.68 / 2.77 % in this function.
`timekeeping_update_from_shadow()` (about 1.5 %) is unchanged. Most of its
cost is the copies of the timekeeper and the two fast timekeepers. Copying
fewer fields would mean reordering `struct timekeeper` or making the restore
path partial, so this patch does not do it.

Clock check in QEMU q800, the same bench images:

| kernel | `/proc/uptime` over 40.04 s of host time | `date -u` vs host |
|---|---|---|
| + 0142 | +40.03 s | within 1 s |
| `timekeeping_tick_fastpath=0` | +40.02 s | within 1 s |

The ratio of the visible score to the Mac's share of the code stays within
the spread of other images: 0.450 with the patch, against 0.436-0.439
without. A clock that ran fast or slow would move this ratio.

## A 60 Hz kernel tick

The portable kernel (`scripts/build.sh`, the one for the SE/30, IIcx and
IIci) ticks at 60 Hz instead of 100 Hz. m68k gave `CONFIG_HZ` no prompt;
patch 0160 gives it one on the Mac (50 to 1000). The tick is VIA 1 timer
1: 783360 / 60 = 13056 VIA cycles, exact (100 Hz truncates 7833.6), well
inside the 16-bit latch; a `static_assert` in `via.c` checks the latch
for any HZ. `mac_read_clk()` reads only the counter's high byte, at most
`0x32` at 60 Hz, so its wrap inference is unchanged, and wall time comes
from the VIA count, not from jiffies.

Each tick costs the 16 MHz 68030 a VIA interrupt, a clocksource read and
about 7,000 cycles of timekeeping, plus the scheduler tick and the timer
wheel. 60 Hz removes 40% of them. Sleeps, poll timeouts and time slices
round to 16.7 ms instead of 10 ms.

| switch | effect |
|---|---|
| `M68K_HZ=100 scripts/build.sh` | the portable kernel at 100 Hz again (any rate from 50 to 1000) |
| `M68K_PROFILE=quadra` | 60 Hz too, unless `M68K_HZ` says otherwise (100 Hz up to December 2026) |

The Quadra profile stayed at 100 Hz at first: on the 68040 the tick is
about 6 times cheaper and the audit below found 60 Hz costs there (sound
lead, input latency) that the 030 figures did not pay for. Patch 0161
answers the sound lead, and on a Quadra 610 the 60 Hz kernel scored about
1.2% higher on Speedometer's CPU test with no sound underrun, so the
Quadra profile now ticks at 60 Hz as well; [quadra-speed.md](quadra-speed.md#a-60-hz-tick-on-the-quadra-30-december-2026)
has the figures and what they do not settle.

### Snow figures

Snow SE/30, 16 MB, Speedometer 4.02 CPU test, n=1, model time (not a
real Mac). Snow here models the Mac II ADB transceiver as the hardware
behaves (no input, no interrupt; the `perf/snow-adb-faithful` snowdrive).
Snow's stock model raised about 300 ADB interrupts a second at idle, so
figures from before that change do not compare with these. Images built
with `tools/speed/snow-bench.py` and scored over Speedometer's own window
(`perf/snow-ledger`): main at 9cb26cb, this branch with `M68K_HZ=100`
(the off switch: main's kernel plus the macbox change below), and this
branch at 60 Hz:

| | main, 100 Hz | branch, `M68K_HZ=100` | branch, 60 Hz |
|---|---|---|---|
| CPU score, window visible | 0.174 | 0.172 | **0.192** (+10%) |
| CPU score, window minimised | 0.174 | 0.180 | **0.183** (+5%) |
| VIA timer interrupts/s (visible) | 100.7 | 100.7 | 60.4 |
| context switches/s (visible) | 52.8 | 52.6 | 41.9 |
| timekeeping, clock, timers (% of cycles, visible) | 10.4 | 10.5 | 7.4 |
| scheduler (% of cycles, visible) | 5.8 | 6.3 | 4.3 |
| interrupts and softirq (% of cycles, visible) | 2.1 | 2.4 | 1.5 |
| Mac code in RAM (% of cycles, visible) | 60.1 | 59.5 | 66.8 |

These figures predate patches 0140, 0141 and 0142, which make each tick
cheaper, so the gain from 60 Hz on top of them will be smaller. The
combination has not been measured. At 60 Hz the VIA period (13056
cycles) equals the timekeeper's `cycle_interval` (16,666,666 ns at
783360 Hz rounds to 13056), so a tick that arrives on time takes the
single-tick path of 0142.

With the window visible the two 100 Hz images agree within 0.002 and
60 Hz gains 0.018 to 0.020. The minimised scores move more between runs
because the bench minimises the window 2.5 s before the test and the
scored window can begin while desk is still animating it: desk took 7.8%
of the 60 Hz run's minimised window and 1.3% to 4.2% of the others, so
the minimised gain is understated rather than flattered. Context
switches fell by a fifth with the window visible, probably because desk's
polls and the Mac's ticks now fall on the same 16.7 ms grid.

### Audit

| code | HZ use | at 60 Hz |
|---|---|---|
| `via.c` clocksource and tick | `783360 / HZ` | exact period; the NuBus stuck-line poll runs every 16.7 ms |
| `via-macii` (ADB), `adb.c` | none, or `msleep` at probe | unchanged |
| `mac_esp`, `esp_scsi`, `sonic` | timeouts in whole seconds of `HZ` | unchanged |
| `NCR5380` (`mac_scsi`, SE/30 and IIcx) | busy poll of about 5 ms, then sleeps of one jiffy | a target slower than the busy poll waits in 16.7 ms steps instead of 10 ms; the calibration window is 267 ms instead of 256 ms, so the busy poll is 4% longer. BlueSCSI answers inside the busy poll |
| `macboing` (console bell) | `rate / HZ` samples a jiffy | 370 a jiffy, below the 1024-sample FIFO |
| `quadra_pcm` (0082, 0096, 0097; Quadra 610/800 only) | `RATE / HZ` a jiffy, lead 768 | a jiffy drains 368 samples, so the 768 lead leaves 18 ms for a late run instead of 25 ms. Patch 0161 makes the lead 960 below 100 Hz (27 ms; the FIFO holds 1024). The sound is 9 ms later |
| macbox tick thread | absolute `clock_nanosleep`, `tick_periods_due()` on `CLOCK_MONOTONIC` | wakes on the first jiffy after the deadline; periods come from the clock |
| macbox tick signal | POSIX timer, 16.625 ms, `si_overrun` | **was wrong:** Linux raises a periodic interval to the resolution, one 16.667 ms jiffy, and Ticks ran at 60.01 a second in QEMU. macbox now arms the timer at the kernel's resolution and pays each expiry with the periods it covers (`TickInterval` in `tick_clock.h`, host test in `tools/speed/tick-clock-test.cpp`; [kernel-personality.md](kernel-personality.md#26-virtual-interrupts)) |
| `MacboxSoundWait`, `wait_for_input` | futex deadlines (2 periods, 10 ms) as failsafes | they round up to the next jiffy; the tick ends the wait first |
| `AudioPace`, `audio_macbox.cpp` | nanoseconds | unchanged |
| desk poll timeouts (16 ms slide, 21 ms zoom frames, the menu clock) | absolute `poll()` deadlines | a 16 ms frame wakes after 16 to 33 ms instead of 16 to 26 ms; the animations step by elapsed time |
| scheduler | tick preemption, `sched_clock` from jiffies on m68k | a CPU-bound thread runs up to 16.7 ms before the tick preempts it (wakeup preemption is unchanged); run time is accounted in 16.7 ms steps |
| `/proc/uptime`, `times()`, `/proc/PID/stat` | `USER_HZ` 100 | unchanged |
| `clock-probe.sh` | compared the timer rate with 100 | compares it with 60 or 100, whichever the rate is near |

### Tests

QEMU q800, 32 MB, `mac_ram=16M`, run in the background QoS class
(function only; QEMU timings are not a real Mac's):

| check | main / `M68K_HZ=100` | 60 Hz |
|---|---|---|
| timer interrupts per second of guest uptime | 100.01, 99.99 | 60.00 |
| `clock-probe.sh`, Mac Ticks over 60 s | 60.14 a second (100.0%) | 60.12 a second (99.9%; the probe's samples fall on jiffies, so ±2 Ticks is its resolution at 60 Hz) |
| ping to the slirp gateway, 20 packets, avg / max | 3.7 / 22 ms, 5.4 / 62 ms | 3.3 / 25 ms, 4.3 / 31 ms |
| `quadra_pcm` `lead_samples` | 768 | 960 |

The guest's clock against the host's could not be measured: starved of
CPU, QEMU's VIA timer drops whole periods and both kernels' uptime fell
70% to 85% behind the host. The timer rate per guest second is exact.

In every QEMU run, at 100 Hz as well as at 60, the OOM killer ended
macbox once or twice in the first 70 s. It is not the tick: the zone's
watermark boost after a fragmenting allocation is one pageblock, 4 MB on
m68k, and `min_wmark_pages()` includes it, so with 17 MB of 28 MB
unevictable the allocator fails with 3.5 MB free until kswapd clears the
boost. That needs its own change (for example
`vm.watermark_boost_factor=0` on Macs).

Host tests: `make -C tools/speed test` (with `tick-clock-test`: an hour
of 16.667 ms expiries pays 216,541 periods) and `make -C desktop test`.
Nothing here has run on a real Mac.

## The Mac's interrupts without a signal frame (patch 0150)

The Mac's 60 Hz interrupt reaches the Mac thread as `SIG_IRQ`, a POSIX
timer signal, and the Time Manager, input and sound threads tgkill the same
signal. Its handler does little (count the periods, raise the flags, push the
level-1 frame), but on the 68030 the signal around it costs more: the FPU
save, a 684-byte frame, the trampoline, `rt_sigreturn` and the FPU restore,
about 57 times a second during Speedometer.

Patch 0150 adds `PR_M68K_MACOS_VIRQ` (kernel-personality.md section 2.9).
macbox registers the handler's counters, `InterruptFlags` and `SIG_IRQ`.
When the kernel is about to deliver that signal on the return from an
interrupt, and the virtual IPL is 0 and A7 is on the Mac stack, it does the
handler's work itself with user accesses and consumes the signal. A system
call in progress, a raised IPL, A7 off the Mac stack or any fault leave the
signal to the handler, which stays the reference. The timer, its overruns,
waking a sleeping Mac thread and the holds for idle pauses are unchanged.
Off: `MACBOX_VIRQ=0`, `/etc/macbox/no-virq` or the boot word `nomacvirq`.

At a 60 Hz kernel (the portable 68030 build) the tick signal's timer runs
at the jiffy, 16.667 ms, and macbox pays each expiry with the Mac periods it
covers (`TickInterval`). The kernel paces the same way, with the remainder
shared in the block, so Ticks keep 60.15 a second on either path
(kernel-personality.md section 2.9).

Snow SE/30 bench (docs/snow-bench.md: 16 MB, `mac_ram=16M`, Speedometer
4.02 CPU, one visible and one minimised test per image, n=1, model time),
Snow's faithful Mac II ADB model (#97), the scored window and ledger (#95)
and the step-window rule of #108. All three images are main at c25b207,
which includes 0140, 0141, 0142 and the 60 Hz tick (#103):

| image | visible | minimised | system calls/s (vis / min) | Mac code in RAM (vis / min) |
|---|---:|---:|---:|---:|
| main c25b207 (`main-c25`) | 0.197 | 0.180 | 187 / 241 | 68.9% / 68.1% |
| + 0150, virq on (`virq-4`) | **0.213** | **0.181** | 130 / 204 | 71.5% / 71.7% |
| + 0150, `nomacvirq` (`virq-4-off2`) | 0.195 | 0.174 | 186 / 245 | 69.0% / 68.9% |

Visible: +8.1% on main and +9.2% on the off switch; the off switch is within
0.002 of main. Over the visible test the kernel's copies to user fell from
3.5% to 1.4% of the cycles and signal entry and exit from 3.3% to 1.6%, and
the system calls fell by 57 a second, the `rt_sigreturn` calls. Minimised: the Mac's
share rose by the same 3.6 points (68.1% to 71.7%), but the score moved only
0.180 to 0.181 (+4.0% on the off switch); in that window desk took 11.8%
against 9.9%, and kworker and kswapd0 4.1% against 0.4%, so with n=1 the
minimised gain is not settled. Ledgers: `out/030-virq/ledger-main-virq4.md`,
`ledger-off-virq4.md`, `ledger-main-off4.md`.

An earlier image (`virq-2`, on main 9cb26cb before 0140-0142 and the 60 Hz
tick) gave 0.192 / 0.182 against main 0.174 / 0.174 and its off switch
0.175 / 0.180 (`out/030-virq/ledger-main-virq2.md`).

The bullets below are from the first image (`virq-1`), measured with the
old ADB model (main 0.146 / 0.154, virq-1 0.169 / 0.172):

- The visible test ended at 20 s of model time instead of 22 s. The level-1
  EMUL_OP rate, which follows the Mac's 60 Hz interrupt, is unchanged (55.8
  and 56.3 per second), and `get_signal` still runs 57 times a second: the
  interrupts arrive as before, only without the frame. The 56 system calls a
  second that went away are the `rt_sigreturn` calls.
- In the compute window (steps 3-7) the kernel's copies fell from 3.5-4.7%
  to 1.5-2.0% of the cycles and the signal entry and exit from 2.2-3.4% to
  0.7-1.1%. The Mac's share rose by about 6 points, and the score by more
  than that (+16% visible, +12% minimised): the 68030's 256-byte caches
  no longer refill after each signal frame. That last part is a reading of
  the figures, not a measurement.
- The post-test idle of the minimised Mac is unchanged (32-36% of the
  cycles from step 10 on, against 30-35% on main).

Function checks: `personality_test` passes its virq cases on the C and the
assembly path in QEMU q800 (68040) with the 60 Hz portable kernel
(`virq-4`, 128 MB): a busy loop at IPL 0 got 60 interrupts from the kernel
and none from the handler; at IPL 1 all 12 signals went to the handler and
the posted interrupt came once at the drop; A7 outside the limit, inside
`nanosleep`, with `inhibit` set, or with the frame in a `PROT_NONE` page left
every signal to the handler with nothing committed; another process's
interrupt was taken without a period; pacing at 1.5 periods an expiry gave
30 signals, 52 periods and a remainder of 500 on the kernel path; the bad
pacing settings were refused. `tools/speed/virq-test.c` checks the kernel's
rule against the handler's on the host. The clock probe on that MacBox over
30 s: kernel timer 60.07 a second, Mac Ticks 60.20 a second (100.1% of
60.15), verdict "agree". In a QEMU desktop the idle Mac sleeps most of the
time, so the handler kept most signals (49 of 3173 by the kernel), as
designed. QEMU timings are not a real Mac's.

Not measured: a real SE/30, IIcx or Quadra; the Quadra's gain should be
smaller (its signal is about 5.7 times cheaper and its caches are 4 KB).
The Time Manager thread still wakes about 9 times a second to tgkill the
Mac thread; only the delivery of that signal is cheaper now. A kernel-side
Time Manager deadline would remove those wakes too.

## The Time Manager's clock read

macbox has no Time Manager thread: `TimerInterrupt` (timer.cpp) runs from the
Mac's 60 Hz interrupt and fires every active task whose wakeup the realtime
clock has reached. It read that clock, a system call on m68k, at every
interrupt with an active task: 56 times a second under Speedometer, where one
task is always active (`out/030-round3/PLAN.md`, candidate C3).

Now the handler keeps an upper bound on the clock
(`macbox/basilisk/timer_bound.h`, `TimerClockBound`) and reads the clock only
when the earliest wakeup is not past the bound:

- Every clock read that timer.cpp makes on the Mac thread sets the bound to
  that reading plus 4 periods (66.5 ms): the handler's own read, `PrimeTime`,
  `RmvTime` and the idle point (`MacboxIdlePeriods`).
- Every 60 Hz interrupt adds the periods it claimed (`MacboxTakeTicks`, the
  same count that advances Ticks), 16.625 ms each.
- macbox pays a period only for an expiry of the tick timer that has
  happened. So n periods after a reading R the clock is below
  R + (n + 1) periods + 2 timer intervals: one interval for the expiry that
  was running at R, one for an expiry the handler has not claimed yet. The
  interval is the period, or the 16.667 ms jiffy of the 60 Hz kernel. That is
  3 periods and 0.1 ms; the fourth is margin for a late signal on a 100 Hz
  kernel and for the realtime clock running fast against the monotonic one.
- While the earliest wakeup of an active task is at or past the bound, no
  task can be due, and the handler returns without the system call. The
  clock is read at about 4 to 6 interrupts before each firing, not at every
  one.

The bound holds only while every period is counted and the Mac thread runs
its handler soon after the tick. It does not hold when:

- periods are dropped after a stall of more than a second
  (`TickSignalCount`), or not counted while the Mac resets;
- the realtime clock is set forward;
- the Mac thread is kept off the CPU for more than about 50 ms between a
  tick and its handler.

For those cases the handler reads the clock at least at every 30th call
whatever the bound says, and after any claim of 32 periods or more. **A task
then fires fewer than 30 interrupts late (half a second of a running Mac).
In every other case it fires at the same interrupt as before.** With
`MACBOX_ELAPSED_TICKS=0` the periods are not counted, so the bound is off.
A reset and a snapshot restore forget the bound.

Ticks, `_Microseconds`, the wakeup times and the remaining time that
`RmvTime` returns are computed as before; only the handler's decision to
read the clock changed.

Off: `MACBOX_TIMER_BOUND=0`, `/etc/macbox/no-timer-bound` or the boot word
`nomactimerbound`. The SIGUSR2 sample prints the handler's counters:
`time manager: clock bound on, interrupts with a task N, clock reads N,
skipped N, tasks fired N`.

Host test: `tools/speed/timer-bound-test.cpp` (in `make -C tools/speed
test`). It checks the arithmetic, then runs the bound against a model of the
tick signal (timer intervals of 16.625, 16.667 and 20 ms, idle pauses of up
to 9 periods, a handler up to one interval late, the realtime clock 0.05%
fast, tasks of 20 ms to 10 s) and compares each firing with a handler that
reads the clock every time: never late. With the clock set forward, periods
dropped or the handler 150 ms late, a task is late by fewer than 30 calls.
With a margin of 1 period instead of 4 the test fails.

### Measurements

Snow SE/30 bench (docs/snow-bench.md: 16 MB, `mac_ram=16M`, Speedometer 4.02
CPU, the faithful ADB model, model time). Both images are one build of this
branch on main f48ab3f: the same userland, and kernels that differ only in
the boot word `nomactimerbound` on the built-in command line. The runs
alternated, one test a run. Runs of one image differ by up to 0.007, so the
shares of the scored window are the evidence and the scores only agree with
them.

| | bound on (`c3`) | `nomactimerbound` (`c3off`) |
|---|---:|---:|
| visible score, 3 runs | 0.209, 0.215, 0.216 | 0.212, 0.210, 0.205 |
| **mean (sd)** | **0.213** (0.004) | **0.209** (0.004) |
| minimised score, 1 run | 0.182 | 0.184 |
| macbox `clock_gettime64` calls a second (visible) | 22.3 | 78.9 |
| all system calls a second (visible) | 73 | 136 |
| `ktime_get_real_ts64`, `sys_clock_gettime`, `put_timespec64` in macbox | 0.00% | 0.42% |
| kernel system call entry and seccomp | 0.22% | 0.54% |
| kernel timekeeping, clock and timers | 6.05% | 6.62% |
| Mac code in RAM | 74.1% | 73.4% |

The 56 clock reads a second are gone: the 22 left are the input thread's
two per wake and the handler's forced read every 30th interrupt. They took
about 0.4% of the window in the clock code and 0.3% in system call entry;
the timekeeping line fell by 0.6 points. At 0.003 of score a point that is
+0.002 to +0.003. The visible means differ by +0.004, which is one standard
deviation of either image, so the score shows no more than that it did not
fall. The minimised scores (one run each) are within the same noise. No
Time Manager trap ran inside the scored window on either image: Speedometer
leaves one task pending far in the future, which is the case this change
is for. A Mac whose task fires on every tick (a period of 66 ms or less)
reads the clock as often as before.

QEMU q800 (68040, 128 MB, the same two images, function only; QEMU timings
are not a real Mac's), `clock-probe.sh -n 60` on the Bluebox with
Speedometer waiting at its first window:

| | bound on | `nomactimerbound` |
|---|---:|---:|
| Mac Ticks a second (nominal 60.15) | 60.19 (100.1%) | 60.17 (100.0%) |
| kernel timer interrupts a second | 60.01 | 60.02 |
| verdict | Ticks agree | Ticks agree |
| 60 Hz interrupts that found an active task | 2586 | 2574 |
| of those, clock reads | 87 | 2574 |
| Time Manager tasks fired | 0 | 0 |

Not tested: a Time Manager task that fires, inside a guest. Neither the
Snow test nor the QEMU Bluebox fired one, so the firing path (the same
loop as before, entered after a read) is covered by the host test's model
only. Not measured: a real Mac, a Quadra build, or an app Mac started from
the Finder (quadra-speed.md found a task that is always overdue at the idle
point in those; a task like that is read for on every tick, as before).
Results: `out/030-round4/c3/`.

## The input thread of a quiet Mac

macbox's input thread waits in `poll()` on desk's socket. For a whole Mac
(not an app Mac, so there is no window-shape scan) the timeout was 100 ms:
about 10 wakes a second, each with two context switches, the `poll()` set-up
and two `clock_gettime()` calls, to feed the tick watchdog, the crash and
error-box checks and the Mac's clipboard. In Snow's SE/30 that thread took
2.0-2.2% of the cycles of the visible Speedometer CPU test, about 2 ms a wake.

Once nothing has come from desk for 60 ticks (1 s), the timeout is now
500 ms. Any message from desk (a key, the mouse, a clipboard, a file dialog
answer) wakes `poll()` at once and brings back 100 ms. So does a pass that
finds the Mac's tick count where the previous pass left it (in 500 ms 30
ticks are due), so the tick watchdog (500 ms) gets its old 100 ms checks
exactly when it is needed, also when the stall begins in a quiet spell. App Macs keep their 35 ms shape scan.
`MACBOX_QUIET_SCAN=0` or `/etc/macbox/no-quiet-scan` turns it off.

Snow SE/30, 16 MB, faithful-ADB snowdrive, snow-bench n=1 per run, model
time. These are not real-Mac figures:

| image | visible, five runs | mean | input thread % | macbox kernel % | switches/s | Mac share after the first 1.5 s |
|---|---|---:|---:|---:|---:|---:|
| main e1a64d8 | 0.213, 0.206, 0.208, 0.211, 0.212 | 0.2100 | 2.0-2.2 | 18.6-19.6 | 26.7-28.5 | 76.7-78.4% |
| + quiet scan | 0.213, 0.213, 0.215, 0.214, 0.218 | 0.2146 | 0.4-0.5 | 16.7-17.1 | 14.0-19.6 | 79.3-80.1% (one run 75.1%) |

The thread's own share fell by about 1.7 points and the macbox kernel time by
about 2.2 points, in every run. The mean score rose by 0.0046 (+2.2%). The
scatter in both rows comes from the first 1.5 s of the window: the Return
that starts the test is input, so desk polls the window on its interactive
schedule while Speedometer redraws, and takes 1-28% of those 1.5 s from run
to run. After that the Mac's share is 2-2.5 points higher with the quiet
scan (the run at 75.1% had desk's start late in its window). The one
minimised run (0.184 against 0.182-0.191) cannot show a difference this
size. Not measured on a real SE/30, IIcx or Quadra; on the Quadra each wake
is several times cheaper.

The bench's later key presses and its restoring click after a long quiet
spell reached the Mac at once, as designed. Nothing was run in QEMU.

## The minimised start

A CPU test with the Mac minimised scored below the same test with the
window visible (0.185 against 0.209 on the Snow SE/30, round 3 of
`out/030-round3/PLAN.md`), although a minimised Mac costs desk nothing
once it is in the Dock. The difference is the minimise itself: on the
16 MHz 68030 with a 1-bit screen it kept desk, the Finder and the disk
busy for about 2.6 s, and the bench minimises at the start of the test.

Where those seconds went on main (e1a64d8, three runs, CPU seconds from
1.5 s before the scored window to 2 s into it, profile samples times the
sample interval):

| | CPU s |
|---|---:|
| desk, all | 1.55 |
| `display_present` (8-bit shadow to the 1-bit frame buffer) | 0.66 |
| `outline_io` (the zoom rectangles) | 0.19 |
| desk in the kernel (timers, page faults, reclaim) | 0.34 |
| kworker (`macscsi_pread`: pages read back over SCSI) | 0.27 |
| deskfinder, nearly all in the kernel (read-ahead, reclaim) | 0.20 |
| kswapd | 0.09 |

One copy of the whole screen to the frame buffer took 0.30 s (eight
table lookups for each byte, about 216 cycles). The zoom drew its three
rectangles one pixel at a time through a function call, about 0.05 s for
each pass, and a minimise made eight or more passes: the first outline
was drawn before the repaint, and each of the two paints under it (the
Dock, then the whole screen with the Dock again) took it off and put it
back.

What changed (all in desk, each with its own switch,
[desktop.md](desktop.md#5-a-mac-in-a-window), "Minimising on a slow Mac"):

- **One paint.** A minimise paints the screen once and starts the zoom
  on the finished picture.
- **A zoom spaced by its cost.** desk times each step of the zoom with
  the clock and waits four times that long before the next: a quarter of
  the processor at most, the frames in between skipped, the same end
  time. Too slow for a second step, the zoom is one picture of its
  middle. A fast display draws every frame as before.
- **Outline passes without a call for each pixel**: a 256-entry ink
  table for the call and a pointer along the row.
- **1-bit runs.** `display_present` reuses the byte of a repeated group
  of eight pixels, in a loop of two long compares and a store (about 45
  cycles a byte against 216). Rows of desktop pattern, window white and
  title bars repeat; text and pictures do not and cost about a tenth
  more. This applies to every copy to a 1-bit screen.
- **The window manager's code stays in memory** (`src/pin.h`): the link
  puts `display.c`, `wm.c`, `gfx.c` and `deskc.c` between two markers and
  desk locks that range, about 108 K, with `mlock()`, within 1/64 of
  memory and 256 K at most.

`/etc/desk/no-zoom-pacing`, `/etc/desk/no-present-runs` and
`/etc/desk/no-pin` (or `DESK_NO_ZOOM_PACING`, `DESK_NO_PRESENT_RUNS`,
`DESK_NO_PIN`) turn the parts off one by one. `/etc/desk/pin-trace` or
`DESK_PIN_TRACE` logs which pages of the program came back
from the disk after each change of the front window.

### Measurements

Snow SE/30 bench (docs/snow-bench.md: 16 MB, `mac_ram=16M`, Speedometer
4.02 CPU, the faithful ADB model, model time; not a real Mac). `base` is
main f48ab3f and `c5g` the same tree with this change (9fbc707), each built
from its own tree with every userland source touched first, so neither
image holds the other's objects. The runs alternated, both tests in each
run.

| | base | this change | difference | Welch t |
|---|---|---|---:|---:|
| minimised score | 0.170, 0.184, 0.171 | 0.182, 0.190, 0.191 | | |
| **mean (sd)** | **0.175** (0.008) | **0.188** (0.005) | **+0.013** (+7%) | 2.4 |
| visible score | 0.207, 0.212, 0.206 | 0.214, 0.214, 0.213 | | |
| **mean (sd)** | **0.208** (0.003) | **0.214** (0.001) | **+0.005** | 2.8 |

Runs of one image differ by up to 0.015 minimised, so three runs a side
show the gain but not its size exactly. Where the scored window starts
after Cmd-M moves by up to 1.2 s from run to run, and with it how much of
the minimise falls inside the window. The same 4 s from the Cmd-M key in
every run (`out/030-round4/c5/episode.py`, CPU seconds, means of the three
runs) do not depend on that:

| first 4 s after Cmd-M | base | this change |
|---|---:|---:|
| Mac code | 1.04 | 1.75 |
| desk, all | 1.50 | 0.67 |
| of it `display_present` | 0.69 | 0.23 |
| of it `outline_io` | 0.22 | 0.02 |
| of it in the kernel | 0.31 | 0.23 |
| deskfinder | 0.24 | 0.25 |
| kworker (pages read back) | 0.34 | 0.34 |
| kswapd | 0.15 | 0.13 |

desk's share of the minimise fell by 0.8 s of the 16 MHz processor, and
the Mac got 0.7 s of it. The disk side did not change: the pages read back
at a minimise are the Finder's (it redraws its desktop window) and libc's,
not the window manager's. A trace (`DESK_PIN_TRACE`) found 62 pages read
back, none of them in the locked range of 108 K. So the pin costs that
memory and did not help on this bench; it is kept, with its switch,
for a Mac that runs a full-screen Mac long enough for the window
manager's own code to be dropped. Not done: a smaller read-ahead on the
root disk, and why the Finder redraws at a minimise.

The visible score rose too: the 1-bit copy is cheaper wherever desk
draws (desk 5.9% of the visible window on base, 3.2% here, one run each).

Not measured: a real SE/30, IIcx, LC II or Quadra, and a screen of more
than one bit (only the zoom pacing and the single paint apply there).
Host tests: `make -C desktop test` (`test_display` compares the run copy
with the plain one, `test_render` the minimise, `test_pin` the budget).
Results: `out/030-round4/c5/`.

## What a signal and a page fault cost on a IIcx (patch 0230)

On a Macintosh IIcx (68030 at 15.67 MHz, 68882, no external cache), a
user-level microbenchmark (`tools/speed/trapcost.c`, built with
`-m68030 -O2 -static`) measured the following. The kernel was p0f4eb501
and the load average 1.4. Timings come from CLOCK_MONOTONIC, whose
resolution on the IIcx is 327 us (the VIA timer's high byte), so each
figure is a whole number of 327 us steps:

| per operation | min | median |
|---|---:|---:|
| getpid | 65 us | 65 us |
| kill() of itself, with a handler | 1.96 ms | 2.29 ms |
| SIGILL from an A-line, handler skips it | 1.96 ms | 2.29 ms |
| write fault on a fresh anonymous page | 1.31 ms | 1.63 ms |
| read fault (zero page) | 0.65 ms | 0.65 ms |

The minimum equals the median within a step, so the cost is the CPU's
own and not time lost to other tasks. QEMU q800 with `-icount shift=0`
counts the instructions. A kill() with its handler takes about 5,600,
a SIGILL 5,350, a write fault 3,000 and getpid 110-160. Kernel code on
the IIcx runs at about 7 clocks an instruction: getpid's 130
instructions take 65 us. `cachetest` gave 49 cycles for a 16-`addq`
loop, 13-15 for a data read miss and 7 for a store. At that rate the
5,600 instructions are the 2 ms, so the signal path was simply long.

The `-d exec` profile of 200 kill()s (`qprof.py` and `tbprof.py` in
`out/030-trap-cost/`):

| where | share |
|---|---:|
| `new_slab` | 19.4% |
| `memset` | 10.2% |
| `__generic_copy_to_user`, `__generic_copy_from_user` | 5.7% each |
| page allocator (`get_page_from_freelist`, `__free_frozen_pages`, `free_frozen_page_commit`) | 6.2% |

SLUB_TINY (config/kernel.fragment, for 10 MB machines) gives an empty
slab back to the page allocator at once. Each signal allocates its
sigqueue from an empty cache, which takes a new page and builds its
freelist. Freeing the sigqueue then frees the page again. Patch 0230
keeps up to two empty slabs per cache. `slab_tiny_min_partial=0` on the
kernel command line restores the old behaviour.

Same kernel (p359a0cee), QEMU, instructions per operation over 200:

| | `slab_tiny_min_partial=0` | default (2) |
|---|---:|---:|
| kill() with a handler | 5,605 | 3,879 (-31%) |
| SIGILL from an A-line | 5,356 | 3,646 (-32%) |

With the full initramfs at a 32 MB shell prompt, Slab is 2,104 kB
against 2,080 kB, so the patch costs 24 kB. If the IIcx's time scales
with the instruction count, a signal should take about 1.35 ms instead
of 1.96 ms, but this has not been measured on the IIcx yet. Page faults
are not helped: a write fault and a read fault take 3,051 instructions
on p359a0cee and 2,986 on p0f4eb501, with no slab work in either. Their largest part is `clear_page` (memset, 45%), which
is bound by the IIcx's memory bus.

`memset` in the signal path is mostly CONFIG_INIT_STACK_ALL_ZERO (the
`allnoconfig` default). It zeroes the locals of `setup_frame`,
`restore_sigcontext`, `do_notify_resume`, `sys_kill`, `clear_siginfo`
and others, about 500 instructions (9%) per signal. Turning it off
(CONFIG_INIT_STACK_NONE) would save that, but it is a hardening
trade-off and needs a full rebuild, so it is left for a separate change.

## The lean tick (patches 0176-0180, the lean level-1 handler)

Round 5's design (`out/030-round5/DESIGN.md`) took the Mac thread's 60 Hz
tick apart from Snow profiles: about 40,000 kernel cycles and 4,000 cycles of
MacBox's own code per tick, 17% of the scored window. These changes take out
the parts of it that do nothing on a uniprocessor 68030 with no real-time
tasks, no cgroup statistics reader and, most ticks, no timer due. Each has an
off switch, and none changes what the Mac or Linux sees.

| patch / file | what | off switch |
|---|---|---|
| 0176 | `__timekeeping_advance()` copies only the fields a plain tick changes to the real timekeeper, and recomputes the ktime bases only when their second moved, instead of `timekeeping_update_from_shadow()`'s full copy and two 64-bit multiplies. A tick that sets a clock (leap second), adjtimex and every other caller keep the full copy | `timekeeping_shadow_full=1` (kernel, also at run time in `/sys/module/kernel/parameters/`) |
| 0177 | the periodic tick's `hrtimer_run_queues()` returns without reading the clock or walking the queues when no hrtimer is due within three ticks; `expires_next` is kept exact in low-resolution mode for that | `hrtimer_lowres_skip=0` (kernel, also at run time) |
| 0178 | no cgroup base CPU time accounting (see [sched-overhead.md](sched-overhead.md)) | `cgroup_cputime=on` (kernel) |
| 0179 | the fair server runs only beside a real-time or deadline task (see [sched-overhead.md](sched-overhead.md)) | `fair_server=on` (kernel) |
| 0180 | no TCP orphan count timer on a uniprocessor kernel: `tcp_too_many_orphans()` reads the one counter | `tcp_orphan_timer=on` (kernel) |
| `third_party/basilisk/src/emul_op.cpp`, `macbox/basilisk/audio_macbox.cpp`, `nubus_pt.cpp`, `third_party/basilisk/src/timer.cpp` | the level-1 interrupt EMUL_OP: no `AudioInterrupt()` call with sound off, `AudioInterrupt()` returns before building a block when nothing plays or records, no `NubusPassthroughInterrupt()` call without a slot interrupt, no test of the seven other interrupt flags when only the 60 Hz one is set; `TimerInterrupt()` keeps the earliest Time Manager task between ticks while the queue does not change | `MACBOX_LEAN_IRQ=0`, `/etc/macbox/no-lean-irq` or the boot word `nomacleanirq` |

`timekeeping_shadow_check=1` (kernel, also at run time) is a test aid for
0176: after every fast update it recomputes the bases the old way and
compares the two timekeepers byte for byte, and warns once if they differ.

0177 cannot skip a tick while a POSIX timer is due every tick, which is how
the Mac's interrupt was paced before the tick-paced interrupt (C2,
`perf/030-tick-paced-virq`). Without C2 it saves almost nothing; its figures
below are its own ledger lines, not its share of the score.

Snow SE/30, 16 MB, faithful-ADB snowdrive, Speedometer 4.02 CPU, snow-bench
n=1 per run, runs alternated, model time. These are not real-Mac figures.
"all off" is the same kernel and the same initramfs, booted with
`timekeeping_shadow_full=1 hrtimer_lowres_skip=0 cgroup_cputime=on
fair_server=on tcp_orphan_timer=on nomacleanirq` (macbox reads the last
word from `/proc/cmdline`): every item off through its own switch, the
patched code still in the kernel. Branch at 2db209a (on main babda42), without C2:

| | all off | lean tick | difference | Welch t |
|---|---|---|---:|---:|
| visible | 0.224, 0.222, 0.221: 0.2223 (sd 0.0015) | 0.225, 0.224, 0.227: 0.2253 (sd 0.0015) | +0.0030 (+1.3%) | 2.4 |
| minimised | 0.191, 0.191, 0.165: 0.1823 (sd 0.0150) | 0.202, 0.191, 0.192: 0.1950 (sd 0.0061) | +0.0127 | 1.4 |

The visible gain is within the ~0.007 run-to-run noise of earlier rounds at
n=3; the minimised one rests on the one low "all off" run (0.165), and
without it the two sides differ by 0.004. The profile ledger (the Mac
thread's kernel cycles per 60 Hz tick, visible, three runs a side,
`out/030-round5/tick/ledger/`) shows where it comes from:

| step | all off | lean tick | difference | item |
|---|---:|---:|---:|---|
| timekeeping advance (+ its `memcpy`) | 7,630 | 6,643 | -987 | 0176 |
| clocksource reads (`mac_read_clk`) | 852 | 675 | -177 | 0177 |
| process accounting, cgroup rstat | 2,192 | 1,185 | -1,007 | 0178 |
| scheduler tick (`update_curr`, fair server) | 4,830 | 4,038 | -792 | 0179 |
| hrtimer queues, POSIX timer re-arm | 7,467 | 7,111 | -356 | 0177 |
| ... `__hrtimer_next_event_base`, `ktime_lowres_none_due` | 0 | 772 | +772 | 0177 |
| timer-wheel softirq | 839 | 276 | -563 | 0180 |
| everything else | 15,489 | 15,380 | -109 | |
| **total** | **39,299** | **36,080** | **-3,219** | |

-3,219 cycles of a 260,469-cycle tick is 1.2% of the window, +0.0028 on
0.222: the measured +0.0030. Without C2 the Mac's POSIX timer is due every
tick, so 0177 never skips and its recompute of `expires_next` after each run
costs about 250 cycles a tick net; with C2 most ticks have nothing due and
the design ledger expects -1,200 to -1,600. MacBox's own code in the Mac
thread is 3,588 and 3,598 cycles a tick: `AudioInterrupt()` (203) and
`NubusPassthroughInterrupt()` (122 to 14) drop out of the profile, and the
rest moves within the sampling noise, so the lean level-1 handler is not
visible in these runs.

QEMU (q800, `-icount shift=6`, 128 MB, `-audio none`; function only, QEMU
timings are not a 68k Mac's): `clock-probe.sh` 120 s gives Mac Ticks
60.14-60.18/s (100.0% of 60.15) with the kernel timer agreeing, lean and
all off; `timekeeping_shadow_check=1` reported no difference for about four
minutes including a `settimeofday()` of +1 h and back. TIMER softirqs fell
from 10.4/s to 1.7/s (0180). Sleeps of 5 ms to 0.5 s with
`hrtimer_lowres_skip` 1 and 0 (two rounds each, totals over `/proc/uptime`)
with the Macs stopped by SIGSTOP: the averages differ by at most 3.7 ms, in
both directions and as much for the short sleeps, where the skip cannot apply,
as for the long ones; no lateness of a tick (16.7 ms) appears, and none after
a clock set of +1 h. Every sleep there took about 55-65 ms longer than asked:
the shell loop's own cost under `-icount`, so the test bounds a systematic
lateness at a few milliseconds, not below. Merged head 4823124: Mac Ticks
60.16/s, kernel timer 60.06/s, VERDICT agree; TIMER softirqs 1.85/s;
`macbox-main` usage 0; no warning with `timekeeping_shadow_check=1`.
Not tested: adjtimex (BusyBox's applet crashes in this image, so the
frequency-adjust path of 0176 ran only in its full-copy branch by code
reading), the TCP orphan path (the test made no orphan), a real Mac.
Results: `out/030-round5/tick/`.

## The hrtimer run at the tick's clock read (patch 0240)

A timed wake costs the Quadra 610 about 1.19 ms, about 29k cycles. By the
QEMU counts and a cache model, most of that is the I-cache refill of an
18 KB path (`out/wake-path/`). With 0177 a thread that sleeps 20 ms in
`poll()` still makes three full hrtimer runs. 0177 skips only when nothing
is due within three ticks of the coarse time, and each run reads the VIA
again although the same tick's `update_wall_time()` read it a few
microseconds before.

0240 keeps that read in the timekeeper (`tick_cycles`, `tick_jiffies`);
call its time R. Ticks with nothing due within 1.125 ticks plus a window W
of the coarse time are still decided by 0177's check. The read is less than
one interval past the coarse time: a tick, about 1.1 at most with
`ADJ_TICK`. For the one or two ticks before an expiry,
`ktime_get_update_offsets_tick()` turns the read into R without a new read,
and then:

- **nothing due by R + W** (every hard expiry later, no base's first timer
  past its soft expiry): the tick is skipped, with no read;
- **something due at R:** the queues run at R, and if anything else is then
  due by R + W, the clock is read and they run again;
- **otherwise:** the clock is read and the queues run, as with 0177.

W (`hrtimer_lowres_tick_window_us`, a sixteenth of a tick: 625 µs at
100 Hz, 1041 µs at 60 Hz) covers the time from the tick's read to its
hrtimer run (the rest of the timekeeping update and the process
accounting), plus the 327 µs step of the VIA clock, which ignores the
counter's low byte. A timer due in that time is run by a fresh read, as
with 0177. One due later than R + W would not be due at a fresh read
either. So while W is longer than that time, every timer runs at the same
tick as with 0177. With W = 0 a timer due between the read and the run
waits a tick.

No timer runs early: the read is never later than now, and 0002 keeps the
VIA clock from going back. A clock set, a clocksource change and resume
move `tick_cycles` on with `cycle_last`. A read from another jiffy is
refused, and a `clock_was_set_seq` change takes a fresh read, as with 0177.

The cheap check compares hard expiries. It misses a timer whose soft
expiry has passed only if its slack is more than 0.125 tick, up to 1.125
ticks plus W, depending on the read's phase, which is fixed at boot. Such a
timer runs a tick after its soft expiry, never after the tick past its hard
one. `poll()` and `select()` get 0.1% of the timeout as slack, so only
polls longer than about 1.25 s at 100 Hz (2.1 s at 60 Hz) can be affected,
and only on some boots. 0177 has the same for a slack of more than about
two ticks.

QEMU q800, `-icount shift=6`, the quadra kernel booted with
`hrtimer_lowres_tick_clock=0`, the defaults and
`hrtimer_lowres_tick_window_us=0`, wakepath plugin and `wakecnt -n 400 -t
20 -r 3`, thread waker, per wake over the background (counts, not timings
of a 68040):

| | 0177 (`tick_clock=0`) | 0240 | 0240, W = 0 |
|---|---:|---:|---:|
| kernel instructions | 5,087 | 4,941 | 4,688 |
| kernel I-line misses (model) | 1,161 | 1,137 | 1,070 |
| kernel D-line misses (model) | 329 | 307 | 318 |
| I/O accesses (VIA1, in `mac_read_clk`) | 10.0 | 5.7 | 4.0 |
| `ktime_get_update_offsets_now` from `hrtimer_run_queues` | 3.0 | 0.91 | 0 |
| `ktime_get_update_offsets_tick` from `hrtimer_run_queues` | 0 | 2.0 | 2.18 |
| background, kernel instructions per million guest instructions | 15,853 | 15,897 | 15,888 |
| proc waker, kernel instructions | 5,258 | 5,228 | 4,858 |

The background is noise (about ±100). In QEMU the waker re-arms within
625 µs of the tick's read. So with the default W, the tick before the
expiry still reads the clock in nine wakes of ten. With the wake-path
model's costs (CPI 1.5, 13 cycles a line fill, 6 a writeback, 40 a VIA
access) the default saves about 1.0k cycles a wake and W = 0 about 2.2k
(90 µs of the 1.19 ms). By the wake-path analysis a Quadra re-arms about
1 ms after the tick, outside the window. Then the default should save
close to the W = 0 figure. That has not been measured.

Three earlier versions were counted the same way:

- **Every tick converted the read.** It saved 825 instructions a wake but
  cost about 95 a tick.
- **The cheap check took a margin of one interval and compared hard
  expiries only.** It saved 605 instructions and 123 I-line misses a wake,
  about 3.2k cycles. But a timer then ran at the first tick after its hard
  expiry, not its soft one. In a 60 Hz loop of whole-tick sleeps that
  moved every wake a tick later.
- **No window (W = 0 now).** A timer due between the tick's read and its
  run waited a tick.

Sleeps were run on both kernels, switched between the three settings at
run time in one boot, three rounds in rotated order, under
`timekeeping_shadow_check=1`, with `-icount shift=6,sleep=off` so that
virtual time does not follow the host:

- **Loop:** nanosleep, `poll()` and absolute
  `clock_nanosleep(CLOCK_MONOTONIC)` of 5 ms to 0.5 s, each re-armed right
  after the last wake, then again after a random busy spin of up to a tick.
- **Scan:** 300 sleeps each of absolute `clock_nanosleep`, `ppoll()` (which
  has slack) and nanosleep, to t0 + 1, 2, 6 or 12 ticks + i/300 of a tick.
  The expiries cover every phase of the tick, including the read-to-run
  time. Each wake is checked against its absolute `CLOCK_MONOTONIC` target.
  For nanosleep that is the only way to see an early wake, because
  `CONFIG_TIME_LOW_RES` adds a jiffy to it.

Results:

- **Early wakes and warnings:** no sleep woke early on either kernel, and
  `dmesg` had no warning.
- **Scan:** on both kernels, each of the 300 points of each kind woke at
  the same tick in every round on all three settings, except one absolute
  sleep in one 0240 round at 100 Hz, a tick later. Mean lateness of the
  absolute sleeps: 5.28 to 5.29 ms (100 Hz), 8.38 ms (60 Hz), for all
  three.
- **Quadra kernel (100 Hz) loop:** the three settings agree, with and
  without the spin, except the 5 ms nanosleep, whose phase varies: 15.2,
  15.2 and 14.7 ms without the spin.
- **Portable kernel (60 Hz) loop:**
  - With the random spin, the three agree to within 0.4 ms per row.
  - Without it, the sleeps of a whole number of ticks are decided by the
    clock's 327 µs step, not by 0240. At 60 Hz a tick is exactly 51 steps
    (13,056 VIA cycles), so the step grid is locked to the tick. A
    nanosleep of whole ticks re-armed right after a wake expires one step
    after the tick's read, or in the same step, depending on whether a step
    boundary falls between the program's clock read and the kernel's arm,
    and on ns rounding. A timing change of about 20 µs flips that.
    0240 makes the wake path that much shorter.
  - In one boot, nanosleep of 50 to 500 ms averaged 33.3 to 33.5 ms late
    with 0240 (W at the default or 0) and 16.7 to 29.4 ms with 0177. In a
    second boot (`portable/boot2/`) nearly all were 16.7 ms on all three.
    Of the 24 whole-tick nanosleeps, 2 (default) and 1 (W = 0) woke a
    tick later with 0240, and none with 0177.
  - Moving the re-arm in steps of about 20 µs (a busy loop of 150
    iterations more each time, 40 steps of three sleeps) gives the same
    curve for all three settings. 3, 4 and 2 of the 120 sleeps woke at the
    first tick, and the means are 32.4, 32.2 and 32.5 ms.
  - A debug ring in `hrtimer_run_queues()` (a separate build, not part of
    the patch) recorded the whole-tick nanosleep. At the first tick that
    could take it, 0240 took the slow way. The fresh read was in the same
    step as the tick's read and the expiry one step later, so neither
    setting ran it there. In that boot 0177 and 0240 both woke 33.3 ms
    late.
- **Clock sets, all three settings:**
  - A set of +1 h woke a `CLOCK_REALTIME` sleeper due at the set one tick
    later.
  - A sleeper due 1 s after the set was not early.
  - A set of -1 h did not wake a sleeper that it had moved an hour away.
  - A sleeper armed after that set woke 1.5 s plus at most a tick later.

Results: `out/wake-path/patches/0240-fix/` (`quadra/`, `portable/`;
`dbgk/` is the debug build). The earlier versions are in
`out/wake-path/patches/0240/` and `0240-030/`.

Not tested: a real Mac, and so the real read-to-run time, which W must
exceed; adjtimex, leap seconds, suspend and a clocksource change, which
were only read in the code; a NO_HZ or SMP kernel. The Quadra A/B is
`wake-probe -l reg -m thread -t 20`, with `hrtimer_lowres_tick_clock` 0
and 1, and `hrtimer_lowres_tick_window_us` at the default and 0, all
switched between rounds without a reboot. The model expects 40 to 90 µs
less a wake.

## personality_test on a real 68030 (IIcx, patch 0235)

On a Macintosh IIcx (68030 at 15.67 MHz, 68882, 60 Hz kernel, kernel
p0f4eb501 of `macbox/iicx-030-crash`), `personality_test --asm 200` failed
four checks and then died with SIGSEGV. Snow and QEMU passed the same test.
There were three causes: one in the kernel and two in the test.

**The SIGSEGV was a kernel oops in mactrap.** dmesg on the IIcx:

    Unable to handle kernel access at virtual address f02f1f1a
    PC: [<0000666e>]  Frame format=A ssw=0709 daddr=c0000ffc dobuf=00000001
    Code: ... 0ea9 3800 000c 200f <0280> ...

The faulting store was `.Lmf14` (the `n_ipl0` counter on a read-only page,
the "[mf14]" fault test). D0 held the stack pointer, so the `MOVEL %sp,%d0`
after the store had already run. The frame's PC was the `ANDI` after that,
which has no exception table entry. A 68030 keeps running instructions
while a write is on the bus, and its format $A frame holds the PC of the
first instruction that has not run. The second exception table entry per
store (`.LmfNn`, the next instruction) was written for the 68040, which
reports the next instruction before it runs. On a 68030 the frame can be
further on, and the instructions in between have run. After `.Lmf5`,
`.Lmf10` and `.Lmf17` that is a `MOVE An,USP`.

Patch 0235 puts a NOP after every MOVES store of the fast path on a kernel
with 68020 or 68030 support. A NOP does not start until every pending bus
cycle has completed, so the fault is taken at the NOP (`.LmfNn`, which is
in the table), and nothing after the store has run. `.Lmf8` gets its own
entry. A 68040-only kernel is unchanged. `tools/speed/check-mactrap-extable.py`
now also checks for the NOP: with `--sync`, or whenever any store in
mactrap is followed by one, every store must be. With `--sync` it reports
all 7 stores of p0f4eb501 as having no NOP. On p272aeb46 (with 0235) all
7 stores are followed by a NOP and no entry is missing. Each NOP costs a
68030 a few clocks beyond the write it waits for. An A-line trap passes
two to four of them, which is under 1 us of its 39 us. QEMU and Snow restart a faulting store
precisely, so this case cannot be forced in an emulator.

**The four failures were the test**, and all of them came from timing.
On the IIcx a signal delivery takes about 2 ms, and a line printed to the
terminal takes longer than a 16.7 ms tick:

- *frame fault: nothing committed* and *pacing: heartbeat follows the
  periods* read the counters live, after a `printf`, and a tick arrived
  during it (intflags 1, periods 177 -> 178; heartbeat 69 against 66
  periods). Each value is now read once, with SIGUSR1 blocked, before
  the printf. In the frame fault test, count-only mode is also set before
  the flags are cleared.
- *A7 outside the limit: counted by the kernel, no frame* and *flags and
  pending level raised* found one Mac frame (n_virq 180 -> 181)
  whose PC was in `tick_stop_alarm`. The tick tests' SIGALRM handler runs
  on the alternate signal stack, which lies below the A7 limit. A tick
  taken at its first instruction had a Mac frame pushed onto it: the kernel
  was right, since A7 was "in Mac RAM". The alarm handler now masks
  SIGUSR1. macbox's own handlers run above its limit.

`PT_SKIP_FAULTS=1` leaves out the fault tests, so that the rest of the test
can run on a 68020/030 kernel without 0235. `PT_MINBATCH=1` adds the
fastest of 40 batches of 150 for each fast-path operation. The means of
the normal benchmark include time lost to other tasks, and on a IIcx with
macbox and the desktop running that is most of it.

IIcx, kernel p0f4eb501 (without 0235), `PT_SKIP_FAULTS=1`, user level, load
average about 2:

| per operation | IIcx mean (200) | IIcx fastest batch | Snow SE/30 (section 5) |
|---|---:|---:|---:|
| A-line, RTS return | 220.6 us | 39.2 us | 54.0 us |
| A-line + RTE | 259.8 us | 74.1 us | |
| SR op (ORI/ANDI) | 83.3 us | 38.1 us | 47.8 us |
| MOVE SR / ORI / MOVE SR (3) | 204.2 us | 224.4 us | 145.3 us |
| EMUL_OP $7123 | 228.8 us | 39.2 us | 50.3 us |
| getpid | | 67.5 us | |
| empty loop | | 2.2 us | |

The fast path on the IIcx costs about as much as `getpid` or less, and
less than the 25 MHz SE/30 model in Snow. The exception is the
three-instruction MOVE SR sequence, which costs twice its three traps.
The slow path (SIGILL) took 2.8 to 5.7 ms per trap in the same run.

## A Line-A entry of its own (patch 0237)

Line-A is the most frequent trap of a macbox. The Quadra 610 takes about
4,500 a second at 16-18 us each, so about 7 % of all CPU time. Before
0237 it entered at `mactrap`, together with the privilege violation, the
illegal instruction and TRAP #n. That meant eight scratch registers, the
flags and vcpu pointer loaded through `thread_info->task`, a
format/vector dispatch, and taken branches to `.Lmac_aline` at the far
end of the routine and to the shared counter code. One A-line touched
about 17 instruction cache lines.

Patch 0237 points vector 10 at `mac_aline` (entry.S). It sits after
`mactrap` and before `ret_from_fork` and starts on a 16-byte line. The
common case is one straight run with five scratch registers, about
11 lines. The vcpu pointer and flags come from two `thread_info` fields
in the line that holds the TIF flags:

- `macos_avcpu` is the vcpu block when `F_FASTASM` and `F_ALINE` are
  both set, else 0;
- `macos_aflags` is a copy of the flags.

`macos_publish()` (macos.c) rewrites them wherever `thread.macos_vcpu`
or `macos_flags` change:

- ENABLE and DISABLE;
- exec (`flush_thread()`);
- a CLONE_VM thread or a kernel thread (`copy_thread()`).

A forked child copies them with the rest of `thread_info`.

The results are those of `mac_fast()` for `VEC_LINE10`, which stays the
portable C reference. The asm path pushes the same frame at A7-8, sets
PC = vbr[10] and leaves the virtual SR unchanged. It counts the same,
and it leaves the same cases to the C path: real trace, virtual user
mode or trace, an unmasked pending level, a zero or odd handler, and a
fault before the commit.

Estimated gain on a 68040: 50-110 cycles per A-line, about 1-2 % of CPU.
This is an estimate from cache lines and instruction counts. It has not
been measured on the Quadra.

`tools/speed/check-mactrap-extable.py` now checks `[mactrap,
ret_from_fork)`. This is the range of the MacBoxSamples "mactrap"
bucket (via.c), which therefore counts both entries. The checker also
requires `mac_aline` to start on a 16-byte line. The old range ended
at the next global symbol, so it would have stopped at `mac_aline`
(0x63c8-0x6760 on q0a78ebaa) and skipped the new table entries.

`personality_test` has five new cases:

- **Equivalence.** The same 240-trap A-line workload with and without
  `F_FASTASM` must give identical counters, frames, CCR values,
  interrupts and declines. The workload covers IPL 0/1/3/7, a pending
  level 2, every CCR value, an unreadable table and an odd handler.
- **CLONE_VM thread.** A thread that has not registered gets SIGILL for
  an A-line. After it registers its own block, it gets the fast path
  without touching the parent's counters.
- **PTRACE_SINGLESTEP.** Stepping over an A-line stops with SIGILL at
  the A-line, with A7 unchanged and no frame pushed (traced: the C path,
  `trap_c`). The next untraced A-line is fast again.
- **The assembly entry is used.** The equivalence workload would also
  pass if `mac_aline` declined every A-line to the C path. No counter
  tells the paths apart, and one would cost every trap. So the test
  counts the A-lines done in 16 `ITIMER_PROF` ticks with and without
  `F_FASTASM`. It alternates the two, takes the best of 5 and requires
  the assembly path to do 1.1 times as many. A decline costs more than
  the C path alone, so a broken `mac_aline` cannot pass. In QEMU q800
  the ratio was 1.30-1.74 in 6 runs (12 measurements). Tracing `mac_aline` with
  `-d exec` slows the assembly path to 0.4 and the check fails, as it
  should. A first version (8 ticks, best of 3, 1.25) failed 2 of 4
  runs on a busy host, at 1.10 and 1.15.
- **Signals during A-lines.** A tight A-line loop with known values in
  d0-d6 and a0-a5 runs while `ITIMER_PROF` fires every tick. Most ticks
  land in the kernel's A-line code, so the signal is delivered on the
  way out of a fast A-line, through `mac_aline`'s `.Lma_work` exit. The
  handler checks the registers. When it interrupts the vbr[10]
  handler's first instruction, it also checks the A-line's frame on the
  guest stack. QEMU exec traces of `personality_test 200` count 155
  `.Lma_work` exits on the quadra kernel and 124 on the portable one.
  Before this case there were none.

The checks behind those figures:

| test | result | evidence (`out/kentry/aline/`) |
|---|---|---|
| System.map | `mac_aline` at 0x6760 (quadra q0a78ebaa) and 0x66b0 (portable p6849751a), both 0 mod 16, both between `mactrap` and `ret_from_fork` | `systemmap-placement.txt` |
| extable checker, quadra | 15 loads, 9 stores, 33 entries (baseline 25), 0 missing | `extable-quadra.log`, `extable-baseline-quadra.log` |
| extable checker `--sync`, portable | the same, and all 9 stores followed by a NOP | `extable-portable-sync.log` |
| `personality_test 2000` on QEMU q800, quadra kernel, C and `--asm` | PASS both paths, 356 ok, 3 runs | `qemu-0237-quadra-pt-run*.log` |
| the same, portable kernel | PASS both paths, 3 runs (and 1 of 4 earlier runs failed a tick test, below) | `qemu-0237-portable-pt-run*.log`, `old-n0/` |
| the same test source on the kernel before 0237 (quadra) | PASS both paths, identical equivalence line and kernel counters | `qemu-baseline-quadra-pt.log` |
| counters per path, before and after 0237 | `aline=68 slow=16` on both paths; `ipl0` 567 (C) and 2585 (asm) on both kernels | `counters-summary.txt` |
| `personality_test 2000` with the speed and signal cases, QEMU q800 | PASS both paths, quadra 4 runs, portable 2 runs; assembly/C 1.30-1.74 | `fix2/` |
| QEMU `-d exec` trace of `personality_test 200` | TB starts: quadra `mac_aline` 72841, fast `rte` 29710, `.Lma_work` 155; portable 75350, 31238, 124 | `fix1/exec-counts.txt` |
| desktop and Bluebox (System 7.5.3) on QEMU q800, quadra kernel | Finder in the Bluebox window (`showmac`); macbox flags 7f (`F_FASTASM` on), about 406 A-lines/s, 91,554 by then, declined 6, no oops. An earlier run with the window behind the desktop ran 20 minutes, 551,644 A-lines, no oops | `fix1/boot-quadra*` |
| 0237 made again on top of 0236 (below) | extable 16 loads, 0 missing (quadra; portable `--sync` 9 NOPs); `/proc/m68k_aline_hist` +1000 for 1000 A-lines on each path; `personality_test` PASS both paths, both kernels | `on-0236/` |

The single tick-test failure was *A7 outside the limit: counted by the
kernel, no frame* (patch 0151's test), on the C path of the portable
kernel. A tick posted level 1 between the test clearing `pending` and
the `MOVE #$2000,SR` that starts `spin_virq`, and the interrupt was taken
at that MOVE (PC 0x800032fe). No A-line is involved. That privilege
violation goes through `mactrap`'s unchanged SR path. It did not recur in
the following 3 runs.

With patch 0236 (`/proc/m68k_aline_hist`, branch perf/quadra-gap), 0237
does not apply as it is: 0236 adds the trap-word load and the histogram
count to `mactrap`'s Line-A block, which 0237 removes. Whichever of the
two merges second has to be made again on top of the other. On top of
0236, `mac_aline` counts after the commit, as `mac_fast()` does. It takes
the A-line's PC from the kernel frame before the handler address
replaces it, loads the trap word into D1 with a MOVES.W, and adds 1 to
`m68k_aline_hist[word & $fff]`. A fault on that load skips the count
through its own table entry, like `get_user()` in `mac_fast()`. D1 is
free there, so no sixth register is saved, and the code before the
commit stays as it is. The checker then finds 16 loads.

Still to be checked on real hardware:

- `personality_test --asm` with the fault cases on the IIcx (68030,
  [mf14] and the other store faults with MF_SYNC). QEMU and Snow restart
  a faulting store, so only the static checker covers the 68030 and
  68040 reporting rules.
- `personality_test`'s new speed check on real hardware; the ratio
  should be well above QEMU's 1.3-1.7.
- On the Quadra 610, Speedometer CPU against the kernel before 0237.
  Alternate the two kernels, with at least 3 visible and 3 minimised runs
  each. The MacBoxSamples "mactrap" share should fall from about 8 %.
