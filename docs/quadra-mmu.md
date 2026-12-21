# Quadra 610: cutting the cost of address translation

Status: built and tested for function on QEMU q800. Nothing here has been
measured on a real Mac yet. Measurements go under `out/quadra-mmu/`, and
the procedure is [the address translation test plan](quadra-mmu-test-plan.md).

## Why

On the Quadra 610 (68040 at 24.3 MHz, 48 MB, HZ=100), Speedometer 4.02 in
MacBox scores 0.53 on CPU. A Centris 610 scores 0.80. Plain user
instructions run at full speed, so the loss is somewhere else.

Native Mac OS on a 68040 runs with transparent translation (TT) and never
misses in the address translation cache (ATC). Under Linux every 4 KB page
needs one of the 64 data or 64 instruction ATC entries, which reach only
256 KB each. The design took a miss to cost about 35 cycles; `speedprobe
-a` measures it on the Quadra.

Traps cost the Mac twice: every kernel entry loads kernel entries into the
shared ATC, and every change of process flushes the user entries
(`pflushan` in `switch_mm_0460`). Cache flushes add a third cost: a
BlockMove's flush was an EmulOp trap plus a `cacheflush` system call.

The owner asked for these fixes before they are proven to be the cause.
So each one has its own off switch, and one kernel can be measured every
way.

## What was built

| # | Change | Where | Default | Off / on |
|---|---|---|---|---|
| 1 | ATC flush counters | patch 0091, `/proc/m68k_atc` | on (counting only) | none |
| 2 | Flush small ATC ranges page by page | patch 0092 | on, 32 pages | `m68k_tlb_pages=0` |
| 3 | BlockMove flush and line/page CINV/CPUSH done in the trap | patch 0093, macbox | on | `MACBOX_KFLUSH=0` |
| 4 | Supervisor TT over the kernel's RAM, write-through | patch 0094 | off | `m68k_ktt=wt` |
| 5 | User TT window for one MacBox | patch 0095, macbox, speedprobe `-T` | off | `macbox_tt=16M@16M`; `MACBOX_TT=0` |

The Kconfig options `M68K_MAC_040_KERNEL_TT` and `M68K_MACBOX_TT` are on in
`config/kernel.fragment`; without their boot parameters they do nothing.
Every patch prints one boot line, so the log shows what was active:

```
m68k: ATC range flush page by page up to 32 pages        (or "... off")
m68k: kernel TT window off                               (or "0-64M write-through (0003a000)")
macbox_tt: 16M at 0x1000000 reserved for one MacBox (TT 01008020)
```

macbox prints `kernel personality on (... flags 7f ...)` when
`F_KFLUSH` (0x40) is on, and `TT window 0x1000000-0x1ffffff: ...` or
`TT window not used: <reason>`.

### 1. ATC flush counters (0091)

`/proc/m68k_atc` has one `name value` line per counter: `switch_mm`
(process switches), `flush_mm`, `range_full`, `range_paged` and
`range_pages`, `page`, `all`, `kernel_full`, `kernel_paged` and
`kernel_pages`, and the kernel cache pushes `kflush_line`, `kflush_page`,
`kflush_all` and `kflush_skip`. It also shows `kernel_tt_end` and
`macbox_tt_base`/`macbox_tt_owned`. The counters are global, unlocked,
32 bits, and wrap: read the file twice and subtract. They exist only with
`CONFIG_M68040`.

On QEMU, an idle 7.5.3 MacBox made about 75 kernel line pushes a second
(`kflush_line`), which were BlockMove flushes and system calls before.

### 2. Ranged ATC flush (0092)

`flush_tlb_range()` on the 040 flushes a range of up to `m68k_tlb_pages`
pages (default 32) with one `pflush (An)` per page, DFC = user data.
`flush_tlb_kernel_range()` does the same with DFC = supervisor data and
interrupts off, which also removes global entries. Larger ranges keep
`pflushan`/`pflusha`. Process switches still flush everything.

### 3. Kernel cache pushes (0093)

New personality flag `M68K_MACOS_F_KFLUSH` (0x40). It needs `F_CACHE` and
`F_EMULOP` and a 68040; otherwise `PR_M68K_MACOS_ENABLE` fails with
`EINVAL` and macbox retries without it. With the flag, mactrap's assembly
fast path handles BlockMove's EmulOp `$7130` (A0 start, A1 length) and
`CINV`/`CPUSH` with line or page scope (the line or page An names). A
`CINV` is done as a push, so the Mac can never throw away dirty data.
Both call `macos_flush_user_040()` in `sys_m68k.c`, which is the C
reference and the implementation: up to 8 lines `CPUSHL BC` each, up to 4
pages `CPUSHP BC` each, otherwise `CPUSHA BC`. `PTESTR` finds each
physical page, and pages that are not resident are skipped. Details are in
[kernel-personality.md](kernel-personality.md) section 2.7.

### 4. Kernel TT window (0094)

With `m68k_ktt=wt`, on a 68040 Mac with one RAM chunk at physical 0,
`paging_init()` pushes the data cache and loads ITT0/DTT0 with a
supervisor-only, write-through window over 0 to RAM rounded up to a power
of two (at least 16 MB): `0x0003A000` for 0 to 64 MB on the 48 MB Quadra.
User accesses and the kernel's `moves` with a user function code do not
match.

- Write-through, because page tables must stay write-through and a TT
  overrides the page's cache mode. Every kernel store becomes a bus
  write; that may cost more than the misses saved, hence off by default.
- `VMALLOC_START` moves to at least the window's end (64 MB instead of
  56 MB on 48 MB), so no vmalloc address lies in the part of the window
  past the end of RAM.
- A kernel NULL pointer reads RAM instead of faulting while the window is
  on. Turn it off when chasing a kernel oops.
- It is never enabled on a 68020/030, a 68060, another machine or a
  multi-chunk RAM layout ("not applicable"), nor when `macbox_tt=`
  holds ITT0/DTT0.

The same patch makes `PTESTR` users take a TT hit (MMUSR T) as
logical = physical: `virt_to_phys_slow()` in `cache.c`, `virt_to_phys_040`
in `sys_m68k.c`, and the signal frame push in `signal.c`. Before, they
would have used the undefined physical address field.

### 5. MacBox TT window (0095)

A TT maps logical = physical in 16 MB blocks. Mac RAM starts at virtual 0
in a MacBox and physical 0 to 16 MB holds the kernel, so the window covers
the top of Mac RAM, the ROM and the PVSR trampolines. On System 7 the
application partitions and the Process Manager heap sit at the top of RAM
and the ROM directly after it, so the running application and the Toolbox
ROM fall in the window. Low memory and the system heap stay on pages.

Kernel (`arch/m68k/mac/macbox_tt.c`):

- `macbox_tt=16M@<base>` (base a nonzero multiple of 16 MB, in RAM, clear
  of the kernel and the initrd) reserves the block in `setup_arch()`.
- `/dev/macbox-tt` (root only) lets one process at a time `mmap` it,
  `MAP_SHARED`, at exactly the base, all 16 MB. A second `open` or `mmap`
  while it is held gives `EBUSY`. `mmap` zeroes the block and pushes the
  caches.
- While that mm runs, ITT0/DTT0 = base | enable | user mode | copyback
  (`0x01008020` at 16 MB). `switch_mm`/`activate_mm` load it for the owner
  and clear it for every other mm. No extra `pflush`: the page tables map
  the window to the same pages.
- The VMA cannot be split, moved, grown or have its protection changed.
  `fork` does not copy it. Ownership belongs to that one VMA, so the
  temporary copy a refused `mremap` builds cannot release it.
- It is a PFN mapping, so `get_user_pages()` fails on it: O_DIRECT, shared
  futexes, ptrace peeks and `/proc/PID/mem` cannot reach the window.
  MacBox uses none of them on Mac RAM. (`vm_ops->access` is only called
  with `HAVE_IOREMAP_PROT`, which m68k lacks.)
- Dirty and accessed bits are not kept for window pages; nothing uses them.

macbox (`main_macbox.cpp`, `pvsr_macbox.cpp`):

- It opens the device before the sandbox, unless `MACBOX_TT=0` or a
  snapshot is being restored (the snapshot maps RAM itself). No device
  means a kernel without the parameter: nothing is printed.
- It uses the window only if `base < RAMSize` and
  `RAMSize + 1 MB + 64 KB <= base + 16 MB`, which is 16 < RAMSize <= 30 MB
  for the window at 16 MB. Then 0 to base is anonymous memory and the
  window holds the rest of RAM, the ROM (read with `pread`, not mapped
  from the file) and the PVSR area.
- On `EBUSY`, a size that does not fit, or any failure, it keeps the old
  layout and logs one line. A second Mac therefore runs normally.
- `cacheflush()` calls are split at the window's base, because the
  system call wants each range inside one mapping.

`speedprobe -a -T` runs the ATC curves inside the window, and
`speedprobe -L BASE -T` holds the window while a second
`speedprobe -L BASE` checks that its own memory at the same addresses never
sees it.

On a 48 MB Quadra the block is gone from Linux for the whole boot. Run
the benchmark with the desktop, the Finder and one 24 MB Mac only, and
watch `/proc/meminfo` and the OOM killer.

## Facts this relies on

Read in the 6.18.68 tree with our patches applied:

- Page tables are already cached write-through on the 040 and 060:
  `head.S` sets `m68k_pgtable_cachemode = _PAGE_CACHE040W` ("we have been
  using write-through since at least 2.0.29"). `nocache_page()` means
  write-through. The test plan's background said "uncached"; it is not.
  User and kernel pages are copyback, so Mac RAM is copyback.
- `PAGE_OFFSET` is 0 and RAM starts at physical 0 in one chunk; the
  kernel sits at physical 0 to about 5 MB.
- The 040 kernel maps all RAM with 4 KB global pages.
- ITT1/DTT1 map NuBus `0xf8000000` to `0xffffffff` (supervisor,
  uncached). ITT0/DTT0 are unused after `mmu_engage`; patch 0094 logs if
  it finds them set.
- TT register bits: enable 0x8000, any mode 0x4000, supervisor 0x2000,
  user 0; cache mode in bits 6:5 (00 write-through, 01 copyback); base in
  31:24, mask in 23:16 (`asm/ttr040.h`).

Recalled from the MC68040 manual, not checked here; confirm before the
numbers are trusted:

- The table walker reads memory without looking in the data cache.
- A TT match takes priority over the ATC.
- `PTESTR` on a TT hit sets MMUSR T (and R). The code never uses the
  physical address field then.
- The ATC has 16 sets of 4 ways.

QEMU implements the TT registers, so QEMU checks the logic. It has no ATC
and no caches, so it gives no timing, and it cannot show that a user TT
is actually engaged (the page tables give the same result).

## Not built

- **Cacheable page tables (A).** They are already write-through. Copyback
  tables would go stale against the U/M bits the walker writes to memory.
- **8 KB pages (B).** `MMU_MOTOROLA` supports only 4 KB pages; the change
  touches `head.S`, `motorola.c`, several of our patches and many
  page-size assumptions in macbox and desk. One to two weeks. Revisit only if
  `speedprobe -a` shows the knee at 256 KB and numbers 4 and 5 do not
  close the gap.
- **Copyback kernel TT (D1b).** Page tables would need a pool outside the
  window and a `cpushl` after every table write.
- **Moving the kernel above 16 MB** so a TT can cover all of Mac RAM.

## Testing done

Host (`make -C tools/speed test`): `kflush-test` checks the range logic
of `macos_flush_user_040()` on 800,000 ranges, including empty, wrapping,
non-resident and TT-hit cases.

Build: the Quadra profile (`M68K_PROFILE=quadra`, 040 only) and the
portable kernel (030 and 040) compile without warnings in the touched
files. `tools/speed/check-mactrap-extable.py` passes (0 missing entries).
The full patch set reverse-applies and applies in order.

QEMU q800 (68040, function only; logs in `out/quadra-mmu/` of the
worktree):

| Boot options | Checks |
|---|---|
| none | `personality_test` all pass, including the new F_KFLUSH section (flag rules, `$7130` in the kernel, CPUSHL/CPUSHP/CINVL through A0 to A7, 2000 rounds of patched code); `tlb-torture` 20 s pass; `speedprobe -L` pass |
| `m68k_ktt=wt m68k_tlb_pages=0` | window `0003a000` on; ranged flush off (`range_paged` 0); `personality_test`, `tlb-torture` pass; Ethernet (DMA) works |
| `m68k_ktt=wt`, 48 MB | `VmallocTotal` shows vmalloc starting at 64 MB |
| `macbox_tt=16M@16M m68k_ktt=wt` | window reserved, kernel TT logged off; `tt-window-test` passes (EINVAL/EBUSY rules, refused mprotect/munmap/mremap, the fork child faults on the window, zeroed for the next owner, another process at the same addresses passes `-L`); `speedprobe -L -T` with a parallel `-L` both pass |
| `macbox_tt=16M@16M`, System 7.5.3 | MacBox with 24 MB boots to the Finder with RAM 16 to 24 MB, ROM and PVSR in the window, flags 7f; ownership drops when it quits; a MacBox started while `speedprobe -T` holds the window logs `EBUSY` and uses the old layout; `MACBOX_TT=0 MACBOX_KFLUSH=0` gives the old layout and flags 3f |

Not tested: anything on a real Mac (the Quadra, the 68030 machines), any
timing, snapshot save from a TT Mac and restore, two Macs both wanting the
window, memory pressure on 48 MB, and the 68060.

## How to measure

One kernel serves every case. Follow the
[test plan](quadra-mmu-test-plan.md) for each:

1. Baseline: `m68k_tlb_pages=0`, no `m68k_ktt`, no `macbox_tt`,
   `MACBOX_KFLUSH=0`.
2. Then one at a time: the ranged flush (drop `m68k_tlb_pages=0`);
   `MACBOX_KFLUSH` on; `m68k_ktt=wt`; and a reboot with
   `macbox_tt=16M@16M` and a 24 MB Mac, `MACBOX_TT=1` against
   `MACBOX_TT=0`.

Record Speedometer CPU and Graphics (target CPU 0.64 or more; a change of
0.02 or less is noise), `speedprobe -a` (and `-T -a`), `/proc/m68k_atc`
and the trap counters over the CPU test, the clock check, and the safety
list. A rollback kernel stays installed.

Together these plausibly recover 5 to 20% of CPU time, assuming a 35-cycle
miss, 5 to 10 kernel ATC entries per trap, and the trap and BlockMove rates
still being measured. They cannot recover time the Mac never gets: if 0.53
barely moves with every switch on, the gap is in scheduling or timing.
