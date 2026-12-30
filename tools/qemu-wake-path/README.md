# wakepath: what the kernel does for one timed wake, counted in QEMU

`wakepath.c` is a QEMU TCG plugin for an m68k Linux guest on a q800.
`wakecnt.c` is the guest program it counts: a busy loop (wake-probe's
`reg` load) with no waker, with a waker thread, or with a waker process
that loops on `poll(NULL, 0, T)`. `analyse.py` turns the plugin's dump into
per-wake figures and a per-symbol histogram. It counts. Nothing it prints
is a timing of a real 68040.

## What it counts

Inside windows that the guest marks (`move.l #0x5741XXXX,%d7`, see the
plugin's header):

* instructions of every translation block, by mode, with the block's start
  address (so `analyse.py` can name the kernel function);
* every access to QEMU I/O memory (the Mac's VIA1/VIA2, SCC, ESP, ...),
  by address and instruction;
* CINV, CPUSH, PFLUSH, PTEST, FSAVE, FRESTORE, FMOVEM, MOVEC, MOVES, RTE,
  STOP, by instruction;
* exceptions and interrupts, by vector, from user or supervisor mode;
* with `callers=ADDR:ADDR...`, the return addresses of the named kernel
  functions on entry.

It also runs a crude model of the 68040's caches and ATCs over the same
accesses: 4 KB I and D caches of 16-byte lines, 4 ways, LRU (the real
replacement is pseudo-random), copyback with allocation on a write miss,
no caching of I/O; 64-entry I and D ATCs, 4 ways, LRU, supervisor entries
global. CINVA/CPUSHA and PFLUSHA(N) empty the models. The model has no
write-through pages (page tables), no store buffer and no table-walk
memory traffic. Its miss counts are estimates, not measurements.

The background (the 100 Hz tick, QEMU's ADB autopoll at about 200
interrupts a second, daemons) is removed by the control windows: their
counts per guest instruction, times the waker window's instructions, are
subtracted. Under `-icount` with a CPU that never idles, guest
instructions are virtual time.

## Use

    cc -O2 -Wall -shared -fPIC -undefined dynamic_lookup \
       $(pkg-config --cflags glib-2.0) -o wakepath.dylib wakepath.c
    m68k-linux-gnu-gcc -m68040 -O2 -static -s -pthread -o wakecnt wakecnt.c
    # append a cpio with /wakecnt to the build's initramfs.cpio.gz
    PLUGIN_ARGS=callers=4140a0:d3a6 \
      run.py OUT vmlinux initramfs-wake.cpio.gz wakepath.dylib -n 400 -t 20 -r 3
    nm -n vmlinux > System.map
    analyse.py OUT/wake.dump System.map 400 45

On Linux, drop `-undefined dynamic_lookup` from the plugin build.

## Limits

* QEMU executes the guest's code. Counts of instructions, I/O accesses,
  traps and flushes transfer to a real Quadra running the same kernel.
  Cycles, cache and ATC behaviour do not: the model above is a guess at
  them.
* With `-icount`, an I/O access that is not the last instruction of its
  block makes QEMU run the block again with only memory callbacks. The
  plugin counts its instructions once. The I/O by address table is exact.
* The background subtraction is statistical. Functions on QEMU's ADB path
  show a few instructions of noise either way; the analysis lists the most
  negative rows as the noise floor.

## Licence

GPL version 2 or later.
