# Quadra 610: cutting the cost of address translation

Status: built and tested for function on QEMU q800, revised after three
reviews. Nothing here has been measured on a real Mac yet. A deploy kit
for the Quadra is built under `out/quadra-mmu/kit/` (not in git).
Measurements go under `out/quadra-mmu/`, and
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
| 1 | ATC flush counters | patch 0098, `/proc/m68k_atc` | on (counting only) | none |
| 2 | Flush small ATC ranges page by page | patch 0099 | on, 32 pages | `m68k_tlb_pages=0` |
| 3 | BlockMove flush and line/page CINV/CPUSH done in the trap | patch 0100, macbox | on | `MACBOX_KFLUSH=0` |
| 4 | Supervisor TT over the kernel's RAM, write-through | patch 0101 | off | `m68k_ktt=wt` |
| 5 | User TT window for one MacBox, and a 30 MB application Mac to use it | patch 0102, macbox, desk `box-resolve`, speedprobe `-T` | off | `macbox_tt=16M@16M` (test mode `,nopte`); `MACBOX_TT=0` |
| 6 | Kernel moved to physical 16 MB, and the window at 0 for a whole 14 MB Mac | patches 0185, 0186, macbox, desk `box-resolve`, `macbox-app`, `macbox-local` | off | `macbox_tt=16M@0` (test mode `,nopte`); `MACBOX_TT=0` |

The Kconfig options `M68K_MAC_040_KERNEL_TT`, `M68K_MACBOX_TT` and
`M68K_MAC_KERNEL_MOVE` are on in `config/kernel.fragment`; without their
boot parameters they do nothing.
Every patch prints one boot line, so the log shows what was active:

```
m68k: ATC range flush page by page up to 32 pages        (or "... off")
m68k: kernel TT window off                               (or "0-64M write-through (0003a000)")
macbox_tt: 16M at 0x1000000 reserved for one MacBox (TT 01008020)
```

macbox prints `kernel personality on (... flags 7f ...)` when
`F_KFLUSH` (0x40) is on (`3f` without), and `TT window
0x1000000-0x1ffffff: ...`, `TT window not used: <reason>` or `TT window
off (MACBOX_TT=0)`. With `,nopte` the kernel adds `test mode nopte` to its
boot line and `nopte` to its `window ... for pid` line.

### 1. ATC flush counters (0098)

`/proc/m68k_atc` has one `name value` line per counter: `switch_mm`
(process switches), `flush_mm`, `range_full`, `range_paged` and
`range_pages`, `page`, `all`, `kernel_full`, `kernel_paged` and
`kernel_pages`, and the kernel cache pushes `kflush_line`, `kflush_page`,
`kflush_all` and `kflush_skip`. `all` counts only `flush_tlb_all()`;
a kernel range too large to flush page by page counts once, as
`kernel_full`. It also shows `kernel_tt_end` and
`macbox_tt_base`/`macbox_tt_owned`/`macbox_tt_nopte`. The counters are global, unlocked,
32 bits, and wrap: read the file twice and subtract. They exist only with
`CONFIG_M68040`.

On QEMU, an idle 7.5.3 MacBox made about 75 kernel line pushes a second
(`kflush_line`), which were BlockMove flushes and system calls before.

### 2. Ranged ATC flush (0099)

`flush_tlb_range()` on the 040 flushes a range of up to `m68k_tlb_pages`
pages (default 32) with one `pflush (An)` per page, DFC = user data.
`flush_tlb_kernel_range()` does the same with DFC = supervisor data and
interrupts off, which also removes global entries. Larger ranges keep
`pflushan`/`pflusha`. Process switches still flush everything.

### 3. Kernel cache pushes (0100)

New personality flag `M68K_MACOS_F_KFLUSH` (0x40). It needs `F_CACHE` and
`F_EMULOP` and a 68040; otherwise `PR_M68K_MACOS_ENABLE` fails with
`EINVAL` and macbox retries without it. With the flag, mactrap's assembly
fast path handles BlockMove's EmulOp `$7130` (A0 start, A1 length) and
`CINV`/`CPUSH` with line or page scope (the line or page An names). A
`CINV` is done as a push, so the Mac can never throw away dirty data.
Both call `macos_flush_user_040()` in `sys_m68k.c`, which is the C
reference and the implementation: up to 8 lines `CPUSHL BC` each, up to 4
pages `CPUSHP BC` each, otherwise `CPUSHA BC`. `PTESTR` finds each
physical page, and pages that are not resident are skipped. Since patch
0239, BlockMove's `$7130` is `CPUSHA BC` instead, as the 68040 ROM does
(`MACBOX_BLOCKMOVE_FLUSH=range` sets `F_BMRANGE` and keeps the ranged
push), so `kflush_line` and `kflush_page` now count only the guest's own
line and page instructions. Details are in
[kernel-personality.md](kernel-personality.md) section 2.7.

### 4. Kernel TT window (0101)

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

### 5. MacBox TT window (0102)

A TT maps logical = physical in 16 MB blocks. Mac RAM starts at virtual 0
in a MacBox and physical 0 to 16 MB holds the kernel, so the window can
only cover the part of Mac RAM above 16 MB, plus the ROM and the PVSR
trampolines that follow it. **A Mac of 16 MB or less cannot use it at
all.** Finder-launched application Macs on the Quadra normally get 6 to
8 MB (Speedometer ran with 6 MB on 21 December), so the launcher now
sizes the first one to fill the window (below).

On System 7 the Process Manager places application partitions at the
top of RAM, so the running application should then fall in the window.
That is inferred from how System 7 lays out memory; the QEMU check in
[Testing done](#testing-done) samples the Mac's PC and A7, and the Quadra
test plan repeats that during Speedometer's CPU test. Low memory, the
trap tables and the system heap stay on pages in every case.

Kernel (`arch/m68k/mac/macbox_tt.c`):

- `macbox_tt=16M@<base>` (base a nonzero multiple of 16 MB, in RAM, clear
  of the kernel and the initrd) reserves the block in `setup_arch()`.
- `/dev/macbox-tt` (mode 0600) lets one process at a time `mmap` it,
  `MAP_SHARED`, read/write/execute, at exactly the base, all 16 MB. The
  `mmap` also needs `CAP_SYS_RAWIO`, because the mode is checked only at
  `open`. A mapping without `PROT_WRITE` or `PROT_EXEC` is refused: the
  TT has no execute bit, and it must never grant more than the page
  tables. A second `open` or `mmap` while it is held gives `EBUSY`.
- The block is zeroed and the caches pushed when the window is released,
  and before its first owner, so the next owner (or `/dev/mem`) never
  sees the last Mac's RAM.
- While that mm runs, ITT0/DTT0 = base | enable | user mode | copyback
  (`0x01008020` at 16 MB). `switch_mm`/`activate_mm` load it for the owner
  and clear it for every other mm. No extra `pflush`: the page tables map
  the window to the same pages.
- The VMA cannot be split, moved, grown or have its protection changed.
  `fork` does not copy it. Ownership belongs to that one VMA, so the
  temporary copy a refused `mremap` builds cannot release it.
- It is a PFN mapping, so `get_user_pages()` fails on it: O_DIRECT,
  shared futexes, ptrace peeks and `/proc/PID/mem` cannot reach the
  window. MacBox uses none of them on Mac RAM. (`vm_ops->access` is only
  called with `HAVE_IOREMAP_PROT`, which m68k lacks.)
- Dirty and accessed bits are not kept for window pages; nothing uses them.
- **Test mode `macbox_tt=16M@<base>,nopte`**: the mapping gets no page
  table entries, so a user access that the TT does not catch raises
  SIGBUS. A Mac that runs in the window under `nopte` proves the TT is
  engaged, which neither QEMU nor the leak check can show otherwise. It
  also relies on `PTESTR` reporting a TT hit (MMUSR T) for the kernel
  cache pushes; if `kflush_skip` climbs under `nopte` on the Quadra, the
  68040 does not, and the Mac may then crash on stale instructions. Use
  it for that check only, not for timing.

macbox (`main_macbox.cpp`, `pvsr_macbox.cpp`):

- It opens the device before the sandbox, unless `MACBOX_TT=0` or a
  snapshot is being restored (the snapshot maps RAM itself). No device
  means a kernel without the parameter: nothing is printed. The sandbox's
  other processes (`macbox-ns`, `macbox-init`, the Linux Terminal helper,
  the seccomp probe) close the descriptor at once
  (`MacboxSandboxMacOnlyFd`), and the Mac closes it after its `mmap`.
- It uses the window only if `base < RAMSize` and
  `RAMSize + 1 MB + 64 KB <= base + 16 MB`, which is 16 < RAMSize <= 30 MB
  for the window at 16 MB. Then 0 to base is anonymous memory and the
  window holds the rest of RAM, the ROM (read with `pread`, not mapped
  from the file) and the PVSR area.
- **Bus errors past the PVSR area.** The TT maps all 16 MB. Without the
  window, a Mac access past the PVSR area faulted and became a bus error
  in the Mac. With it, the rest of the window reads zeroes. A 30 MB Mac
  leaves 0x1f10000 to 0x1ffffff (under 1 MB) that way; the startup line
  names the range:
  `TT window 0x1000000-0x1ffffff: Mac RAM 16-30 MB, ROM and PVSR without
  ATC misses; 0x1f10000-0x1ffffff is zeroed memory, not a bus error`.
  No program is known to depend on that bus error.
- On `EBUSY`, a size that does not fit, or any failure, it keeps the old
  layout and logs one line. A second Mac therefore runs normally.
- `cacheflush()` calls are split at the window's base, because the
  system call wants each range inside one mapping.

Sizing (`desk box-resolve`, used by `macbox-local` and `macbox-app`):
when `/proc/m68k_atc` shows a reserved window that no Mac holds, an
application Mac on automatic size (no size set in MacBox Settings, no
default size, a `SIZE` resource known) gets base + 14 MB: **30 MB** for
the window at 16 MB. That fills the reserved block, which would
otherwise sit unused, and leaves the smallest unmapped-to-zeroes gap.
The installer's warm Mac and Macs given a size by hand are left alone;
a size of 17 to 30 MB set by hand uses the window too. The first such
Mac to start takes the window. A second one, started while the first
runs, gets its normal size. With `MACBOX_TT=0` (which `macbox-app` and
`macbox-local` export before they call `box-resolve`) the Mac gets its
normal size too: a 30 MB Mac in ordinary pages cannot be mapped while
the window's 16 MB stay reserved, so the comparison in the test plan is
30 MB in the window against the usual 6 MB outside it.

The lower 16 MB of such a Mac are ordinary anonymous pages, which Linux
fills only where Mac OS writes. On the 48 MB Quadra with the window
reserved, Linux has about 30 MB; the QEMU figure for the Mac's resident
size is in [Testing done](#testing-done). Watch `/proc/meminfo` and the
OOM killer on the Quadra.

Switches for Finder-launched Macs: `doas` clears the environment, so
`macbox-local` takes `MACBOX_TT` and `MACBOX_KFLUSH` (0 or 1) from the
kernel command line (`/proc/1/environ`), and then from
`/run/macbox-switches` if root owns it and nobody else may write it.
That file changes them for the next launch without a reboot:

```sh
echo MACBOX_TT=0 | doas tee /run/macbox-switches        # window off
printf 'MACBOX_TT=1\nMACBOX_KFLUSH=0\n' | doas tee /run/macbox-switches
doas rm /run/macbox-switches                             # defaults
```

`macbox-app` reads the same file (it already passed every `MACBOX_`
setting from the command line).

`speedprobe -a -T` runs the ATC curves inside the window, and
`speedprobe -L BASE -T` holds the window while a second
`speedprobe -L BASE` checks that its own memory at the same addresses never
sees it.

On a 48 MB Quadra the block is gone from Linux for the whole boot. Run
the benchmark with the desktop, the Finder and the one windowed Mac only.

### 6. The whole Mac in the window: the kernel at 16 MB (0185, 0186)

A TT maps logical = physical, and Mac RAM starts at logical 0, so a TT
covers a Mac's low memory, trap tables, system heap and application only
if physical 0 is free. Booted with **`macbox_tt=16M@0`**, the kernel moves
itself to physical 16 MB at its first instructions and gives physical
0-16 MB to one MacBox: a Mac of up to 14 MB (RAM + 1 MB ROM + 64 KB PVSR
area within 16 MB) then has everything under ITT0/DTT0 and no ATC miss at
all, where the 30 MB layout of section 5 keeps its lower 16 MB on pages.
Linux keeps 32 MB of 48, as with `macbox_tt=16M@16M`.

Kernel, patch 0185 (`head.S`, option `M68K_MAC_KERNEL_MOVE`):

- At `__start`, once the CPU and machine types are known and before the
  console, the serial port or any mapping, head.S looks for the word
  `macbox_tt=16M@0` (ended by NUL, space or `,`) on the boot loader's
  command line, and in `CONFIG_BOOTPARAM_STRING` when `CONFIG_BOOTPARAM`
  is set (patch 0103's appended variants included).
- It moves only when all of these hold: a Mac with a 68040; the first
  memory chunk starts at 0 and has at least 32 MB, and no other starts
  below 16 MB; the image starts at physical 0 and, with the bootinfo
  behind `_end`, ends below 16 MB; no initrd (no `BI_RAMDISK` record, or
  one of size 0), or one at or above 16 MB + the copied length + 1 MB.
- With the MMU off and interrupts masked it copies 0 to the end of the
  bootinfo up by 16 MB, pushes the caches, moves the stack and jumps into
  the copy, which rewrites the first chunk to start at 16 MB. The initial
  mapping, `m68k_memoffset` and memblock follow from that chunk. Physical
  0-16 MB is never Linux memory.
- One boot line either way:
  `m68k: kernel moved to physical 16 MB; 0-16 MB kept for one MacBox` or
  `m68k: kernel not moved: <reason>` (`needs a 68040`, `RAM under 32 MB`,
  `RAM is not one chunk from physical 0`, `the kernel is not at physical
  0`, `the kernel and bootinfo reach 16 MB`, `the initrd lies below 16 MB
  + kernel + 1 MB`). A kernel that did not move boots as before, and the
  window is then off (`a window at 0 needs the kernel moved`).
- `m68k_ktt=wt` (0101) is "not applicable (RAM layout)" with the kernel
  moved; `mac_ram=` (0091, 68030) acts only on a chunk at 0.

Kernel, patch 0186 (`macbox_tt.c`):

- Base 0 is accepted only with the kernel moved; with the kernel moved
  every other base is refused (16 MB is where the kernel now is).
- Nothing is reserved: the block is not Linux memory. It is zeroed and
  the caches pushed at release and before the first owner, as before,
  through a temporary cached kernel mapping (`__ioremap`, full caching),
  because `phys_to_virt(0)` is physical 16 MB now. If that mapping fails,
  the `mmap` fails with `ENOMEM` rather than hand out old data.
- TT value `0x00008020`. `,nopte` works as before and then serves low
  memory, the trap tables and the system heap through the TT alone.
- `/proc/m68k_atc` adds `macbox_tt_size` (bytes, 0 without a window) and
  `kernel_moved` (0 or 1). Base 0 is a real window, so readers test the
  size: macbox, desk and speedprobe do.

macbox and the launchers:

- macbox takes a window at 0 only with **`MACBOX_TT_LOW=1`**, and only if
  RAM + 1 MB + 64 KB fits in 16 MB. Without it the log says `TT window not
  used: the window at 0 is only for the Mac box-resolve sized for it`.
  Any Mac of up to 14 MB would fit, so the first one started (the Bluebox,
  the installer's warm Mac) would otherwise take it.
- `desk box-resolve` gives an application Mac on automatic size 14 MB
  while the window at 0 is free (base + 14 MB, as for 16 MB), and adds a
  third word, `tt`, when it set the size for the window. `macbox-app` and
  `macbox-local` export `MACBOX_TT_LOW=1` only on that word (and drop any
  `MACBOX_TT_LOW` from the command line). The Bluebox, the installer,
  hand-sized Macs and the hidden boot after a session (`--warm`, which
  `macbox-local` now runs with `MACBOX_TT=0`) never take it.
- With the window at 0 there are no ordinary pages for Mac RAM at all;
  macbox skips the anonymous mapping. The ROM is read with `pread`, PVSR
  sits in the window, `cacheflush()` needs no split. The startup line:
  `TT window 0-0xffffff: Mac RAM 0-14 MB (all of it: low memory and system
  heap too), ROM and PVSR without ATC misses; 0xf10000-0xffffff is zeroed
  memory, not a bus error`.
- A snapshot restore never uses the window (as before). A 14 MB Mac has
  no warm snapshot of its size and boots cold. So under `macbox-app`,
  which boots an application cold once, snapshots it and then starts
  every launch from that snapshot, only the cold boot that takes the
  snapshot runs in the window; the launches do not. A Mac started by
  `macbox-local` (a private Mac from the Finder) boots cold and keeps the
  window for its whole run, unless it resumes a warm snapshot: those are
  taken only with at least 56 MB of MemTotal (so not on a 48 MB Quadra
  with the kernel moved), and then the second and later launches run
  without the window. Restoring into the window
  (reading the snapshot's RAM into it rather than mapping the file) is
  not built.
- Physical 0 is a user page now, so `virt_to_phys_040()` (sys_m68k.c)
  no longer uses 0 for "not resident": it returns `V2P_040_NONE` (1).
  Before this, the cache pushes of `cacheflush()` and of the MacBox
  kernel flush (0100) skipped the Mac's low-memory page under the window
  at 0; QEMU showed it as 35 counts in `kflush_skip` during the boot.
- `speedprobe -a -T` and `tools/speed/tt-window-test.c` map the window at
  0 too (it is a valid window at the NULL address).

Off switches: drop `macbox_tt=16M@0` (nothing moves, nothing is
printed); `MACBOX_TT=0` in `/run/macbox-switches` for a Mac in ordinary
pages on the same boot. Unlike the window at 16 MB, `box-resolve` then
still gives the 14 MB: a 14 MB Mac fits in Linux's own memory (physical
0-16 MB was never Linux's), so the test plan's case `low` compares the
same 14 MB Mac with and without the window on one boot. Every Mac's log
names the window it took (`TT window 0-0xffffff: ...`) or says
`TT window off (MACBOX_TT=0)`.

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
  uncached). ITT0/DTT0 are unused after `mmu_engage`; patch 0101 logs if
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
and no caches, so it gives no timing. With page tables present it cannot
show that a user TT is engaged (they give the same result); the `nopte`
test mode can, on QEMU and on the Quadra.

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
- **Moving the kernel above 16 MB** so a TT can cover all of Mac RAM:
  built since, as section 6.

## Testing done

Nothing has run on a real Mac. QEMU q800 checks function only: it has
no ATC and no caches, so no figure from it is a timing.

Host (`make -C tools/speed test`): `kflush-test` checks the range logic
of `macos_flush_user_040()` on 800,000 ranges, including empty, wrapping,
non-resident and TT-hit cases.

Build: the Quadra profile (`M68K_PROFILE=quadra`, 040 only) and the
portable kernel (030 and 040) compile without warnings.
`tools/speed/check-mactrap-extable.py` passes (0 missing entries).

QEMU q800, second round (after the review fixes; logs in `out/quadra-mmu/`
of the worktree, `r2-*`, `r3-*`, `r4-*`):

| Boot options | Checks |
|---|---|
| none | `personality_test` all pass; `tlb-torture` 20 s pass; `range_paged` counts; an 8 MB Mac boots to the Finder with flags 7f, and `MACBOX_KFLUSH=0` gives flags 3f |
| `m68k_tlb_pages=0` | ranged flush logged off, `range_paged` stays 0; `personality_test`, `tlb-torture` pass |
| `m68k_ktt=wt` | `0003a000` window logged; `personality_test`, `tlb-torture` pass |
| `macbox_tt=16M@16M` | `tt-window-test` passes all 25 checks (26 under `nopte`), including the new ones: no `PROT_WRITE` or `PROT_EXEC`, EINVAL; an open descriptor without `CAP_SYS_RAWIO`, EPERM; an owner killed by SIGKILL, and one that execs, release the window. `box-resolve` gives 30 MB while the window is free, 6 MB while it is held, 5 MB for the installer's key. System 7.5.3 with 30 MB boots to the Finder in the window; its Finder's A7 is 0x1dd4exx in all 20 samples (in the window; the PC samples were all in the host idle wait). The Mac's resident size is 2.9 MB of 38.5 MB mapped. No process holds `/dev/macbox-tt` while it runs. `speedprobe -L 1000000 -M 16` as another process passes (the Finder was idle, so this is a weak check). Ownership drops on quit; `MACBOX_TT=0` gives the old layout at 30 MB; `MACBOX_KFLUSH=0` gives flags 3f and no new `kflush_line` |
| `macbox_tt=16M@16M,nopte` | `tt-window-test` passes, including "the owner reads and writes the window, so the TT is engaged"; System 7.5.3 with 30 MB boots to the Finder with no page table entries in the window, so QEMU serves it through the TT; `kflush_skip` stays 0, so QEMU's `PTESTR` reports TT hits |

The first QEMU round of the `nopte` mode found a bug in it (the `mmap`
returned EBUSY and left the window owned); it is fixed and the round
above passed. It also showed that a Mac samples its boot stack at half of
RAM (0xf0f9xx at 30 MB) until the Finder runs.

QEMU q800, the window at 0 (0185, 0186; logs in
`out/040-round1/tt-all-ram/`). These boots use `-m 80`: at 48 MB the
8.5 MB initramfs no longer unpacks once Linux has 32 MB ("Initramfs
unpacking failed: write error"), which is a QEMU test limit, not one of
the Quadra, which roots on its disk. A 48 MB boot did move and print the
lines below.

| Boot options | Checks |
|---|---|
| none | no move line; `Memory: 66756K/81920K` as before the patches; `kernel_moved 0`, `macbox_tt_size 0`; `personality_test` all pass; `tlb-torture` 20 s pass; `tt-window-test` skips |
| `macbox_tt=16M@0` | `m68k: kernel moved to physical 16 MB; 0-16 MB kept for one MacBox`; `macbox_tt: 16M at 0x0 reserved for one MacBox (TT 00008020)`; MemTotal 59784 KB, 16176 KB below the boot without it; `tt-window-test` passes, including its base-0 checks (`kernel_moved 1`, address 0 is in the window and reads zero). `box-resolve` gives `14 8 tt` for an application key, `6 8` for the installer, `8 8` with no size. System 7.5.3 with 14 MB and `MACBOX_TT_LOW=1` boots to the Finder in the window (`RAM 14 MB at 0x00000000, ROM ... at 0x00e00000`), its A7 at 0xd4b7xx-0xd7875e in every sample; resident size 1.7 MB; no process holds `/dev/macbox-tt`. Speedometer 4.02's CPU test runs to a score in it (not a timing). `kflush_skip` stays 0 through boot and the CPU test (it counted 35 before the `V2P_040_NONE` fix). Quit releases the window. A Mac without `MACBOX_TT_LOW` logs `TT window not used: ...` and runs 8 MB on ordinary pages; `MACBOX_TT=0` gives `TT window off` and the same 14 MB on ordinary pages. A snapshot saved from the windowed Mac restores (`resuming at pc`, no window). `personality_test`, `tlb-torture` pass |
| `macbox_tt=16M@0,nopte` | moved; `tt-window-test` passes, including "the TT is engaged"; the 14 MB Mac boots to the Finder with no page table entries for 0-16 MB; `kflush_skip` 0 |
| `macbox_tt=16M@0`, `-m 24` | `kernel not moved: RAM under 32 MB`; `a window at 0 needs the kernel moved ..., off`; boots as without the parameter |
| `macbox_tt=16M@0 m68k_ktt=wt` | moved; `kernel TT window not applicable (RAM layout)`; `personality_test` passes |
| `macbox_tt=16M@16M` | unchanged: TT 01008020, `kernel_moved 0`, `tt-window-test` passes |

Not tested: anything on a real Mac (the Quadra, the 68030 machines), any
timing, where Penguin puts the initrd on a real Quadra, two Macs racing
for the window, memory pressure on 48 MB, and the 68060.

## How to measure

One kernel serves every case: the switches are boot parameters and
MacBox environment settings. The [test plan](quadra-mmu-test-plan.md)
gives the steps and the order; in short:

1. First, on the current switches, read `/proc/m68k_atc` and the Mac's
   trap counters before and after Speedometer's CPU test. They say
   whether ATC flushes, traps or BlockMove flushes are frequent enough to
   matter at all (see the bound below).
2. Baseline: `m68k_tlb_pages=0`, no `m68k_ktt`, no `macbox_tt`,
   `MACBOX_KFLUSH=0`.
3. Then one at a time: the ranged flush (drop `m68k_tlb_pages=0`);
   `MACBOX_KFLUSH` on; `m68k_ktt=wt`; and a boot with
   `macbox_tt=16M@16M`, comparing a 30 MB Speedometer with
   `MACBOX_TT=1` against Speedometer at its usual size with `MACBOX_TT=0`
   on the same boot.

Record Speedometer CPU and Graphics (target CPU 0.64 or more; a change of
0.02 or less is noise), `speedprobe -a` (and `-T -a`), `/proc/m68k_atc`
and the trap counters over the CPU test, the clock check, and the safety
list. A rollback kernel stays installed.

### What to expect

An upper bound from rates already measured on the Quadra: 30 to 80
process switches a second, each followed by at most 128 refills of about
35 cycles (4,500 cycles), is 0.5 to 1.5% of a 24.3 MHz 68040. About 700
traps a second at idle, each evicting 5 to 10 entries, is about 1% more.
So ATC refills after switches and traps cost about 1 to 2.5%, and
switches 2 to 4 can win back at most that much.

More is possible only if Speedometer's CPU test touches more than
256 KB at a time (then every access past the ATC's reach misses, and only
the window helps), or if trap, switch or flush rates during the test are
an order of magnitude above idle. Step 1 above and `speedprobe -a` show
which. If neither holds, these changes will not take CPU from 0.53 to
0.64, and the gap is in scheduling, timing or the Mac's clock. The 35
cycles per miss is an assumption until `speedprobe -a` measures it.

## Review findings

Three reviews of the first version (kernel correctness, security and
isolation, MacBox and expected effect) found these. All but one are
fixed.

| Finding | Outcome |
|---|---|
| The window could never serve the Speedometer Mac: app Macs get 6 to 8 MB and the window needs 17 to 30 MB | Fixed: `box-resolve` gives the first application Mac on automatic size 30 MB while the window is free (section 5) |
| `MACBOX_TT` and `MACBOX_KFLUSH` did not reach Finder-launched Macs (doas clears the environment) | Fixed: `macbox-local` takes them from the command line and `/run/macbox-switches`; `macbox-app` reads the file too |
| The plan did not control which Mac owns the window | Fixed in the test plan: launch order, 30 MB against 30 MB on one boot, record `macbox_tt_owned` and the TT line |
| "The running application falls in the window" was stated as fact | Marked as inferred. On QEMU the idle Finder's stack sits in the window (A7 at 29.8 MB); the plan repeats the samples during Speedometer's CPU test |
| The 5 to 20% estimate had no bound | Replaced by the bound above |
| The test plan was stale (cases A/B/C, boot lines, the §4 row, the walker claim) | Rewritten for the five switches |
| The leak check passes falsely if the Mac does not write; nothing proved the TT is engaged | `nopte` test mode added; the plan runs `-L` while the windowed Mac runs its CPU tests |
| The `/dev/macbox-tt` descriptor leaked into `macbox-ns`, `macbox-init` and the pty helper; `mmap` checked no privilege | Fixed: those processes close it (`MacboxSandboxMacOnlyFd`); `mmap` needs `CAP_SYS_RAWIO` |
| The TT ignored the mapping's protection | Fixed: only read/write/execute mappings are accepted |
| Accesses past the PVSR area read zeroes instead of a bus error | Not changed: the TT cannot be narrower than 16 MB. Documented, the startup line names the range, and the 30 MB size keeps it under 1 MB |
| The last owner's RAM stayed in the block until the next `mmap` | Fixed: zeroed at release |
| `kernel_full` was also counted as `all` | Fixed: counted once |
