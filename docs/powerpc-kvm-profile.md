# Where the time goes under KVM

Mac OS 9.2.1 under KVM Book3S PR on the Quicksilver G4 (MPC7450 at 800
MHz, 32-bit Copland Linux 6.18.68) scored 1028 on MacBench 5 Processor and
1517 on Floating Point, against 72 to 75 and 36 under TCG (see
[Mac OS 9 under KVM](../platform/powerpc/classic/README.md#mac-os-9-under-kvm)).
This page records one round of analysis of that gap: a code review of the
KVM and host paths, a profile taken under QEMU TCG with the plugin in
[tools/ppc-privprof](../tools/ppc-privprof/README.md), and a ranking of
what to change. The physical G4 was not available for this round, so
nothing here has been run on it after the analysis.

Each figure is marked as measured on the G4, measured under TCG, or
estimated. Treat every estimated score as a hypothesis, because it rests
on a native MacBench score that has never been measured on this machine.

Two changes followed from this round. The desktop `dcbz` fix merged in
pull request #106 (QEMU counts only; its time saving on the G4 is not
measured). A KVM exit patch for items 2 to 4 below is in
`powerpc/kvm-pr-fewer-exits` and has been tested only in nested QEMU.
Item 1 is implemented on `powerpc/kvm-magic-page`, also tested only in
QEMU (see [Item 1 as built](#item-1-as-built)).

## What was measured

The guest was Mac OS 9.2.1 with MacBench 5 in QEMU 11.1.2 (Homebrew,
macOS on Apple silicon) under TCG with the plugin. The CPU model was
`7450_v2.1`, which has the PVR of the Quicksilver (0x80000201), so the
nanokernel takes the 7450 code paths. The plugin emulated THRM1-3 as the
KVM patch does, because the 7450 model otherwise hangs in a temperature
poll. The guest ran from throw-away overlays. All rates are per second of
wall time under TCG, with the timebase at 25 MHz. `-icount` was unusable
(the guest clock crawled by about 270 times), so no rate was normalised to
guest time.

Rates by phase (one run, `r5`):

| Phase | Guest insns/s | Supervisor share | Priv insns/s | Per M guest insns | Exceptions/s | Priv per exception |
|---|---:|---:|---:|---:|---:|---:|
| Idle Finder | 19M | 27% | 442.7k | 22.8k | 23.0k | 19.2 |
| MacBench window idle | 12M | 35% | 356.8k | 30.3k | 17.2k | 20.8 |
| MacBench Processor | 582M | 0.2% | 86.5k | 149 | 5.16k | 16.8 |
| MacBench Floating Point | 323M | 0.4% | 88.7k | 275 | 5.31k | 16.7 |

Exceptions are counted as `rfi`. Scores under the plugin were 1891
(Processor) and 861 (Floating Point); they are TCG speeds and say nothing
about the G4.

Nearly all of the privileged work is the nanokernel's exception entry and
exit. The share of SPRG, SRR, DAR, DSISR and `mfmsr` accesses is 91% in
the Processor test (79.3k of 86.9k per second), 73% in MacBench idle and
78% in idle Finder; `rfi` is 5 to 6%. `mtsr`, BAT writes and TLB
instructions are 0%, 21% and 15%. Other contributors in the Processor
test per second: PVR reads 853, `mtmsr` 654, `mfmsr` 590, `mtdec` 437.

Guest exceptions per second by vector (TCG):

| Vector | Idle Finder | MacBench idle | Processor | Floating Point |
|---|---:|---:|---:|---:|
| 0x700 from user (`twui r31,n`, 68k emulator to nanokernel) | 18447 | 12897 | 4063 | 4095 |
| 0xc00 from user | 1601 | 1249 | 577 | 589 |
| 0xc00 from supervisor | 1074 | 1184 | - | - |
| 0x700 from supervisor | 1074 | 1184 | - | - |
| 0x800 from user (FP unavailable) | 608 | 432 | 261 | 361 |
| 0x900 from user | 36 | 31 | 197 | 201 |
| 0x900 from supervisor | 161 | 166 | - | - |
| 0x500 from user | - | - | 64 | 64 |

The supervisor 0x700 events pair one to one with the idle `sc` at
nanokernel address 0xf2412c, and their source attribution is uncertain.
A dash means the vector was not among those the profile listed. There was no 0x300 or 0x400 in steady state, and TCG raises no 0x600 (alignment). The idle Finder also took about 33 external interrupts (0x500) per second, which the table omits. The `twui` traps
come from 0x6806e8c0 and 0x6806e8c4, the 68k emulator's call into the
nanokernel.

An address space switch in the nanokernel (0xf231c0 to 0xf232c8) writes 16
segment registers and 12 BAT registers, and reads the PVR once. In
MacBench idle that is 2.6k switches per second, 41.7k `mtsr` and 31.3k BAT
writes per second. Of the BAT writes 20.8k per second changed the
register and 10.4k repeated the previous value, exactly one in three,
because the code writes zero first. The Processor and Floating Point
tests had no BAT writes and no `mtsr`.

The exception rate follows time, not work done. In the Processor test it
held at 5.0 to 5.2k `rfi` per second while the guest rate swung from 240M
to 680M instructions per second, and an earlier run on a 7400 model gave
4.06k `twui` per second at 1G instructions per second. The overhead should
therefore be modelled per second of wall time.

Misaligned accesses do not matter. The benchmark does 1.28M misaligned
`lswx`/`stswx` per second (ROM 0xffcf45fc and 0xffcf4600), but a 7450
handles those in hardware in big-endian mode, and the G4's `queue_intr`
of about 2.45k per second confirms they do not trap.

## Reconciling TCG with the G4 counters

The kvmstat logs from the G4 show two phases (rates per second, measured
on the G4):

| | Total exits | emulated | pf_storage | pf_instruc | sp_storage | sp_instruc | syscall | queue_intr | dec |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| 425k phase | 425k | 331.5k | 44.1k | 29.8k | 14.0k | 18.7k | 2.1k | 3.0k | 61 |
| 245k phase | 245k | 211.4k | 19.5k | 1.6k | about 0 | about 0 | 1.6k | 2.45k | 249 |

Most of the earlier analysis labelled the 425k phase as MacBench busy and
the 245k phase as quiet. The profile says the reverse.

* In MacBench idle TCG shows 357k privileged instructions per second,
  2.6k switches, 31k BAT writes and 42k `mtsr`. The 425k phase has 331k
  emulated exits and 33k `sp_*` exits per second, which is what BAT-write
  flushes would give.
* In the Processor and Floating Point tests TCG shows no BAT write and no
  `mtsr`. The 245k phase has `sp_*` at zero.

So the benchmark is most probably the 245k phase. This is an inference
from matching shapes, not a timestamped observation (experiment E1 below).
It makes the cost per exit during the benchmark (1 - 1028/2750) / 245k, or
2.4 to 2.7 microseconds, rather than the 1.4 to 1.5 the other labelling
gave. Part of that is probably reflection and fault exits costing more
than a plain emulated `mfsprg`. All cycle figures come from that guessed
native score.

An open gap remains. For the benchmark phase the G4 reports 211k emulated
exits per second and TCG predicts 87k. At the same 16.8 privileged
instructions per exception that means about 12k guest exceptions per
second on the G4 against 5.2k under TCG. About 8 to 10k exits per second
are outside every counter (reflected program interrupts go through
`kvmppc_core_queue_program` and are not counted; the two ways of
subtracting give 7.9k and 10.4k). Either the `twui` rate is higher on the
G4, or FP-unavailable reloads and other exits fill the gap. Every
estimate below inherits this uncertainty, and the 91% share assumes the G4
has the TCG mix.

## Ranked candidates

Gain models. The overhead in the benchmark phase is about 0.63 at 245k
exits per second. Model W holds exits fixed per second (as measured under
TCG): score = 2750 * (1 - 0.63 * remaining fraction). Model G scales exits
with guest work: score = 2750 / (1 + 1.70 * remaining fraction). Gains
below are after independent review, and are estimates.

1. **Paravirtualise the nanokernel exception path through the KVM PR magic
   page.** `mfsprg`/`mtsprg`, `mfsrr0/1`, `mtsrr0/1`, `mfdar`, `mfdsisr`
   and `mfmsr` become `lwz`/`stw` on a page that KVM already keeps in
   `vcpu->arch.shared`. About 91% of benchmark emulated exits are such
   instructions under the TCG mix, so about 190k of 245k exits per second
   if the G4 matches. Estimate: Processor 1028 to 1700-2400 (model G
   1750-2050, model W 2100-2400), FP similar. Idle phases lose 240-285k of
   330k exits per second but still spin. Confidence medium; 4 to 6 days.
   About 150 kernel lines: a ONE_REG to map the page, because only a guest
   hypercall sets it today, and a flag that keeps
   `kvmppc_critical_section` returning false (otherwise the idle-hang fix
   at `book3s.c:122` stops working). Sites are patched either on trap with
   a guest-physical allow list or from a poke list built from the plugin's
   site table, about 40 to 60 hot sites. Needs a free effective address:
   0xfffff000 is inside the ROM window 0xffc00000-0xffffffff and the
   override applies to all supervisor accesses (`book3s_32_mmu.c:300-310`).
   Snapshots must re-map the page after `loadvm`, and the launcher must
   never fall back to TCG with a patched image. `mtmsr`, `rfi`, `mtsr`,
   BAT writes, `tlbie`, DEC and HID0 still trap.
2. **Stop flushing the shadow segments on every MSR PR/IR/DR change**
   (`kvmppc_set_msr_pr`, `book3s_pr.c:509-522`). Every guest exception
   crosses it twice. The simple variant remaps all 16 segments eagerly,
   about 16 * 70-100 cycles, roughly one refault, against the 4 to 5
   refaults it avoids; the alternative caches 8 SR sets. The 245k phase
   has 21k segment refaults per second (pf_storage 19.5k plus pf_instruc
   1.6k with sp 0, cleanly identified). Estimate +2-5% alone and +5-12%
   after item 1. Idle: 13.7k exits per second, up to about 41k in
   MacBench idle shared with item 4. Confidence medium-high; about 1 day
   (eager) or 1-2 days (cache). Must invalidate on `mtsr`/`mtsrin`,
   set_sregs and sid-pool flush.
3. **Shorten every remaining exit.** (a) Stop clearing and restoring IBATs
   on every round trip, and clear only the valid DBATs 0-7. This also
   fixes a narrow BAT4-7 hazard during `ld_last_inst`. (b) Return
   `RESUME_GUEST` instead of `RESUME_GUEST_NV` (`book3s_pr.c:1110`) when
   the emulated instruction writes nothing in r14-r31. (c)
   `INIT_STACK_NONE` so the guest HTAB walk does not zero `pteg[16]`.
   The two reviews disagree on (a): 2-4% (40-80 cycles per exit) against
   4-10% (100-250 cycles, about 310k exits per second); take 2-6%. (b)
   about 1%, (c) 0.2-0.3%. The cost of a serialising BAT `mtspr` on the
   7450 is unmeasured. 1 to 1.5 days.
4. **BAT write flush narrowing, and optionally a context-switch
   hypercall.** Skip the write when the value is unchanged, defer the
   flush to guest entry so one flush covers 6 writes, flush only the old
   and new BAT ranges. The optional hypercall replaces the switch at
   0xf231c0-0xf232c8 (about 29 exits) with one. Processor and FP: 0.
   MacBench idle, Finder and applications together with item 2: at most
   about 74k of 425k exits per second (17%), the hypercall about 72k more
   at TCG's 2.6k switches per second. Attributing `sp_*` to BAT flushes
   is inferred. 1 day; hypercall 2-3 days.
5. **Light exits for what item 1 cannot remove.** (a) A real-mode fast
   path in the exit trampoline for SPRG, SRR and `mfmsr`: alone 1400-1800
   (the synthesis gave +15-28%, which does not match these scores against today's 1028 (+36-75%); the base of that percentage is unclear), nearly redundant after item 1, and the fallback if no safe
   magic page address exists; 3-5 days, high risk. (b) A sequence patch of
   the nanokernel's `ori rX,16; mtmsr; isync; lwz r27,0(r10); mtmsr;
   isync` DR window (0xf13300-0xf13314) into one trapping operation, about
   2 days. (c) Fast paths for `rfi` and DR-only `mtmsr`, 3-4 days. After
   item 1 about 3-10%, low confidence.
6. **Halt the vCPU when OS 9 idles** (`MSR[POW]` to `kvm_vcpu_halt`,
   `book3s_pr.c:493-501`). Score 0. Host CPU while idle 100% to roughly
   5-30%. `halt_wakeup` was 0 in all 83 samples. The idle CPU sits in the
   68k emulator's `twui` loop (18.4k per second at 0x6806e8c0/c4) plus the
   nanokernel idle `sc` (1.07k per second); the HID0/`mtmsr` nap path at
   0x002bea64-0x002beb04 runs only 92-167 times per second and KVM never
   halts. The nap gating bytes come from PVR-indexed tables
   (0xf11824-0xf11890): read them with the 7450 model. 0xf19100 rejects
   selectors above 11 while the idle task calls with r3=12. Confidence
   low-medium; hours (a poke of the idle loop) to days. The patched
   kernel's critical-section fix must be on the G4 first.
7. **Dirty log and VRAM.** Map VRAM read-only on read faults and mark
   pages dirty only on write (`book3s_32_mmu_host.c:180-199`). Today a page
   that is only read stays dirty, which re-triggers the whole-slot flush
   (`book3s_pr.c:1880-1885` walks up to 32768 hpte_cache entries). Running
   the guest at 640x480x8 means 75 VRAM pages instead of 300. Score 0 with
   a static screen, about 2-10% of CPU while the guest draws. About 1 day.
8. **Desktop and display work** (score 0). Confirmed: `dcbz` traps when the
   desktop fills VRAM with white, 64,800 traps and about 65-160 ms per
   full-screen fill, from glibc `memset` using `dcbz` on cache-inhibited
   VRAM emulated in `align.c:349-353`. A framebuffer-aware fill at one
   choke point fixes it; pull request #106 does this. Also: cap viewer FramebufferUpdateRequest and
   send none while hidden; a shared-memory display backend (5-15 ms per
   full frame); build flags `-mcpu=750 -mtune=7450 -O2` with an AltiVec
   unit chosen through HWCAP, small gain.
9. **Restore and launcher.** `classic kvm-92` copies 92kvm (internal
   snapshot, about 128 MB RAM plus 31 MB disk) into `/dev/shm`, about 160
   MB of tmpfs and probably much of the 12 s restore. Use an external
   vmstate plus a qcow2 overlay (an overlay alone breaks `-loadvm`). Nice
   the QEMU process, set `halt_poll_ns=0` once item 6 works, and
   `-global VGA.vgamem_mb=4`.
10. **Small items.** `mfpvr` to a constant, under 1% (853 per second in
    the benchmark); PERF_EVENTS and tracing in a lab kernel (the current
    kernel has no FTRACE or tracepoints, so a `kvm_exit` histogram cannot
    run on it); the blind slot clear in `invalidate_pte` is a correctness
    hazard; sid-map toggle per vCPU and primary PTEG first, under 1% each.

Not worth doing: a sid-map thrash fix (about 0%), MMIO and interrupt exits
(at most 0.3%), a newer QEMU (about 0% and it risks losing 32-bit KVM),
OpenBIOS PIO (5 to 12 s per cold boot only), and a timebase-jump theory for
the 578 run, which does not fit a steady slowdown.

The branch `powerpc/kvm-pr-fewer-exits` works on items 2 to 4: it keeps
shadow segments across mode changes, narrows the flush after BAT writes and
skips the non-volatile register reload after emulation.

## Item 1 as built

Status: implemented on `powerpc/kvm-magic-page`. Nothing has run on the
G4. Mac OS 9 has never run with the page, on the G4 or in an emulator:
it does not boot in nested KVM in reasonable time. The tests use small
guests and a test firmware. Nested and TCG timings are not G4
measurements.

The parts are `kvm-pr-magic-page.patch`, `qemu-kvm-magic-page.patch`,
`kvm-smoke` and the `classic` launcher. The
[Classic README](../platform/powerpc/classic/README.md#the-kvm-pr-magic-page)
describes how to use them and has the nested results. KVM patches each
site on its first trap, inside a list of guest-physical ranges. There is
no list of sites to build or load.

### The page address

The page is at 0xffffc000, effective and physical. It is a parameter of
the `magic-page` CPU property.

* The hot sites run in real mode, so the two addresses must be equal.
* The pages below 0x8000 are all in use.
* 0xffff8000 to 0xffffd000 had no access after OpenBIOS's first second
  in the TCG scans.
* Through translation these pages hold the 68k emulator's dispatch
  table. 0xffffc000 holds its entries for opcodes 0xF800 to 0xF9FF. The
  emulator runs in user mode, where the page does not apply.
* OpenBIOS's stack goes down to 0xffffe890. That is 6,288 bytes above
  this page, and 2,192 above 0xffffd000, the first choice.

A timestamp check looked for firmware use of the area after Mac OS had
started. It was two TCG cold boots with a `7450_v2.1` CPU. One reached
the Finder. The other hung at "Starting Up" and was stopped. In both,
OpenBIOS's last translated access at or above 0xffffb000 came 2,168,134
instructions before the nanokernel's first trap. OpenBIOS did not run
again. The page turns on only at that first trap, so firmware never sees
it on a cold boot.

### Coverage

These figures come from the TCG scan of Mac OS 9.2.1 with 128 MB and
MacBench 5. They count the instructions that can be patched.

* The default ranges, `f10000-f28000` and `0-3000`, hold 231 of the 240
  sites. 157 of those run after boot. The 9 outside are OpenBIOS and
  boot code, which keep trapping.
* The ranges cover 100.0% of executions in the idle Finder, MacBench
  idle, Processor and Floating Point phases.
* In the Processor test the hottest 10 sites are 60.3% of executions,
  20 are 88.6%, 40 are 97.1% and 60 are 99.6%.
* The patchable instructions are 5.48M of the 6.07M supervisor
  privileged instructions of the Processor phase.

The gain estimate in item 1 above has not changed. It is still an
estimate.

### Residual risks

* Supervisor code that reads the dispatch table at 0xffffc000 to
  0xffffcfff through translation would read the shared page. The scan
  saw no such read. Restart, sleep, other applications and debuggers
  were not exercised.
* QEMU undoes the patches at a reset by their encoding. A scan for
  original words that equal a replacement was done for pages 0xffff8000
  and 0xffffd000, not for 0xffffc000.
* The default ranges fit Mac OS 9.2.1 with 128 MB. With another ROM or
  memory size the gain can drop silently. `magic_patches` shows it.
* A word patched in supervisor mode and later run in user mode would not
  trap. The scans saw no patchable word in the ranges run in user mode.
* KVM flushes the instruction cache after each patch. Only the G4 can
  show that this is enough for a 7450.
* A deeper OpenBIOS stack on another boot path matters only if firmware
  runs while the page is on.
* The launcher gives the `kvm-smoke --magic` probe 20 seconds. That has
  not been tried on the G4. A timeout there starts KVM without the page.
* Not exercised by any test: the race that `cmpxchg` guards against,
  QEMU's exit when it cannot undo or restore patches, and
  `scripts/test-g4-kvm.sh` itself, which needs a built live archive.

### Queued G4 runs

Boot the disc that `build-g4-experimental.sh`, `pack-g4-experimental.sh`
and `make-g4-kvm-cd.sh` make, with `copland_kvm=1`. The build now
requires `KVM PASS` and `MAGIC PASS` from its emulated probe. Run one
benchmark at a time.

1. As mac, run `kvm-smoke`. Every line must be `ok`, with `KVM PASS` and
   `MAGIC PASS`. Note the magic page cases' exits per iteration.
2. Run `kvm-smoke time`. It gives the ticks per trapped and per patched
   `mfsprg`, which calibrates the gain models (E3).
3. Run `CLASSIC_MAGIC=0 classic kvm-92`. Log KVM's counters every second
   with timestamped markers, as in round 1. That logger is not in this
   repository. Run MacBench 5 Processor and then Floating Point. Note the
   scores and close the session.
4. Run `classic kvm-92`, which has the page, with the same logging and
   tests. Check that no `KVM magic page probe failed` line appears. If it
   does, set `CLASSIC_PROBE_TIMEOUT=60`. Also log `magic_patches`. About
   150 to 230 are expected after MacBench.
5. Repeat steps 3 and 4 once in the other order.
6. Make one cold run of `CLASSIC_MAGIC=0 classic kvm-hd` and one of
   `classic kvm-hd`.
7. Choose Special > Restart in a session with the page. Mac OS must start
   again and reach the Finder.
8. Optional: save a state with the page on, in a spare copy of `92kvm`,
   as the README describes but with `-cpu host,magic-page=0xffffc000`. It
   must restore with `classic kvm-92`. A manual TCG `-loadvm kvm` of the
   same file must stop with a message.

The page passes if emulated exits per second in the benchmark phase fall
by at least 85%, `pf_storage` does not rise, the idle Finder still takes
timer interrupts (the cursor blinks and the clock moves) and the scores
rise.

## How far toward 80 to 90% of native

The native score is a guess of 2500 to 3000 (1028 is 34 to 41% of it).
Experiment E2 replaces it. The stages are estimates:

| Stage | MacBench Processor | Share of native |
|---|---|---|
| Today (measured) | 1028 | 34-41% (guessed native) |
| After items 2 and 3 | about 1100-1250 | about 40-45% |
| After item 1 | about 1700-2400 | about 62-87% (point estimate 2000-2100, 73-80%) |
| After item 5, if needed | about 2200-2550 | about 80-90% |

The last row needs three things: exceptions stay time-driven at about 12k
per second or fewer; a magic-page address exists that collides with
nothing; the cost per exit stays near the low end.

The ceiling of KVM PR on a 7450: the guest always runs with host MSR[PR]=1,
so each guest exception first enters the host and is reflected, and its
`rfi` traps. That is at least two full exits per exception, more for
DR-window `mtmsr` and FP or AltiVec unavailable. At about 12k exceptions
per second, 2 to 3 exits each, 1.2 to 2.5 microseconds per exit, that is 3
to 9% of the CPU. Add system calls (1.6k per second), DEC (about 250),
residual shadow MMU faults, and cache and TLB pollution from the exit path
(the 256 KB L2 is shared). Practical ceiling for CPU-bound Processor and
FP: about 85 to 92% of native. Workloads that switch address spaces often
sit lower unless items 4 and the switch hypercall are done, and idle never
reaches native behaviour without item 6. On paper 80% is reachable with
items 1 to 3 (and 5); 90% is the edge of what PR can do. No stage is
proven.

## What QEMU can measure and what transfers to the G4

Tools: TCG on Apple silicon with the plugin; a nested KVM PR guest (the
emulated G4 running Copland with the patched `kvm-pr`, as `kvm-smoke`
does); a plugin on the outer QEMU counting host-kernel instructions per
exit; icount is unusable on Homebrew 11.1.2.

Transfers (same code paths): privileged instructions per guest exception,
per site and per opcode; the patchable fraction; mode changes per
exception and segments touched between them; BAT and SR writes per switch;
KVM exit counts for a given micro-guest; host-kernel instructions per exit
and the number of serialising `mtsr`/`mtspr`; correctness of patches and
fast paths; bytes copied per display frame.

Transfers roughly: exception and switch rates per second. Benchmark
exceptions are time-driven, idle polling scales with guest speed, and the
211k against 87k gap shows the per-second rate can be 2.4 times off.

Does not transfer: wall time and scores under TCG or nested KVM; cycles
per exit and the cost of serialising SR or BAT writes on the 7450; L2, TLB
and hash-table miss costs (the flush walk); real 7450 exception latency;
the `dcbz` alignment trap cost (TCG does not trap it on cache-inhibited
memory); store gathering and VRAM bandwidth; and the magic page itself
(0xfffff000 is ROM under TCG, and TCG has no PR magic page). It can be
tested only in nested KVM or on the G4. Mac OS 9 does not boot in nested
KVM in reasonable time (OpenBIOS took over ten minutes).

Method per candidate, QEMU first and the G4 last:

* Item 1. Extend the plugin into a KVM-PR exit predictor: count every
  supervisor privileged instruction as an exit, every PR/IR/DR change plus
  the first touch of a segment as a refault, every reflection, and every
  BAT write followed by distinct page refills; re-run with patched sites
  free to get predicted exits per exception before and after. Log every
  supervisor access to 0xffff8000-0xffffffff and to candidate low pages
  (0x3000-0x7fff) through boot, MacBench and the Finder to choose the
  address. In nested KVM run a `kvm-smoke` micro-guest looping `mfsprg`,
  `mtsprg` and `mfsrr0` with patched opcodes: `emulated_inst_exits` should
  go to 0, values must be bit exact, the critical-section flag must hold,
  and `savevm`/`loadvm` must re-establish the page. On the G4 emulated
  exits per second should fall by at least 85% in the benchmark phase.
* Item 2. The plugin predicts about 21k per second (benchmark) and 13.7k
  (idle) at G4 rates. A nested micro-guest alternating `mtmsr`/`rfi`
  across 3 to 4 segments should drop from 4 `pf_storage` per iteration to
  0. On the G4 `pf_*` minus `sp_*` should be near 0 in the benchmark phase.
* Item 3. A plugin on the outer QEMU counts host-kernel instructions and
  serialising instructions per exit before and after. On the G4 a
  `kvm-smoke` loop of 10^6 `mfsprg` timed with the timebase gives cycles
  per exit; that one number also calibrates every gain model above.

## Experiments queued for the G4

* **E1.** Run MacBench test by test with kvmstat every second and
  timestamped markers. Confirms which phase is the benchmark and gives
  clean counts for Processor and FP separately.
* **E2.** Measure native MacBench 5 by booting Mac OS 9.2.x natively on
  the Quicksilver, which supports OS 9. This replaces the 2500-3000 guess
  that every percentage here rests on. It is the most important missing
  number.
* **E3.** A 10^6 `mfsprg` micro-guest for cycles per emulated exit, and
  `mtsr` and BAT round trips.
* **E4.** A lab kernel with counters for reflected DSI/ISI, segment
  refaults, mode switches by source, flush causes and emulated exits by
  SPR or opcode (through `KVM_GET_STATS_FD`, which needs no tracing).
  These explain the 211k against 87k gap and the 8 to 10k uncounted exits.
* **E5.** (QEMU) The exit predictor plugin and the address collision scan
  for item 1. Read the nanokernel nap gating table for PVR 0x8000. Log
  the MSR written at 0x002bea64-0x002beb04 to see whether POW is ever
  requested.
* **E6.** The 578 restored run: compare `dec_exits` and `emulated_inst`
  between a cold run and a restored run. Likely cause: the decrementer or
  THRM pokes were not reapplied after `loadvm`, or the other QEMU build;
  not the timebase.
* **E7.** Run with the viewer stopped (SIGSTOP) and running, and with the
  screen static and then animating, to see how much `pf_storage` and
  flush work comes from the display path and what `hpte_cache_count` is
  during MacBench.

Unresolved: whether the magic page at 0xffffc000 collides with anything
in real use; who owns the idle loop (68k `twi` loop or the nanokernel idle
`sc`); whether the 7450's per-`mtspr` BAT cost makes item 3 worth 2% or
10%; whether the G4 kernel really allocates DBAT4-7.

## Recommended order

1. Measure first (2 to 3 days): E1 to E4, then a lab kernel with the extra
   counters above.
2. Low-risk kernel changes (3 to 4 days): items 2 and 3, the value-skip and
   deferred flush of item 4, item 7's read-only VRAM mapping, and the
   `invalidate_pte` fix. Test each on a nested micro-guest, then on the
   G4.
3. Item 1 (4 to 6 days), including the `mfpvr` constants and
   save/restore handling.
4. Re-measure. Do item 5(b), then 5(a) and 5(c), only if the remaining
   exits still cost more than about 10%.
5. In parallel: item 6 once the patched kernel is on the G4, the `dcbz`
   fill and viewer cap, and the launcher changes.
