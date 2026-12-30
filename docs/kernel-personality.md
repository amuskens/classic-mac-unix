# Kernel "Mac personality": A-line and SR fast path

Patch: `patches/kernel/0001-m68k-add-a-classic-Mac-OS-process-personality-A-line.patch`
(made with `git format-patch` against linux-6.18.68, option `CONFIG_M68K_MACOS_PERSONALITY`).
Test program: `macbox/personality_test.c`.

Status (2026-12-16): **booted and in use on QEMU q800 (68040)**.
`scripts/build-in-container.sh` applies `patches/kernel/*.patch` and
`config/kernel.fragment` enables `CONFIG_M68K_MACOS_PERSONALITY`.
`personality_test` passes all 56 checks, macbox uses the fast path by default
and reaches the Finder desktop with it, and a Toolbox-heavy workload runs 5.5x
faster than on the SIGILL path (section 10). Not yet run on a 68030 (Snow or
real hardware). Results, the macbox side and open problems are in sections 7-11.

## 1. The problem

System 7 expects to run in supervisor mode. In a macbox it runs in user mode,
so two kinds of instruction trap all the time:

| instruction | how often | exception on 68020+ in user mode |
|---|---|---|
| A-line `$Axxx` (every Toolbox and OS call) | thousands per second | Line 1010, vector 10, format $0, PC = the A-line word |
| `ORI #$0700,SR` / `ANDI #$F8FF,SR` / `MOVE SR,-(SP)` / `MOVE (SP)+,SR` (interrupt masking in the Memory Manager, Device Manager, Time Manager, VBL, etc.) | thousands per second | privilege violation, vector 8, format $0, PC = the instruction |

Without help from the kernel, each of these turns into a SIGILL.

### Cost of the current path (per trap)

`trap` (entry.S) → `trap_c` → `force_sig_fault` → (return to user) `do_notify_resume`
→ `get_signal` → `setup_rt_frame` → handler → `rt_sigreturn` → `do_rt_sigreturn`:

| step | work |
|---|---|
| exception, `SAVE_ALL_INT`, `trap_c` | about 30 instructions |
| `force_sig_fault` | sighand lock, a `sigqueue` slab allocation, 128-byte siginfo, wakeup |
| `get_signal` | lock, dequeue, slab free, recalc_sigpending, ptrace checks |
| `setup_rt_frame` | about 680-byte `rt_sigframe`: siginfo (128 B), gregs (72 B), `fsave` plus `fmovem` of FP0-7 (96 B) plus the FPU state frame (28-216 B), sigmask, altstack, retcode. Then `push_cache` (030: two CACR writes), and `set_current_blocked` |
| handler | glibc trampoline plus decode (about 50-100 instructions) |
| `rt_sigreturn` | trap #0, sigmask restore (lock), about 20 `__get_user`, `frestore`, `fmovem`, `mangle_kernel_stack` (memmove of the frame) |

That comes to roughly 2,500-4,000 instructions and about 1 KB of user memory
traffic through `moves`. Estimated cost: **10,000-17,000 clocks on a 68030,
which is 0.65-1.1 ms per trap on a 16 MHz SE/30 or IIcx**, and about
150-250 µs on a 25 MHz 68040.

An earlier QEMU q800 trapbench run gave 365 µs per A-line trap and 1025 µs per
SR operation. That log (`out/test-8/serial.log` at the time) has since been
overwritten by a later boot, so re-run trapbench to reproduce. QEMU timing is
not cycle-accurate. Treat those numbers as relative only.

At 5,000 traps per second, the slow path would need 3-5 times the whole CPU
of an SE/30, so it cannot reach the minimum spec.

## 2. Design

### 2.1 Opt-in: `prctl(PR_M68K_MACOS, ...)`, not `personality()`

```c
prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE,  &vcpu, flags, 0);  /* flags: F_ALINE|F_PRIV|F_STATS|F_CACHE */
prctl(PR_M68K_MACOS, PR_M68K_MACOS_DISABLE, 0, 0, 0);
prctl(PR_M68K_MACOS, PR_M68K_MACOS_GET,     &ptr_or_NULL, 0, 0); /* returns flags */
prctl(PR_M68K_MACOS, PR_M68K_MACOS_TRAPS,   lo, hi, 0);          /* section 2.8 */
```

`PR_M68K_MACOS` is `0x4d61634f` ("MacO"). It is a magic value like `PR_SET_VMA`,
so it cannot collide with the numbered prctls. It reaches the arch code through
an `M68K_MACOS_CTL()` hook in `kernel/sys.c`, the same pattern as
`SET_FP_MODE`/`SVE_SET_VL`.

Why not `personality()`:
- `personality()` holds one 32-bit word of flags. It cannot carry the address of
  the control block, and it cannot return `-EFAULT` or `-EINVAL` for a bad block.
- The personality word survives `exec` (only some bits are cleared) and changes
  exec-domain behaviour (`READ_IMPLIES_EXEC`, `ADDR_LIMIT_*`). This mode must
  never be inherited by an unrelated program that gets exec'd.
- A per-thread prctl with its own validation is simpler to reason about.

Lifetime: per thread (`thread_struct.macos_vcpu`, `.macos_flags`). Only the
thread itself changes it. `exec` clears it (`flush_thread`). A `CLONE_VM` child
and kernel threads start without it, because each thread is its own virtual
CPU. `fork()` keeps it, because the child has its own copy of the block at the
same address.

### 2.2 The virtual CPU block lives in user memory

```c
struct m68k_macos_vcpu {          /* arch/m68k/include/uapi/asm/macos.h, 4-byte aligned */
    __u16 sr;        /* virtual SR system byte (T1 T0 S M 0 I2 I1 I0); the CCR is the real one */
    __u16 pending;   /* bit n = virtual IRQ level n asserted (level triggered) */
    __u32 vbr;       /* virtual VBR: user address of 256 vectors */
    __u32 alt_sp;    /* inactive stack pointer: virtual USP while S=1, SSP while S=0 */
    __u32 reserved;
    __u32 n_aline, n_priv, n_irq, n_slow;   /* only with M68K_MACOS_F_STATS */
    __u32 n_trap;                           /* TRAP #n taken as virtual exceptions */
};
```

The block is in user memory, not in `thread_struct`, so the macbox can read and
change the virtual SR, VBR and pending interrupts with plain loads and stores,
with no syscall. This matters for three things:
- raising a virtual interrupt from a signal handler (timer, input, network);
- emulating `MOVEC VBR` on the slow path;
- later, paravirtual patches in the RAM copy of the ROM that update `vcpu.sr`
  directly and never trap (see section 6).

The kernel loads the first word (SR and pending in one `moves.l`) plus `vbr` and
`alt_sp` per trap. It writes `sr` and `alt_sp` back only when they change.

### 2.3 Entry and dispatch

`vectors[VEC_PRIV]`, `vectors[VEC_LINE10]` and (for section 2.8)
`vectors[VEC_TRAP1..VEC_TRAP15]` point to the new `mactrap` entry.
It is `trap` plus `SAVE_SWITCH_STACK`, because emulating `MOVE SR,D6` or
`MOVE (A3)+,SR` needs the whole user register file:

```
mactrap: SAVE_ALL_INT; GET_CURRENT; subql #4,sp; SAVE_SWITCH_STACK
         pea sp@(SWITCH_STACK_SIZE); jbsr mac_trap_c; ...; RESTORE_SWITCH_STACK; jra ret_from_exception
```

`mac_trap_c()` takes the fast path only if all of these hold:
1. the thread opted in, for this vector;
2. the trap came from user mode;
3. the real SR has no trace bit set, so ptrace single-step keeps its exact semantics;
4. the kernel frame is format $0.

In every other case, and whenever the fast path declines, it calls the
unchanged `trap_c()`, which means SIGILL exactly as before. A task that did not
opt in pays only for the extra six-register `moveml` pair on an exception that
was going to be a SIGILL anyway.

The fast path builds its state in a local context, does all user-memory reads
and writes, and only then commits (vcpu block first, then registers, USP, PC
and CCR). A fault before the commit point leaves the task state untouched.

### 2.4 Line-A

The kernel pushes a 68020+ **format $0** frame on the virtual supervisor stack:

```
A7+0: SR   (virtual system byte | live CCR)
A7+2: PC   (address of the A-line word: the dispatcher reads the trap word at (PC) and adds 2)
A7+6: $0028 (format 0, vector offset 10*4)
```

It then sets the virtual S bit, clears virtual T, and continues at
`vbr[10]`. If the virtual S bit was 0, it first swaps A7 with `alt_sp`, as the
CPU switches from USP to ISP. Before the first handler instruction, a pending
virtual interrupt above the mask is taken, as on hardware. No signal is involved.

The normal kernel does not count individual trap words or expose
`/proc/m68k_aline_hist`. The historical diagnostic patch is archived as
`tools/speed/diagnostics/0236-aline-hist-54213d3.patch`, outside the build
series. It targets main `54213d3` and must be ported to the separate Line-A
entry before use on newer kernels. Its measured findings are recorded in
[quadra-speed.md](quadra-speed.md); they do not justify permanent counting
overhead in the normal kernel.

With that diagnostic patch, every A-line trap delivered this way, by the
assembly fast path or by `mac_fast()`, is counted by trap word in a global
array of 4096 counters (the word's low 12 bits, flag bits included), with or
without `M68K_MACOS_F_STATS`. `cat /proc/m68k_aline_hist` (root) prints
`AXXX count` for each nonzero entry; writing anything to it clears them.
`tools/speed/aline-hist.py before.txt after.txt --seconds N` prints the
traps made between two dumps, most frequent first, with rates. The cost is
one more MOVES load (the trap word) and an `ADDQ` to kernel memory per trap;
it is not yet measured on a real Mac, so a benchmark score from a kernel
with the diagnostic is not comparable with one without it: use such a run for the
trap mix only. Only traps the kernel delivers are counted, summed over all
MacBox processes; a trap handed to macbox as SIGILL (a traced task, or
`M68K_MACOS_F_ALINE` not set) is not.

### 2.5 Privilege violations

If the virtual S bit is 0, the instruction is reflected to virtual vector 8
without decoding it. The real CPU in user mode would trap on it too. If S is 1:

| instruction | emulation |
|---|---|
| `ORI/ANDI/EORI.W #imm,SR` | the new SR's system byte goes to `vcpu.sr` and its CCR to the real CCR |
| `MOVE <ea>,SR` | Dn, (An), (An)+, -(An), d16(An), d8(An,Xn) brief format with scale, abs.W, abs.L, d16(PC), d8(PC,Xn), #imm |
| `MOVE SR,<ea>` | the data-alterable modes above. Dn gets the low word only |
| `RTE` | format $0 (8 bytes) and $2 (12 bytes). Others are declined |
| `MOVE An,USP` / `MOVE USP,An` | `vcpu.alt_sp` |

A change of the S bit swaps A7 and `alt_sp`. A new SR with T1 or T0 set is
declined, because virtual tracing is not implemented. The M bit is stored but has
no effect: there is a single virtual supervisor stack, and Mac OS never sets M.

Declined, so still SIGILL for the macbox: `STOP`, `RESET`, `MOVEC` other than
a CACR write (section 2.7), `FSAVE`/`FRESTORE` other than the two forms below,
`PFLUSH`/`PMOVE`, the full-format index EA, and RTE of formats
$1/$3/$4/$7/$9/$A/$B. On the System 7.5.3 desktop that is a handful per second
(`declined` in the macbox sampler).

**`FSAVE -(A7)` and `FRESTORE (A7)+` (`M68K_MACOS_F_FPUIDLE`, 0x80, patch
0238).** The ROM saves and restores the FPU around interrupt and task code
with these two. With the flag, the kernel does what macbox's SIGILL handler
does for them, on both the assembly and the C path: `FSAVE -(A7)` pushes the
68040 idle frame `$41000000`, and `FRESTORE (A7)+` pops an idle or a null
(`$00000000`) frame. The real FPU is not touched (its state is the process's
own, and Linux saves it at each switch). Any other frame, a guest stack that
cannot be read or written, or virtual user mode is declined as before (SIGILL,
or the virtual privilege violation). Both count in `n_priv`. Only the
privilege violation vector is handled: on a 68LC040, or a 68020/030 without a
coprocessor, `FSAVE` is an F-line trap and the flag does nothing. macbox asks
for the flag unless `MACBOX_KFPU=0` (kernel command line, or
`/run/macbox-switches` for `macbox-local` and `macbox-app`, as `MACBOX_KFLUSH`
in [quadra-mmu.md](quadra-mmu.md)), and on a kernel without 0238 (`EINVAL`)
it retries each `ENABLE` once without it, so that another flag's refusal
(`F_KFLUSH` on a 68030) does not drop it too.

To check on a real Mac that these traps come through vector 8 (privilege
violation) and not line F. The Quadra 610 was sold with a 68040 or a 68LC040,
and on a 68LC040 FSAVE is an F-line trap that this flag cannot see. The
`si_code` alone does not tell the two apart: the math emulator
(`fpemu_unimplemented()` in `traps.c`) reports an F-line FSAVE it cannot
emulate as `ILL_PRVOPC` too.

1. `grep FPU /proc/cpuinfo` must say `68040`. `none(soft float)` means a
   68LC040: the flag does nothing there.
2. Line F leaves a trace: the emulator logs `macbox[PID]: F-line f327 at ...
   not emulated, SIGILL` (rate-limited) in `dmesg`. A privilege violation
   logs nothing.
3. `personality_test` (as root) prints `(FSAVE: si_code 5, FPU present)` (5 is `ILL_PRVOPC`) and
   passes the F_FPUIDLE checks. Without an FPU it prints `FPU none` and skips
   them.
4. On the running desktop, A/B `MACBOX_KFPU=0` against the default with the
   SIGUSR2 sampler: with the flag, the SIGILL count (`traps total`) should fall
   by about the FSAVE/FRESTORE rate and `priv` should rise by as much. A
   `MACBOX_PROFILE=1` run (SIGILL path, so the flag is off) lists the
   `f327`/`f35f` sites and counts in `/var/log/macbox.prof.N` (or
   `macbox.prof.N` in the user's home with `--user`).

What QEMU shows (q800, December 2026): a user-mode FSAVE is a privilege
violation there too (`si_code` 5), and `personality_test` passes on both
paths, on the quadra and the portable kernel. But System 7.5.3 in QEMU runs
just one FSAVE and one FRESTORE on the way to the Finder (System code at
`$24AB0`/`$24AA0`, from a `MACBOX_PROFILE=1` run) and none at idle, so with
the flag the run declines 4 traps instead of 6 and nothing more. QEMU cannot
show the gain, and its FPU (which always saves an idle frame) says nothing
about the frames a real 68040 would save; only the kernel's own `$41000000`
is ever pushed here. The rate and the gain have to be measured on the
Quadra.

### 2.6 Virtual interrupts

`vcpu.pending` bit n means "level n asserted". It is level triggered: the
process sets it and clears it when the emulated device is acknowledged, usually
in the Mac interrupt handler's own I/O, which the macbox emulates. The kernel
delivers the highest level above the mask, through autovector `vbr[24+n]`, with
a format $0 frame, IPL = n, and stacked PC = the next instruction. It does this:
- after any emulated instruction that changes the SR (ORI/ANDI/EORI/MOVE to SR, RTE);
- at every fast-path Line-A entry, and after a privileged instruction is
  reflected to virtual vector 8 from virtual user mode.

It does *not* check after `MOVE SR,<ea>` or `MOVE USP`, which leave the IPL
unchanged. (The uapi header comment now says exactly this.)

Level 7 is masked by IPL 7 like the other levels: there is no NMI edge.

When a host signal raises an IRQ while Mac code runs with a low IPL, the
macbox's signal handler delivers it itself. It sets the pending bit, and if the
interrupted PC is Mac code and the IPL allows it, it pushes the same 8-byte
frame and redirects the ucontext PC. Otherwise the kernel delivers the IRQ at
the next IPL drop. `raise_virq()` in `personality_test.c` is the reference
implementation.

That handler **must run on a sigaltstack (`SA_ONSTACK`)**. On the interrupted
stack, m68k `get_sigframe()` places the 684-byte `rt_sigframe` at
`(usp - 684) & -8`, so the frame ends 0 or 4 bytes below the interrupted A7,
and its last field is `uc_sigmask`. The 8-byte Mac frame written at A7-8 would
overwrite the saved signal mask, and `rt_sigreturn` would then block whatever
signals the SR/PC/vector bits happen to name. More generally, every macbox
signal handler should use a sigaltstack, so that kernel signal frames (684 bytes
or more) never land on the Mac's own stack. Since patch 0150 the
kernel can do this handler's work itself, without the signal frame, where
the result is the same (section 2.9).

**The kernel tick and the Mac's 60.15 Hz.** m68k has no high-resolution
timers, so the macbox's 60.15 Hz timer (the tick signal's POSIX timer, or
the tick thread's absolute sleep) fires at the first kernel tick after its
deadline. At HZ=100 that is 0 to 10 ms late. Both kernel profiles tick at
60 Hz (patch 0160, [performance-030.md](performance-030.md#a-60-hz-kernel-tick)),
and there the Mac's interrupt comes once per kernel tick, up to 16.7 ms
late. Linux also raises a periodic timer's interval to the clock's
resolution (`hrtimer_forward`), here one jiffy: the tick signal's 16.625 ms
timer runs every 16.667 ms, and paying one Mac period per expiry ran the
Mac's Ticks at 60.00 a second (measured in QEMU: 60.01). macbox therefore
arms the timer at the interval the kernel will run (`clock_getres`) and
pays each expiry with the Mac periods it covers, carrying the remainder
(`TickInterval`, `tick_clock.h`): one expiry in about 400 pays two. Ticks
must keep coming from the clock this way; counting kernel ticks would run
the Mac's clock 0.25% slow. The same holds for a kernel-side source (a
virtual IRQ from the tick interrupt): it has to count Mac periods from the
VIA clock, not from jiffies. The tick thread (`MACBOX_TICK_SIGNAL=0`)
sleeps to absolute deadlines one period apart and was never affected.

### 2.7 Cache instructions (`M68K_MACOS_F_CACHE`)

The 68040 ROM flushes the caches with `CPUSHA` after every `BlockMove` (and the
030 code path writes CACR). Without help that is one SIGILL per BlockMove: in
the TrapLoad workload it was 1 of the ~29 traps per iteration but about a
quarter of the remaining time. With `M68K_MACOS_F_CACHE` the kernel emulates
the whole 68040 `CINV`/`CPUSH` family (`$F408-$F4FF` with a scope) and
`MOVEC Rn,CACR` as `flush_icache()` (040: `CPUSHA BC`; 020/030: sets CACR's
CI bit only, which is enough because the 030 data cache is write-through).
The CACR value is ignored. `MOVEC CACR,Rn` reads the fixed value
`M68K_MACOS_CACR_VALUE` ($3111, what macbox's SIGILL handler returns), so a
020/030 read-modify-write of CACR costs no signal either (the 030 sequence
is inferred, not yet traced on a Snow SE/30/IIcx). A push where the guest asked for an
invalidate only keeps data it meant to throw away, which cannot matter to a
process (no DMA). Flushing the whole cache is what `cacheflush(FLUSH_SCOPE_ALL)`
reserves for `CAP_SYS_ADMIN`, so ENABLE with this flag needs that capability
(`-EPERM` otherwise; macbox then retries without it). `MOVEC VBR` and the
other control registers still go to SIGILL, where macbox returns the same
fixed values as before. On the SIGILL path macbox emulates every CINV/CPUSH
form and treats the 68040 PFLUSH/PTEST as no-ops; any other privileged
instruction goes to the Mac's privilege-violation vector (the kernel's
`si_code` is checked before the F-line test).

**Precise pushes (`M68K_MACOS_F_KFLUSH`, 0x40, patch 0100, 68040 only).**
`CPUSHA BC` writes back the whole data cache and empties both 4 KB caches.
With `F_KFLUSH` (which needs `F_CACHE` and `F_EMULOP`, and is refused with
`EINVAL` on anything but a 68040) the assembly fast path handles two more
cases without a signal or a `cacheflush()` system call:

- BlockMove's flush, EmulOp `$7130` (A0 = start, A1 = length): the kernel
  does `CPUSHA BC`, as the ROM's own BlockMove does, and continues after the
  opcode; it counts as `n_emulop` (patch 0239; see below). Before 0100, the
  EmulOp went to macbox, which then made a `cacheflush()` call (about 45 us
  for the call alone on the Quadra 610).
- `CINV`/`CPUSH` with line or page scope: the line or page that An names.
  A `CINV` is pushed too, never invalidated. Scope "all" and `MOVEC Rn,CACR`
  stay `CPUSHA BC`.

The line and page pushes call `macos_flush_user_040()` (`sys_m68k.c`): up
to 8 lines, `CPUSHL BC` per line; up to 4 pages, `CPUSHP BC` per page;
otherwise `CPUSHA BC`. `PTESTR` finds each physical page; pages that are not
resident are skipped. A push never loses data, so it is safe even if a
translation changes under it. macbox requests the flag unless
`MACBOX_KFLUSH=0` and retries without it on `EINVAL`. Counters: `kflush_*` in
`/proc/m68k_atc` ([quadra-mmu.md](quadra-mmu.md)). The range logic is tested
on the host by `tools/speed/kflush-test.c`.

**BlockMove's flush is the whole cache (patch 0239).** Patch 0100 also
pushed only BlockMove's range for `$7130`, and nothing for a length of 0.
The 68040 ROM pushes the whole cache after every BlockMove, whatever the
range, so Mac code that relied on that incidental push for code it wrote
itself could run stale instruction cache lines under macbox. That is the
leading explanation of a Speedometer 4.02 crash on the Quadra 610: in the
third CPU test after a launch, macbox logged `opcode 2f08 at pc 003e8144 ->
Mac exception vector 10`, an illegal instruction (vector offset $10) where
the data side reads a legal `MOVE.L A0,-(SP)`. Since 0239, `$7130` under
`F_KFLUSH` is `CPUSHA BC` in mactrap (`.Lmac_flush_count`, shared with scope
"all"), and macbox's own handler of the EmulOp (when the kernel does not
take it) flushes the whole cache too (one `cacheflush()` call of 16 pages,
which the kernel promotes to `CPUSHA BC`). The guest's own line and page
`CINV`/`CPUSH` keep their precise pushes. macbox also pushes the buffer of
every read by the disk, floppy, CD-ROM and host-folder drivers, since
`pread()` stores it through the data cache. Not yet confirmed on the
Quadra: whether it cures the crash, and what it costs (about 450 BlockMove
flushes per 5 s Speedometer CPU test; each `CPUSHA BC` writes back the
whole data cache and empties both caches).

The off switch for A/B timings is `MACBOX_BLOCKMOVE_FLUSH=range` (default
`all`): macbox then asks for `M68K_MACOS_F_BMRANGE` (0x100, needs
`F_KFLUSH`, `EINVAL` otherwise), which keeps 0100's ranged push for
`$7130`, and stops pushing disk reads. A kernel without 0239 refuses the
flag and pushes the range anyway; macbox then retries without it, and its
log shows the flags (`17f` with the switch, `7f` without). macbox logs
`BlockMove flush: whole cache ...` or `... the moved range only ...` at
start. `macbox-local` and `macbox-app` take the switch from the kernel
command line and from `/run/macbox-switches`:

```sh
echo MACBOX_BLOCKMOVE_FLUSH=range | doas tee /run/macbox-switches
```

**Code that macbox writes itself.** The kernel only pushes what the Mac
asks for. When macbox's C code stores 68k instructions into Mac memory and
the Mac then runs them, macbox has to call `FlushCodeCache()` on that range
itself: on a copyback 68040 the instruction cache does not see host stores,
which can still sit in the data cache. Basilisk's `audio.cpp` did not. On
every sound component Open it writes 168 bytes of Mixer glue into a
`NewPtrClear` block (`audio_data`, the same address each time), and
`InitOutputDevice` runs it with `Execute68k`. On the Quadra 610 the CPU
then ran stale lines of the block: `opcode 2f08 at pc 003e8144 -> Mac
exception vector 10` (an illegal instruction inside OpenMixer, while the
data side held the right glue word for word), and Speedometer 4.02 lost its
window in one of its CPU tests. No BlockMove or kernel push fell between the
Open and the fault. A `FlushCodeCache(Mac2HostAddr(audio_data), adatData)`
after the last glue store fixed it: 0 losses in 24 CPU tests (4 launches,
tests 2-7) against a loss in test 5 of a control launch from the same
binary without the push, and no change in the score (mean 0.7814 with the
push, 0.7773 over the 7 tests of the control that completed). QEMU models no
040 caches and cannot show the fault. Other Basilisk files that write 68k
code from C (`extfs.cpp`, `adb.cpp`, `ether.cpp`, `slot_rom.cpp`) have no
flush either. They have not been checked for the same pattern, and no fault
has been traced to them.

### 2.8 TRAP #n from guest code (`PR_M68K_MACOS_TRAPS`)

Before this, `TRAP #0` executed by Mac code was a Linux system call with
whatever happened to be in D0, and `TRAP #1-#15` were SIGILL/SIGTRAP (macbox
then quit). Now:

```c
prctl(PR_M68K_MACOS, PR_M68K_MACOS_TRAPS, lo, hi, 0);   /* 0, 0 turns it off */
```

makes a `TRAP #n` whose opcode lies in `[lo, hi)` the virtual exception
`32 + n`: format $0 frame, stacked PC = the next instruction, handler
`vbr[32 + n]`, exactly as on hardware in supervisor mode. macbox passes the Mac
RAM + ROM range. `TRAP #0` elsewhere (the host binary, libc, signal
trampolines on the signal stack) is a system call as before.

- `TRAP #0`: `system_call` (entry.S) tests the thread's `macos_trap_hi`
  (`tstl` + branch, for every task). Only when it is set does it call
  `mac_syscall_c()`, which checks the range, sets `orig_d0 = -1` (so syscall
  restart logic never looks at the guest's D0) and builds the frame. If the
  frame cannot be built (bad vector, unwritable stack, traced, not format $0)
  the task gets **SIGILL**: an instruction in the guest range is never taken as
  a system call. Seccomp, audit and syscall tracing never see these traps,
  because no system call happens.
- `TRAP #1-#15`: these vectors now also enter through `mactrap`; outside the
  range (or for other tasks) `trap_c()` runs as before.
- The range is per thread, cleared by DISABLE, exec and `CLONE_VM`.

**This is not confinement.** Mac code shares the address space with macbox: it
can jump into macbox's code (or libc's `syscall()` wrapper) and make any system
call from there. What it does stop is a stray or hostile `TRAP #0` inside Mac
code reaching the kernel directly. Real confinement needs the guest in its own
address space (or a seccomp filter plus a host-code layout the guest cannot
reach), which is future work (section 11).

### 2.9 Interrupts without a signal frame (`PR_M68K_MACOS_VIRQ`, patch 0150)

```c
prctl(PR_M68K_MACOS, PR_M68K_MACOS_VIRQ, &virq, SIG_IRQ, 0);   /* 0, 0: off */
```

macbox's 60 Hz interrupt is a POSIX timer signal (`SIG_IRQ`) to the Mac
thread, and its other sources (the Time Manager thread, input, sound) tgkill
the same signal. The handler, `sigirq_handler`, does little: it counts the
timer periods, raises `InterruptFlags` and, at virtual IPL 0 with A7 in Mac
RAM, pushes the level-1 autovector frame `{SR, PC, $0064}` and continues at
the Mac's vector `$64`. On a 68030 the signal frame around that work costs
more than the work: `setup_rt_frame` with `fsave`/`fmovem`, a 684-byte frame,
the trampoline, `rt_sigreturn` and the FPU restore.

With `PR_M68K_MACOS_VIRQ`, `do_signal()` passes that one signal to
`m68k_macos_virq()` (`macos.c`) once `get_signal()` has dequeued it. If the
handler's whole effect can be reproduced there, the kernel does it with user
accesses only and the signal is consumed. Otherwise the function returns
false and the signal goes to the handler, unchanged. The handler is the
reference and the fallback:

| the kernel takes the signal only if | otherwise (to the handler) |
|---|---|
| no system call is returning (`orig_d0 < 0`) | EINTR and restart rules, and the pause that holds `SIG_IRQ` (`wait_for_input`), stay the handler's |
| real SR user mode, no trace; frame format $0, no `stkadj` | a bus error frame, ptrace |
| `virq.inhibit` is 0 (macbox sets it while `tick_inhibit` holds the tick during the Mac's reset) | the handler counts the tick without raising a flag |
| the task is not ptraced | a debugger sees the handler's signal frame |
| virtual SR: S set, T clear, **IPL 0** | at IPL 1-7 the handler only posts; the kernel takes the pending level at the next IPL drop (section 2.6) |
| `8 <= A7 < virq.stack_limit` (macbox: `RAMSize`) | A7 on the signal stack or the host stack |
| the flags word, after a timer signal's bits, is not 0 | |
| `vbr[$64/4]` is a nonzero even address | |
| every read and the 8-byte frame push succeed | nothing is committed before the push |

What it then does, in the handler's order:

1. For a timer signal (`si_code == SI_TIMER`): `n = min(1 + si_overrun,
   max_periods)` expiries, paced into periods (below), and `signals += 1`, `overruns += n - 1`, `dropped +=` the
   rest, `heartbeat += n`, `periods += n` in the block (macbox's own
   `tick_signals`, `tick_heartbeat`, `signal_periods`, ... now live in it);
   `*intflags |= timer_bits`; `vcpu.pending = 1 << 1`; the wake word
   (macbox's `sound_waiting`) is set to 0 if it was not.
2. The frame at A7 - 8 with SR = live CCR | `vcpu.sr`, `vcpu.sr |= S | IPL 1`,
   PC = the vector.

Pacing. A 60 Hz kernel (the portable 68030 build, "A 60 Hz kernel tick" in
[performance-030.md](performance-030.md)) runs the timer at its jiffy,
16.667 ms, not the Mac's 16.625 ms period, and macbox pays each expiry with
the periods it covers (`TickInterval`, `tick_clock.h`). macbox puts the
period and the interval in `pace_period` and `pace_interval`, and the
remainder in `pace_rest`, which the handler and the kernel both carry, so
the Mac's Ticks run at 60.15 a second whichever path takes the signal. Equal
values (or 0) mean one period an expiry (HZ=100); `PR_M68K_MACOS_VIRQ`
refuses an interval below the period or above 16 periods, and a remainder
not below the period sends the signal to the handler.

The OR into the flags word is done with preemption and page faults off,
because macbox's other threads OR their bits into the same word. A fault on
a write after the frame push (a block the process unmapped) is SIGSEGV, as in
`mac_fast`.

Unchanged: the POSIX timer and its overrun count, the wake-up of a sleeping
Mac thread (the signal is still sent), the holds that block `SIG_IRQ` for an
idle pause. Only the delivery changed, and only where it is exact. The Time
Manager thread still tgkills the Mac thread (about 9 per second, two context
switches each); its signal is then taken here as well. Moving the Time
Manager deadline into the kernel, so that this thread never wakes, is left
for later.

Counters: `n_virq` (taken here) and `n_fallback` (left to the handler) in the
block; macbox prints them on SIGUSR2 (`virq: SIG_IRQ taken by the kernel ...`).

Off switches: `MACBOX_VIRQ=0`, `/etc/macbox/no-virq`, or the boot word
`nomacvirq` (macbox-start, macbox-run and macbox-app turn it into
`MACBOX_VIRQ=0`). A kernel without 0150 answers `EINVAL` and macbox keeps the
handler. The registration is per thread, cleared by DISABLE, exec and
`CLONE_VM`, and must happen before macbox locks its seccomp filter.

Tests: `tools/speed/virq-test.c` (host: the kernel's rule against the
handler's over 995,328 combinations of IPL, S, A7, flags, timer and overrun,
system call, frame format, trace, vector, inhibit, wake, pacing (none, the
60 Hz kernel's, 1.5 periods an expiry) and remainder, plus 100 s of 60 Hz
expiries giving 6015 periods; the kernel either
leaves the state untouched or ends in the handler's state);
`personality_test` "virtual interrupts without a signal" (a busy loop gets
60 periods/s from the kernel; at IPL 1 none arrive and every signal goes to
the handler; A7 outside the limit and a system call in progress go to the
handler; `inhibit` sends every signal to the handler; with A7 in a
`PROT_NONE` page the frame push faults and nothing is committed; a signal
from another process with a bit in a shared flags word is taken without a
period; with pacing at 1.5 periods an expiry both paths keep the shared
remainder; bad pacing is refused; the wake word is cleared; off restores the
handler).

### 2.10 The 60 Hz interrupt paced by the kernel's tick (`PR_M68K_MACOS_TICK`, patch 0151)

```c
prctl(PR_M68K_MACOS, PR_M68K_MACOS_TICK, interval_ns, &tick, 0);   /* 0, 0: off */
```

With 2.9 the timer is still a POSIX timer. Every period its hrtimer
expires, queues `SIG_IRQ` and wakes the thread it has just interrupted, and
the return to user mode dequeues the signal before `m68k_macos_virq()`
turns it into the interrupt. `PR_M68K_MACOS_TICK` makes the personality the
timer, for a thread that has `PR_M68K_MACOS_VIRQ` on:

- The Mac's timer interrupt (`via_timer_handler`, `mac/via.c`) calls
  `m68k_macos_tick()` once a jiffy. For each registered thread (at most 8;
  a ninth gets `EBUSY`) it adds the jiffy's length to an accumulator, and
  every `interval_ns` in it is one expiry; the remainder carries over.
  These are the expiries of a POSIX timer with that interval on a kernel
  without high-resolution timers: the first jiffy on or after each
  multiple of the interval. No clock is read, so the multiples count from
  the last jiffy before the call (the first tick adds a whole jiffy), up
  to one jiffy earlier than a POSIX timer armed at the call; macbox
  starts its wait deadlines (`wait_phase`) a jiffy before the call to
  match. The jiffy's length is exact:
  `VIA_CLOCK_FREQ / HZ` cycles of the 783,360 Hz VIA clock, 16,666,667 ns
  at HZ=60 and 9,999,234 ns at HZ=100 (the VIA divides by 7833, not 7833.6,
  so a "10 ms" jiffy is 0.008% short; the accumulator takes that into
  account, and the clocksource is the same VIA).
- macbox passes the interval it armed its POSIX timer with
  (`tick_interval.interval`: the 16.625 ms period at HZ=100, the 16.667 ms
  jiffy at HZ=60) and then disarms that timer. Expiries are still paced
  into periods as in 2.9, so Ticks stay at 60.15 a second on both kernels.
- An expiry that finds the thread **interrupted in user mode, with the
  signal not blocked and no tracer**, sets `TIF_MACOS_TICK` (bit 3, one of
  the bits every return to user mode tests). `do_notify_resume()` then
  calls `m68k_macos_tick_user()`, which does a timer signal's work by the
  rules of 2.9 with no signal at all. An expiry that arrives while the bit
  is still set (the thread was preempted on its way out) sends nothing:
  that call takes it with the first.
- While the tick is the timer the kernel also does the handler's other
  exact case, which 2.9 leaves to the handler: a timer expiry (from the
  tick or from a dequeued signal, on the return from an interrupt) that
  finds the virtual IPL raised or A7 not below `stack_limit` has its
  periods counted, the flags word and `vcpu.pending` raised and the wake
  word cleared, and no frame is pushed. Without this a Mac thread that
  was preempted just after its level-1 frame was pushed (the tick that
  delivers the interrupt is also the scheduler's) took the next expiry as
  a full signal to the handler, which only counted it.
- **Every other expiry is a signal**, sent to the thread unless one is
  pending already: the thread sleeps or is in a system call (the signal
  wakes it, or ends the call with `EINTR`, as before), another task is
  running, the signal is blocked (macbox's idle pause), the thread is
  traced, or `m68k_macos_tick_user()` could not do the work exactly
  (`inhibit`, a fault, an odd frame). Expiries are counted until something
  takes them. When `do_signal()` dequeues the signal, `m68k_macos_virq()`
  makes it a timer signal (`SI_TIMER`) whose `si_overrun` is the number of
  expiries due, less one, and then applies 2.9 (with the counted case
  above). So one signal that was
  blocked through a pause pays every period that passed, as the POSIX
  timer's overrun count did, and `sigirq_handler`, `wait_for_input` and
  `MacboxSoundWait` are unchanged. A `SIG_IRQ` from another thread that
  finds expiries due carries them too; a timer signal that finds none due
  is delivered with `si_code` `SI_KERNEL`, which the handler treats as
  another source's interrupt.

The table of registered threads is protected by interrupts off (m68k is
uniprocessor). A thread leaves it with `PR_M68K_MACOS_TICK` 0,
`PR_M68K_MACOS_VIRQ` 0, `PR_M68K_MACOS_DISABLE`, at exec and at exit
(`exit_thread()`, which the personality now selects with
`HAVE_EXIT_THREAD`); a child never inherits it. A signal the tick sent
before the exec stays pending across it, as any signal does (macbox never
execs on the Mac thread). On a platform without the
hook (`m68k_macos_jiffy_ns` 0: every m68k machine but the Macintosh) the
call says `EINVAL`.

Counters in the optional block (`struct m68k_macos_tick`): `n_frame`
(expiries taken with no signal, frame pushed; also counted in `n_virq`, so
the Ethernet receive gate's `macbox_mac_irqs()` still sees them),
`n_counted` (timer expiries counted only, with or without a signal) and
`n_signal` (expiries a dequeued signal carried). macbox prints them on
SIGUSR2 (`tick-paced virq: ...`).

Differences from the POSIX timer that a Mac could see:

- The expiries follow the timer interrupt's own period, not
  `CLOCK_MONOTONIC`. On a Mac both come from the same VIA, and the
  accumulator uses the exact divisor, so they agree to the rounding of the
  jiffy's length to a nanosecond (0.03 ppm at HZ=60, 0.03 ppm at HZ=100).
  A timer interrupt that is lost (interrupts off for more than a jiffy)
  loses its share of an expiry here, as it loses a jiffy; the POSIX timer
  caught up from the clocksource.
- A tick that lands in user mode at a raised virtual IPL used to run the
  handler; now the kernel counts it. The state after it is the handler's
  (`virq-test`).

Off switches: `MACBOX_TICK_VIRQ=0`, `/etc/macbox/no-tick-virq`, or the boot
word `nomactickvirq` (macbox-start, macbox-run and macbox-app turn it into
`MACBOX_TICK_VIRQ=0`); the POSIX timer then times the interrupt as in 2.9.
A kernel without 0151 answers `EINVAL` and macbox keeps the POSIX timer.
It needs virq (2.9) and the tick signal, so `nomacvirq` and
`MACBOX_TICK_SIGNAL=0` turn it off as well.

Tests: `tools/speed/virq-test.c` (host: the rule from the tick against the
handler's, including the counted-only case; and an hour of jiffies at
HZ=60, HZ=100 with the VIA's real divisor, a nominal HZ=100, HZ=250 and
HZ=50, each 216,541 periods, 60.15 a second, with the expiries taken at
once or late in groups); `personality_test` "the 60 Hz interrupt paced by
the kernel's tick" (3 s of a busy loop at 60.15 periods a second with no
signal; at IPL 1 and with A7 outside the limit the kernel counts and pushes
no frame, and the posted interrupt is taken at the IPL drop; inside
`clock_nanosleep` each expiry's signal ends the sleep and runs the handler; with
the signal blocked for 0.3 s nothing is taken and one signal then pays the
periods that passed; `inhibit` leaves every expiry to the handler; a forked child
gets no ticks; a child that registers its own tick and exits or execs with
it leaves this thread's tick working; off, and `PR_M68K_MACOS_VIRQ` off,
stop the expiries; bad arguments are refused).

## 3. 68030 and 68040 details

- Line-A and privilege violation produce **format $0** frames on the 68020,
  68030, 68040 and 68060, with the stacked PC pointing at the offending
  instruction. Only the 68000 differs (a 3-word frame), and it is not a target:
  the IIci and Quadra ROMs a macbox loads are 68020+ ROMs. The fast path
  requires `regs->format == 0` and touches only `regs->pc` and the CCR bits of
  `regs->sr`. `stkadj` stays 0, so there is none of the frame shrinking that
  signal delivery needs for 040 format $7 or 030 format $B frames
  (`mangle_kernel_stack`).
- 68040 FPU Line-F frames (format $2/$4, `fline`/`fpsp040`, or `fpu_emu` on
  the LC040) use vector 11 and are not touched.
- The real CPU stays in user mode. Its A7 is always the real USP. The
  virtual ISP and USP are multiplexed onto it with `alt_sp`.
- User memory access uses `moves` with SFC/DFC = USER_DATA. On the 030 and 040,
  the MMU translates function codes 1 and 2 through the user tree, so the kernel
  cannot be tricked into touching kernel memory. `access_ok()` is also checked on
  the block at enable time.
- Frames pushed by the kernel are word-aligned only if the Mac A7 is.
  Misaligned stacks work on the 020 and later, as on hardware.

## 4. Security

- The real SR changes only in bits 0-4 (`regs->sr = (regs->sr & ~0x1f) | ccr`).
  S, M, IPL and T are never derived from process data, so the process cannot
  gain supervisor state.
- All process memory (instruction stream, operands, vector table, stack frames,
  vcpu block) is accessed with `get_user`/`put_user` and exception-table fixups.
  Faults before the commit mean a decline and the old SIGILL. If the vcpu block
  becomes unwritable at commit, the task gets SIGSEGV. Kernel data is never
  copied out: only SR, PC, vector numbers and counters.
- The work done per entry is bounded: one instruction, at most one exception
  frame and one interrupt frame. There are no loops. Signals and preemption go
  through the normal `ret_from_exception`.
- No syscalls are performed, so seccomp and LSMs see nothing new. Tracers see
  fewer SIGILLs, which is intended. Single-stepping still uses the old path.
- The opt-in does not survive exec, so a setuid program is never affected. It
  does not need privileges: it only changes how the thread's own exceptions
  are reported to itself. The exception is `M68K_MACOS_F_CACHE` (whole-cache
  flushes), which needs `CAP_SYS_ADMIN` like `cacheflush(FLUSH_SCOPE_ALL)`.
- Guest TRAPs (section 2.8) skip the system call path entirely (`orig_d0 = -1`),
  so seccomp, audit and ptrace syscall stops never see them; a TRAP #0 outside
  the registered range is an ordinary system call with all of those.

## 5. Cost of the fast path (estimate)

A static count from the generated code (`-Os`): about 175 instructions on the
A-line path. That is entry plus switch stack (16), `mac_trap_c` (25),
`mac_fast` (70), `mac_exception` (45), the IRQ check (6), and
`ret_from_exception` plus `RESTORE_ALL` (11). Within those are about 8
`moves` and about 46 registers moved by `moveml`. The SR paths add the decode,
about 30-60 more instructions.

| | 68030 @16 MHz (SE/30, IIcx) | 68040 @25 MHz (Q700/Q800) |
|---|---|---|
| native exception + RTE on real hardware (reference) | about 60-80 clocks (about 5 µs) | about 30 clocks |
| SIGILL path (today) | about 10k-17k clocks, **0.65-1.1 ms** | about 150-250 µs |
| this patch, A-line | about 700-1,100 clocks, **45-70 µs** | about 12-20 µs |
| this patch, SR op | about 900-1,300 clocks, **55-80 µs** | about 15-25 µs |

That is about 15× better than signals, and enough to make the SE/30 workable.
It is still about 10× a native trap, so at 5,000 traps per second the overhead
is about 25-35% of an SE/30 CPU. The next steps in section 6 are needed for a
comfortable minimum spec.

Note for the whole kernel: `CONFIG_INIT_STACK_ALL_ZERO=y` is the default, and it
adds a `memset` to every function with locals. The fast path opts out for its
two context structs (`__attribute__((__uninitialized__))`). Setting
`CONFIG_INIT_STACK_NONE=y` in the fragment would speed up the whole 030 kernel
a little, at the cost of some hardening.

## 6. Next steps (in order of payoff)

1. **Paravirtual patching in the macbox.** The ROM and System are RAM copies, so
   the macbox can rewrite hot SR sequences once at load time into calls to
   user-mode stubs. For example, `MOVE SR,-(SP); ORI #$0700,SR … MOVE (SP)+,SR`
   becomes stubs that edit `vcpu.sr` and check `pending`. It can also replace the
   ROM A-trap dispatcher with one that returns via `RTS`/`MOVE to CCR` instead of
   `RTE`, which is one kernel entry per Toolbox call instead of two (see the
   `aline_rts` and `aline_rte` handlers in the test: 13.9 vs 26.9 µs at 15.6
   MIPS, section 10). The dispatcher's RTE is about half of all fast-path entries.
   (Measured later, docs/performance-030.md: the Quadra ROM's dispatcher
   already returns with RTS/RTD, so there is no such RTE. Items 1-3 are
   done there: patches 0070/0071 and the macbox's ROM SR trampolines.)
2. **Assembly fast path for Line-A** in `mactrap`, before `SAVE_ALL_INT`. It
   needs only USP, the vcpu pointer and three `moves`: about 40 instructions
   instead of the ~215 measured now. (Done in 0070. Since patch 0237,
   Line-A has its own entry, `mac_aline`, with the vcpu pointer in
   `thread_info`: docs/performance-030.md, "A Line-A entry of its own".)
3. **EMUL_OPs** (Basilisk's `$71xx` illegal opcodes: disk, BlockMove, IRQ, ...)
   are still full SIGILLs, 50-300 per second on the desktop. A personality
   flag could reflect vector 4 for `$71xx` to a user-mode vector the same way.
4. **FSAVE/FRESTORE, MOVEC reads, STOP** into the kernel (STOP = "set SR and
   sleep until a signal or IRQ").
5. A kernel IRQ source plus an "in Mac code" flag (section 2.6). Also make
   `vm.mmap_min_addr=0` a per-task permission tied to this opt-in, with a
   capability check, so it is no longer global.

## 7. Build

`scripts/build-in-container.sh` applies every `patches/kernel/*.patch` to the
kernel tree in the build volume. The applied set and its hash are kept in
`$KDIR/.apple-linux-patches/`. If the set changes, the old one is
reverse-applied (so unchanged objects stay valid and the rebuild is
incremental) and the new one applied. If either step fails, the tree is
extracted afresh. Checked: an unchanged set does nothing (21 s no-op build); a
changed set logs `kernel: reverted ...` / `kernel: applied ...` and rebuilds
~720 objects that depend on the touched headers (2.5 min with JOBS=4). `SKIP_KERNEL=1` skips all of this. `config/kernel.fragment`
sets `CONFIG_M68K_MACOS_PERSONALITY=y` (`macos.o` is 3.2 KB of text; kernel
text is 3.4 KB larger than main's build).

Regenerating the patch after editing the tree: the patch was regenerated with
`git format-patch --zero-commit` from a scratch git repo holding pristine copies
of the touched files (from the tarball in the build volume) with the old patch
applied as a commit, then amended. To keep the build volume's tree in sync
without a full rebuild, copy the new patch into `.apple-linux-patches/` and
write the new hash (`cat patches/kernel/*.patch | sha256sum | cut -c1-16`) to its
`hash` file; check with `patch -p1 -R --dry-run`.

## 8. Tests (QEMU q800, 68040)

`personality_test` (as root): **PASS, 56 checks**, `kernel counter n_slow =
deliberate fallbacks only` (5). It covers everything listed in the original
plan below, plus:
- cache ops: `MOVEC D0,CACR` is SIGILL without `F_CACHE` and emulated with it;
  `MOVEC D0,VBR` is still declined; `CPUSHA BC`, `CINVA BC`, `CPUSHA DC` (040);
- TRAPs: `TRAPS` rejects lo > hi; `TRAP #0` in the range goes to `vbr[32]` with
  D0 = `SYS_getpid` unchanged (so not a system call), frame `$0080` with PC =
  next instruction; host system calls keep working; `TRAP #5` goes to `vbr[37]`;
  `n_trap` counts; `vbr[32] = 0` gives SIGILL and still no system call; `TRAPS
  0,0` makes `TRAP #0` a system call again; `TRAP #5` outside a range is SIGILL;
- fallbacks: unreadable vector table and an odd handler address give SIGILL;
- `FSAVE -(SP)`/`FRESTORE (SP)+` (`F_FPUIDLE`, patch 0238): SIGILL with
  `ILL_PRVOPC` and A7 kept without the flag; with it, the idle frame pushed and
  idle or null frames popped with no signal, a `$1F180000` frame declined,
  1000 pairs; `[mfs1]`/`[mfs2]` with the guest stack read-only, unreadable or
  cut by a page end, declined with A7 kept; `[mfs3]` with the vcpu block's vbr,
  alt_sp and counters on an unreadable page, as `[mf11]`: handled with no
  signal by the assembly path (which needs only the flags and the SR word) and
  SIGILL on the C path (which reads vbr for every trap), so a `.Lmac_fsave` or
  `.Lmac_frestore` that declined everything to C would fail the asm run.

Not done from the original plan: the munmap/mprotect fault injection on the
vcpu block, ptrace/gdb `stepi` over an A-line, two parallel instances, the
one-hour soak, `RAM=8`, and everything on a 68030. `dmesg` showed no oops
after the test runs. Run as non-root, the F_CACHE checks print "skipped".

Kernel without the patch (main's `out/vmlinux` with this initramfs):
`personality_test` prints the slow numbers and `prctl(PR_M68K_MACOS) failed:
Invalid argument` (the path that returns 3; the exit status itself was hidden
by a pipe in that run); macbox logs `kernel personality not available (Invalid
argument), SIGILL path` and reaches the desktop (`out/unpatched/shot-150s.png`).

Original plan, for reference:
1. Unpatched kernel: `personality_test` fails the prctl (done, above).
2. Option off: same as 1 (not re-run; it compiled).
3. Option on: the checks above.
4. Fault injection: munmap the vcpu page (SIGILL fallback), mprotect it
   read-only (SIGSEGV on the first SR change), bad `vbr` (done: SIGILL).
5. Regression: BusyBox, strace/gdb over an A-line, two instances, `RAM=8`.
6. Soak: `personality_test 200000` in a loop for an hour.

## 9. macbox integration

`macbox/basilisk/main_macbox.cpp`:

- **One virtual SR for both paths.** The vcpu block `macbox_vcpu` is a global;
  its first word *is* `EmulatedSR` (`#define EmulatedSR (macbox_vcpu.sr)`;
  `asm_support.S` uses `macbox_vcpu`). The kernel fast path, the SIGILL handler
  (for whatever the kernel declines), the SIGUSR1 interrupt handler and
  `EmulOpTrampoline` all read and write the same S/IPL bits, so mixing the
  paths is safe.
- **Opt-in** on the Mac thread just before the tick thread starts:
  `ENABLE(&macbox_vcpu, ALINE|PRIV|CACHE|STATS)`, retried without `CACHE` on
  `EPERM`; then `TRAPS(0, ROM end)`. `vbr = 0`. Other threads (tick, slirp,
  input) never have it. If `prctl` fails (kernel without the patch) everything
  stays on the SIGILL path.
- **Forcing the old path:** `MACBOX_PERSONALITY=0` in macbox's environment, or
  the word `nomacpers` on the kernel command line (S50macbox exports the
  variable). `MACBOX_PERSONALITY=nostats` keeps the fast path but drops the
  kernel counters (saves two user accesses per trap).
- **Virtual interrupts.** `macbox_vcpu.pending` bit 1 mirrors
  `InterruptFlags != 0` (set in `SetInterruptFlag`, cleared in
  `ClearInterruptFlag` when the last flag goes, both under `intflag_lock`).
  The Mac's level-1 handler (Basilisk's `EMUL_OP_IRQ`) clears the flags, so the
  line is level-triggered as the kernel expects. The kernel then delivers the
  level-1 interrupt itself when an emulated SR change or RTE lowers the IPL, or
  at an A-line trap. The 60 Hz SIGUSR1 is still needed for Mac code spinning
  without traps (e.g. waiting for Ticks). The SIGUSR1 handler now delivers only
  when the interrupted A7 is in Mac RAM (Mac code, or macbox code called from an
  EMUL_OP, which runs on the Mac stack); it no longer redirects code on the
  signal stack (e.g. the SIGUSR2 sampler). An intermediate version keyed this on
  the PC being in Mac RAM/ROM instead; that stopped delivery into
  `EmulOpTrampoline`, and two boots with it stalled (section 11).
- **Sampler** (`kill -USR2`): a second line `kernel personality (flags f):
  aline N priv N irq N trap N declined N` with per-second rates. The `traps
  total` line keeps counting only what reached the SIGILL handler.
- `FlushCodeCache` (the cacheflush syscall for EMUL_OP BlockMove etc.) is
  unchanged.

## 10. Measurements (QEMU q800)

QEMU is not cycle-accurate and the host was heavily loaded during this work
(load average 30-100 from parallel builds and emulators), so wall-clock numbers
from normal runs scatter by 2-3x. The comparison numbers below use
`scripts/qemu-test.py --icount 6` (`-icount shift=6`): guest time is
instructions x 64 ns, a 15.6 MIPS machine, so guest-side timings depend on the
instruction count only, not on host load. Repeat runs agreed to within 3%.
They count instructions, not cycles: memory and exception-processing costs of
a real 68030/68040 are not in them.

**Microbenchmark** (`personality_test 20000`, `trapbench 20000`, `out/pt-ic6`):

| | per trap | instructions (÷ 64 ns) |
|---|---|---|
| SIGILL path, A-line (personality_test / trapbench) | 215 / 205 µs | ~3,300 |
| SIGILL path, SR op | 205 µs | ~3,200 |
| fast path, A-line, handler returns with RTS | 13.9 µs | ~215 |
| fast path, A-line + emulated RTE (2 entries) | 26.9 µs | ~420 |
| fast path, SR op (ORI/ANDI) | 13.4 µs | ~210 |

That is 15x per trap, close to the static estimate in section 5 (about 175
instructions on the A-line path). Without icount (host loaded) the same test
gave 51-129 µs slow vs 1.2 µs fast: QEMU makes exceptions relatively cheaper
and signal delivery relatively dearer than a real CPU, so do not read 40x from
that.

**TrapLoad** (`tools/trapload`: a Retro68 app in Startup Items, 6 rounds x 4000
iterations; each iteration is ~24 A-line traps and ~4.4 SR instructions:
Memory Manager, QuickDraw, BlockMove, TickCount, OSEventAvail;
`ICOUNT=6 tools/trapload/series.sh 2 out/ic6`, logs in `out/ic6-*`):

| | SIGILL path (`nomacpers`) | kernel fast path | |
|---|---|---|---|
| macbox start -> TrapLoad launched (boot to Finder + Startup Items) | 51.4 s, 51.4 s | 16.5 s, 16.4 s | 3.1x |
| 24,000 iterations, guest wall time | 215.8 s, 215.9 s | 39.5 s, 38.3 s | 5.5x |
| macbox CPU during the rounds: user | 24.3 s | 22.7 s | |
| macbox CPU during the rounds: sys | 165.8 s (77% of wall) | 11.2 s (28%) | 15x less |
| trap rates during the rounds | 2,690 A-line/s, 580 SR/s (all SIGILL) | 14,800 A-line/s, 2,700 SR/s, 0 declined | |

User time hardly changes (the Mac code itself, plus the C handler on the slow
path); system time drops by 15x. Per trap that is ~235 µs of system time on the
slow path and ~16 µs on the fast path, both including the rest of the
system-time load (SIGUSR1 ticks, EMUL_OP SIGILLs, which stay).

Without icount, under host load, one pair gave: launch 25.3 s vs 12.9-14.6 s,
rounds 35.4 s (user 10.6 s, sys 22.1 s) vs 5.0-5.1 s (user 1.9-2.0 s, sys
2.5-2.8 s), i.e. 7x (`out/tl-slow1`, `out/tl-fast2`, `out/tl-fast3`; before
`F_CACHE`, so ~1 declined CPUSHA per iteration remained on the fast path).

Desktop idle was not re-measured (it is ~1.5% CPU already, see
docs/known-issues.md). Networking (tools/nettest/run.sh) passes with the fast
path: TCP, DNS, HTTP, ICMP, 256 KB down at 193 KB/s and up at 96 KB/s, the
same as before (`out/net-fast`). Mouse and keyboard work (menu click, Cmd-N
made a folder: `out/desk-final/shot-170s.png`).

Estimate for real hardware, scaling the instruction counts by ~5 clocks per
instruction on a 16 MHz 68030: SIGILL path ~1 ms per trap, fast path ~65 µs
(A-line with an RTS return) to ~130 µs (with the dispatcher's RTE). At the
~15,000 traps/s of TrapLoad that would still saturate an SE/30; Mac OS's
normal rate is far lower, but section 6 items 1-2 matter at the minimum spec.

## 11. Known problems and gaps

- **Stalled boots (Ticks stop) were not the fast path.** Two boots stalled
  with an intermediate build (`out/tl-fast4`, `out/s1-fast-1`) and this
  section blamed the SIGUSR1 rule keyed on the PC. A review boot of the final
  build stalled the same way, and its SIGUSR2 samples showed the real
  mechanism: the tick thread parked in `clock_nanosleep` with `glitches 1
  (last 5483 s)`, i.e. a CLOCK_MONOTONIC read 2^32 VIA cycles ahead. The
  cause is the kernel's VIA1 clocksource stepping back under delayed timer
  interrupts, which the timekeeping core turns into +5482.7 s
  (docs/known-issues.md, "Mac Ticks stall"). Fixed by
  patches/kernel/0002 (monotonic `mac_read_clk`), plus a tick thread that
  caps every sleep at 20 ms and a watchdog that kicks it. It happened on
  both trap paths.
- Not run on a 68030 at all (Snow SE/30/IIcx, real IIcx/LC II). The 030 code
  path differs only in `flush_icache()` and frame details (section 3), but it
  is untested.
- TRAP redirection is not confinement (section 2.8).
- EMUL_OPs, FSAVE/FRESTORE, MOVEC reads and STOP remain SIGILLs.
- QEMU-only numbers; see section 10 for what icount does and does not model.

### Tools

- `tools/trapload/`: `build.sh` (Retro68), `make-disk.sh` (copy of
  system753.dsk with TrapLoad in Startup Items), `run.sh OUT [kernel words]`
  (one boot; `ICOUNT=N` for `-icount`), `series.sh N PREFIX` (alternating fast
  and `nomacpers` runs). TrapLoad writes its state to ApplScratch ($A78) and
  draws the per-round ticks in its window.
- `rootfs/usr/bin/mbload`: follows TrapLoad through /proc/PID/mem and prints the
  launch time, the rounds' guest wall time, Mac ticks and macbox user/sys CPU;
  sends SIGUSR2 at the start and end of the rounds for trap rates.
- `rootfs/usr/bin/mbcpu INTERVAL`: macbox user/sys CPU % every INTERVAL s.
- `rootfs/usr/bin/mbwatch SECONDS INTERVAL`: Ticks/CPU/mailbox progress and
  stall sampling.
