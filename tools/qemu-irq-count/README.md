# m68kcount: per-thread instruction and kernel-entry counts on a QEMU q800

`m68kcount.c` is a QEMU TCG plugin for m68k Linux guests. For every Linux
thread it counts the instructions run in user and supervisor mode, the
kernel entries by exception vector, and the privileged, FPU-state, A-line
and EMUL_OP instructions run. It was written to count what the macbox Mac
thread does per Mac 60 Hz interrupt while the Mac computes (Speedometer
4.02's CPU test in the Bluebox). It counts. It does not time anything, and
nothing it prints is a timing of a real 68040.

## How it works

* **Threads.** m68k Linux keeps each thread's kernel stack in one 8 KB
  block, so the supervisor stack pointer rounded down to 8 KB names the
  thread. The plugin reads it in the discontinuity callback of every
  exception and interrupt, and in every supervisor RTE. The instructions
  between those points go to the last thread seen. A context switch inside
  the kernel is noticed only at the next entry or RTE, so a few kernel
  instructions after `switch_to` go to the previous thread.
* **Mode.** m68k translation blocks are keyed by SR[S], so the mode is
  read once, when a block is translated.
* **Entries.** In the discontinuity callback the CPU has already pushed its
  frame. The old SR says whether the entry came from user mode, and the
  format/vector word gives the vector.
* **Kernel episodes.** An episode runs from an entry from user mode to the
  RTE back to user mode. The plugin keeps a count and the supervisor
  instructions for each entry vector. With `adb=` and `timer=` (the
  addresses of `macii_interrupt` and `via_timer_handler`) it also flags
  episodes in which those handlers ran. Use this to remove QEMU's ADB
  interrupts (see below).
* **Mac interrupt episodes** (`irqpc=`). An episode starts when the kernel
  returns to the Mac's interrupt entry. It ends at the return to the Mac PC
  where the kernel entry before it came from. A delivery whose return PC
  does not match is dropped after 2 M instructions and counted as
  aborted.
* **Mac Ticks.** At each dump the plugin reads the Mac's Ticks ($16A)
  from the next user block below `lowpc`.

## Build

On macOS with Homebrew QEMU 11 (plugin API 7):

    cc -O2 -Wall -shared -fPIC -undefined dynamic_lookup \
       -I/opt/homebrew/include/glib-2.0 -I/opt/homebrew/lib/glib-2.0/include \
       -I/opt/homebrew/include -o m68kcount.dylib m68kcount.c

On Linux, drop `-undefined dynamic_lookup` and use `pkg-config --cflags
glib-2.0`.

## Options

`-plugin m68kcount.dylib,out=PREFIX,...`

| Option | Default | Meaning |
|---|---|---|
| `out=` | `m68kcount` | output prefix: `PREFIX.dump`, `PREFIX.regs` |
| `iv=` | 0 | seconds between automatic dumps (0: only on request and at exit) |
| `lowpc=` | `40000000` | user PCs below this count as Mac code |
| `adb=`, `timer=` | none | kernel addresses of `macii_interrupt` and `via_timer_handler` (from the build's vmlinux) |
| `irqpc=` | none | the Mac address the kernel returns to when it delivers a Mac interrupt (the top RTE redirect target with about one per tick, from a first run) |

A dump is written whenever `PREFIX.req` appears. Its first line is the
label, and the plugin deletes the file. `analyse.py PREFIX.dump series`
prints one line per dump. `analyse.py PREFIX.dump window A B` prints
everything between dumps `A` and `B`: the Mac thread (the thread with the
most user instructions below `lowpc`), its entries, episodes and
instructions, the per-tick figures and the other threads.

## Driving the Bluebox

`drive.py OUT BUILD DISK [ICOUNT]` boots a q800 at 640x480x8 with
`desktop macbox rootshell` (set `APPEND` to change it) under the plugin.
It then reads commands from `OUT/cmd`: `shot`, `click`, `key`, `wait`,
`sh`, `usr` (SIGUSR2 to macbox), `dump`, `mark` (a dump, then `usr`) and
`quit`. See the script's docstring.

* BUILD needs `vmlinux` and an initramfs with a Mac ROM. If the build has
  none, append a cpio holding a root-owned 0444 `etc/macbox/ROM` made from
  your own ROM. Keep that file under `out/`. It must never be committed.
* DISK is a copy of your System 7.5.3 disk with the application you want in
  `:System Folder:Startup Items:` (`hcopy -m app.bin ':System Folder:Startup
  Items:'`).

`-icount shift=6,sleep=off` (the default) makes virtual time
64 ns per instruction, about 15.6 M instructions per second. While the
guest computes, Mac Ticks then advance at 60/s of virtual time, so "per
second" means per virtual second at that rate. While the guest is idle,
`sleep=off` makes the clock jump ahead, so idle windows say nothing per
second.

## What transfers to a real Quadra and what does not

* **Transfers:** counts per event, such as kernel entries per Mac tick by
  kind, privileged instructions per tick, kernel instructions per entry,
  and which sites trap. The guest code is the same, and the 60 Hz paths
  follow the tick.
* **Transfers only roughly:** user-code instructions per tick. They depend
  on how fast the CPU is, and QEMU's 64 ns per instruction is not a
  68040's average.
* **Does not transfer:** times, cycles, cache and ATC effects, scores.
* **QEMU artifacts:** QEMU's ADB autopoll raises about 200 VIA1 interrupts
  per second, each with several more inside the kernel. The real Quadra
  shows about 2/s. Remove them with the `adb=` flag. QEMU has no BlueSCSI
  Wi-Fi, so the ESP interrupts of the real machine's Wi-Fi polling are
  missing.

## Licence

GPL version 2 or later.
