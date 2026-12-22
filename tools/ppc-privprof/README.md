# privprof: privileged-instruction profile of a PowerPC guest

A QEMU TCG plugin that counts what a 32-bit PowerPC guest does in
supervisor mode. Under KVM Book3S PR every one of those instructions is an
exit to the host, so the counts say where a PR guest would spend its exits
before anyone runs it on a G4. It was written to study Mac OS 9 and
MacBench 5 on the Quicksilver G4 (see "Where the time goes under KVM" in
[platform/powerpc/classic/README.md](../../platform/powerpc/classic/README.md)).

## What it counts

* Supervisor privileged and sensitive instructions by class and by site
  (guest PC and opcode): `mfmsr`, `mtmsr`, `mfspr`/`mtspr` of SPRG0-3,
  SRR0/1, DAR, DSISR, DEC, SDR1, PVR, HID0, THRM1-3, the BATs and so on,
  `mtsr`, `mtsrin`, `tlbie`, `rfi` and `sc`. The same classes are counted
  for user mode, split by MSR[PR] at translation time. The check option
  verifies that split against the live MSR.
* Guest instructions and translation blocks by mode, and, with
  `tbprof=on`, executions of each supervisor translation block by start
  PC, which shows the hot kernel paths.
* Exceptions by vector and by whether they came from user or supervisor
  code (SRR1[PR]), with the source PC for the 0x300 (DSI), 0x400 (ISI),
  0x600 (alignment), 0x700 (program), 0x800 (FP unavailable), 0xc00 (system
  call), 0xf20 (AltiVec unavailable) and 0x1000-0x1200 vectors.
* Values written to BAT registers (SPR 528-575) and segment registers:
  whether each write repeats the previous value, and how many writes fall
  into one group of consecutive BAT writes. This gives writes per address
  space switch.
* With `align=on`, the first access of FP loads and stores, `lmw`/`stmw`,
  string and `lwarx`/`stwcx.` instructions that is not aligned to a word
  (an extra column counts word-aligned doubles that are not doubleword
  aligned). It slowed the guest by about 15% in one run (MacBench Processor 1613 against 1891 under TCG).
* THRM1-3 emulation. QEMU's 7450 model never completes a thermal
  comparison, and Mac OS 9 polls it with interrupts off. The plugin
  completes it against a fixed 40 degrees, as the Copland KVM patch does,
  and counts each emulated access. Turn it off with `thrm=off`.

Output, for `out=PREFIX`:

* `PREFIX.tot`: one line every 5 s with cumulative counters (`ins_s`,
  `ins_u`, `s:<class>`, `u:<class>`, `Xs<vector>`, `Xu<vector>`, BAT and SR
  counters). Subtract two lines for a rate.
* `PREFIX.sites.NNN`: a dump every `siteiv` seconds (default 30) with
  lines `P` (privileged site), `B` (supervisor translation block), `A`
  (misaligned site) and `E` (exception source PC). Subtract two dumps for
  the profile of one phase.
* `PREFIX.regs`: the register names the plugin saw.

## Options

`-plugin privprof.dylib,out=PREFIX,option=value,...`

| Option | Default | Meaning |
|---|---|---|
| `out=` | `privprof` | Output prefix |
| `siteiv=` | 30 | Seconds between site dumps |
| `tbprof=on\|off` | on | Supervisor translation block profile |
| `thrm=on\|off` | on | Emulate THRM1-3 |
| `align=on\|off` | off | Misalignment counts |
| `rdtb=on\|off` | off | Add the guest timebase to each `.tot` line (needs register access in every privileged-instruction callback, so it is slower; an earlier version read all ones because those callbacks had no register access) |
| `check=on\|off` | off | Compare translation-time mode with MSR in every callback (slow) |

## Build and run

On macOS with Homebrew QEMU 11 (plugin API 7) and glib:

    cc -O2 -Wall -shared -fPIC -undefined dynamic_lookup \
       -I/opt/homebrew/include/glib-2.0 -I/opt/homebrew/lib/glib-2.0/include \
       -I/opt/homebrew/include -o privprof.dylib privprof.c

On Linux, link as a normal shared object (`-shared -fPIC`, no
`-undefined dynamic_lookup`) with `pkg-config --cflags glib-2.0`. Newer
QEMU may change the plugin API; the file builds against 11.1.2.

`run-example.sh` boots a guest with a throw-away qcow2 overlay on top of
your disk, so the original is never written, and runs the plugin:

    BASE=guest.img FW=/path/to/qemu-firmware PLUGIN_ARGS=tbprof=off \
      ./run-example.sh

Use `CPU=7450_v2.1` (the default of the script) when the question is about
a 7450 G4: its PVR, 0x80000201, is the PVR of the Quicksilver, and Mac OS 9
picks its code paths from it. `-cpu G4` is a 7400 and takes other
paths. Run one instance at a time, nice, with `-accel tcg,thread=single`.
Do not use `-icount` on Homebrew QEMU 11.1.2: the guest clock crawled by a
factor of about 270 while the guest idled.

Take timestamped notes when you change guest phase (idle, benchmark, ...)
so the dumps can be matched to phases afterwards. The QMP socket the
script opens accepts `screendump`, `send-key` and `human-monitor-command`.

Helpers:

* `rates.py PREFIX.tot [keys]` prints per-second rates between `.tot`
  lines, with privileged instructions per second and per million guest
  instructions.
* `phasediff.py PREFIX.sites.A PREFIX.sites.B [N]` prints the profile of
  the interval between two dumps: class totals, top sites, exceptions by
  vector, top exception sites, hottest supervisor translation blocks.

## What the counts say about real hardware

Transfers to a real KVM PR host, because it is the same guest code:

* privileged instructions per guest exception, per site and per class;
* how many of them can be patched or paravirtualised, and which sites;
* BAT and segment register writes per address space switch, and whether
  the written values change;
* how often the guest changes MSR[PR/IR/DR], and which exceptions it
  takes by vector.

Transfers only roughly: rates per second. During a benchmark the
exceptions followed wall time, not work done; idle polling follows guest
speed. TCG ran the guest at an unrelated speed, so a rate per second here
is a rate at that speed.

Does not transfer: wall-clock time, benchmark scores, cycles per exit, the
cost of serialising segment or BAT writes, cache, TLB and hash-table
misses, and anything about a real 7450's exception latency. TCG does not
trap `dcbz` on cache-inhibited memory or on alignment, and has no PR magic
page (0xfffff000 is ROM under TCG), so patches that use it cannot be
tested here. One run found 91% of the benchmark's supervisor privileged
instructions (each would be an exit under PR) to be SPRG/SRR/MSR moves under TCG, while the real G4 showed 2.4 times as many emulated
exits per second as TCG predicted; counts per exception held, rates per
second did not.

Treat the output as a map of where exits come from and a check of a
patched site list, not as a speed estimate.

## Licence

GPL version 2 or later.
