# Kernel "Mac personality": A-line and SR fast path

Patch: `patches/kernel/0001-m68k-add-a-classic-Mac-OS-process-personality-A-line.patch`
(made with `git format-patch` against linux-6.18.68, option `CONFIG_M68K_MACOS_PERSONALITY`).
Test program: `macbox/personality_test.c`.

Status: compiles with no warnings (also with `W=1` on the touched files), with the
option on and with it off, using the project's `config/kernel.fragment`. It has
**not been booted yet**. See the test plan below.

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
prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE,  &vcpu, flags, 0);  /* flags: F_ALINE|F_PRIV|F_STATS */
prctl(PR_M68K_MACOS, PR_M68K_MACOS_DISABLE, 0, 0, 0);
prctl(PR_M68K_MACOS, PR_M68K_MACOS_GET,     &ptr_or_NULL, 0, 0); /* returns flags */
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

`vectors[VEC_PRIV]` and `vectors[VEC_LINE10]` point to the new `mactrap` entry.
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

Declined, so still SIGILL for the macbox: `STOP`, `RESET`, `MOVEC` (VBR/CACR),
`CPUSH`/`CINV`, `PFLUSH`/`PMOVE`, the full-format index EA, and RTE of formats
$1/$3/$4/$7/$9/$A/$B.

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
unchanged. (The uapi header comment and the commit message say "on any
fast-path entry"; that overstates it.)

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
or more) never land on the Mac's own stack. A kernel-side timer source (an hrtimer that sets pending bits
plus `TIF_NOTIFY_RESUME`) is possible later, but it needs a "running Mac code"
flag in the block, because the macbox's own C code must not be interrupted by
Mac IRQs.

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
  are reported to itself.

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
   `aline_rts` and `aline_rte` handlers in the test). This removes most SR traps.
2. **Assembly fast path for Line-A** in `mactrap`, before `SAVE_ALL_INT`. It
   needs only USP, the vcpu pointer and three `moves`: about 40 instructions,
   so about 250 clocks on an 030.
3. **More instructions:** `MOVEC CACR` writes and `CPUSHA`/`CINVA` (cache flushes
   from `BlockMove` and `_HWPriv` on the 040), mapped to `flush_icache_user_range`;
   `MOVEC VBR` to `vcpu.vbr`; `STOP #imm` to "set the SR and sleep until a signal
   or IRQ".
4. A kernel IRQ source plus an "in Mac code" flag (section 2.6). Also make
   `vm.mmap_min_addr=0` a per-task permission tied to this opt-in, with a
   capability check, so it is no longer global.

## 7. How to build it

1. Apply the patch to the kernel tree before `make`:
   `git -C $KDIR apply /src/patches/kernel/*.patch`, or `patch -p1` in the tree.
   `scripts/build-in-container.sh` does not do this yet. The main session owns
   that script.
2. Add `CONFIG_M68K_MACOS_PERSONALITY=y` to `config/kernel.fragment`. The
   option depends on `MMU_MOTOROLA`.
3. `personality_test.c` builds standalone like every `macbox/*.c`. It does not
   need root or `vm.mmap_min_addr=0`.

## 8. Test plan

On QEMU q800 (68040) first, then Snow SE/30/IIcx (68030 frames and PMMU), then a
real Quadra and an SE/30.

1. **Unpatched kernel:** `personality_test` prints the slow-path numbers and
   exits **3**. `trapbench` output is unchanged.
2. **Kernel with the option off:** the same as 1. `nm vmlinux | grep mactrap`
   is empty.
3. **Kernel with the option on:** `personality_test` should exit 0. It checks:
   - MOVE SR,Dn returns the virtual system byte plus the live CCR;
   - MOVE #imm/ORI/ANDI/EORI to SR, including the CCR result;
   - MOVE SR,-(SP) … MOVE (SP)+,SR with the stack balanced;
   - EA modes: (An), (d8,An,Xn*2), (d8,An,Xn.W*2), (d16,PC), d16(An), and D6
     (a switch_stack register);
   - MOVE USP through `alt_sp`;
   - an A-line trap: redirected to vbr[10], frame format $0 with `$0028`,
     stacked PC = the trap word, CCR preserved, RTE-return variant;
   - IRQ held off at IPL 7, taken by ANDI before the next instruction, acked,
     and the IPL restored by the emulated RTE;
   - IRQ taken at an A-line entry;
   - virtual user mode: stack swap, privileged instruction to vector 8, A-line
     back to S=1 on the original stack;
   - SIGALRM-raised IRQs delivered into a spinning Mac loop;
   - fork keeps the personality, exec clears it, GET and the EINVAL cases
     work, DISABLE brings SIGILL back;
   - the kernel counters show `slow=0`.

   It then prints fast-path timings in trapbench's format. Record both the slow
   and fast blocks for q800 and Snow-030 in this document.
4. **Fault injection** (to add to the test): munmap the vcpu page, which should
   give SIGILL fallback with no crash. mprotect it read-only after enabling,
   which should give SIGSEGV on the first SR change. Point `vbr` at unmapped
   memory or an odd handler, which should give SIGILL fallback.
5. **Regression:** run BusyBox programs, ptrace (`strace` and gdb `stepi` over
   an A-line word in a test program), and two `personality_test` instances in
   parallel. Run with `RAM=8`.
6. **Soak:** run `personality_test 200000` in a loop for an hour, and watch
   `dmesg` for oopses.
