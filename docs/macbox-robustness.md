# macbox robustness and colour

This page covers four things: dirty HFS volumes, colour, exceptions in Mac
code, and the clock glitch. Each section says how it was tested and gives the
results. The evidence lives under `out/` in the worktree that did the work
(gitignored). Unless a test says otherwise, it ran on QEMU q800 with 128 MB,
the `-g 800x600x8` screen, and `images/system753.dsk` through a qcow2
overlay.

## 1. Dirty boot volumes (fixed)

Booting a volume whose HFS "unmounted cleanly" bit is clear used to crash
macbox with a SIGSEGV at 0200dc0c. The cause was two ROM bugs. They are
described in detail in docs/known-issues.md ("Fixed: a boot volume marked
...") and fixed in third_party/basilisk/src/rom_patches.cpp:

- MountCheck has a ceil-divide helper that uses `divu.w`. It overflows on
  extents files of 768 KB or more, so MountVol returns -60.
- The boot retry path then calls DisposePtr on a stale pointer.

S50macbox now deletes "Shutdown Check" and then marks the volume dirty again
(`hfsclean -d`). Mac OS therefore runs MountCheck, which repairs the file
counts that Linux left behind.

How to test: clear bit 0 of byte 1034 of a copy of the disk (drAtrb bit 8),
then boot it with `scripts/qemu-test.py --disk COPY --append macbox --shots 90,180,270`
(add `-icount shift=7` to QEMU when the host is busy, see section 4).

| run | disk, cmdline | result |
|---|---|---|
| out/d1 | dirty, `macbox shutdownwarn` | Finder with the "not shut down properly" alert, which is expected with shutdownwarn. MDB counts went 445 -> 446 and 3 -> 4. |
| out/d2 | dirty, `macbox` | Finder with no alert (out/d2/shot-270s.png). S50 printed "was not unmounted cleanly; Mac OS will check it". |
| out/c2 | clean, `macbox` | Finder with no alert. |
| out/rt1 | dirty, MountCheck patch off | Flashing "?" disk, with macbox still alive. |
| out/fin-dirty2, out/fin-clean2 | as d2 and c2, final build (commit 20b63b0), `-icount shift=7` | see "Final check" below |

## 2. Colour

Colour works; it was only switched off. On macbox's screen, system753.dsk
starts in 256 grays. Its Display Preferences hold a Basilisk 'scrn' entry for
640x480 only. When no 'scrn' matches the screen, the Display Manager falls
back to grays. XPRAM has no gray flag, so it plays no part.

Tested interactively in out/ia (`sendkey` and `mouse_move` through the QEMU
monitor):

- Monitors showed "Grays: 256". Clicking "Colors" turned the screen colour
  at once.
- The colour count comes from /private/tmp/.../colors.py in the session that
  did the work. It counts pixels with r != g or g != b.

| screenshot | non-grey colours | non-grey pixels | Apple menu logo |
|---|---|---|---|
| out/ia/i9.png (before, grays) | 0 | 0 | grey |
| out/ia/i10.png (after "Colors") | 240 | 264575 | 00cd00 ffff00 ff8700 e70000 ff00b3 0000e7 (rainbow) |

Mac OS writes the setting to disk only on Shut Down or Restart, and macbox is
normally killed. After Special -> Restart, Display Preferences gained
'scrn' 11477 (800x600, mode 0x80, gdFlags 0x8801, base 0xc1012e00), and
'dmpg' 0 now points to it.

**Making colour the default.** `scripts/mac-display-colors.py DISK --colors`
writes those same bytes into a raw disk image, in place. It rewrites the
existing Basilisk 'scrn' entry, so no space is allocated and the fork keeps
its size. Run it without options to list the entries. Run it on the images
we ship; images/system753.dsk itself was left unmodified (tests used copies).

| run | disk | non-grey colours | non-grey pixels | logo |
|---|---|---|---|---|
| out/c2/shot-270s.png | system753.dsk as is | 0 | 0 | grey |
| out/col2/shot-280s.png | copy patched by the script | 13 | 355610 | rainbow |

Gaps:

- Only 800x600 is verified. The ID that Mac OS uses for other sizes is not
  known, so `--size` accepts only 800x600.
- There is no `--grays` option to undo the change.

### Thousands or millions of colours

macbox offers a single video mode: the depth that the kernel's macfb reports
(video_fbdev.cpp builds one `video_mode` from FBIOGET_VSCREENINFO). Two
things fix that depth at boot:

- macfb has no `fb_check_var` or `fb_set_par`, so FBIOPUT_VSCREENINFO cannot
  change the depth. The depth comes from the bootinfo
  (`mac_bi_data.videodepth`), which the booter or QEMU's `-g` sets.
- QEMU's q800 framebuffer (hw/display/macfb.c) has 1, 2, 4, 8 and 24 bits at
  640x480 and 800x600. It has no 16-bit mode.

So:

- **Millions in QEMU works today**, with no code change: boot with
  `-g 800x600x24` (qemu-test.py fixes `-g 800x600x8`, so start QEMU by
  hand). The results:
  - macfb reports "800x600x24, linelength=3328", which is 32-bit xRGB
    pixels, the Mac's own 32-bit layout. macbox logs "24 bpp, 3328
    bytes/row" and offers VDEPTH_32BIT.
  - Since `fb_map.h`, full-screen macbox draws such a screen as 32 bpp
    (rows of at least four bytes a pixel), as desk does. It therefore also
    offers the shadow depths below it (1 to 8 bits, video_shadow.cpp), and
    the Linux Terminal's question box draws 4-byte pixels there.
  - Plain system753.dsk comes up in grays (out/d24/s1.png, grey Apple logo).
  - A copy patched by `mac-display-colors.py --colors` comes up in colour
    (out/d24c/s1.png). The Apple logo colours are 00bb00 ffff00 ff6600
    dd0000 ff0099 0000dd. They differ from the 8-bit palette values, so this
    is direct colour.
  - The same 'scrn' works for both depths because macbox lists one depth,
    which is always mode 0x80.
  - Cost: 1.9 MB of frame buffer instead of 0.5 MB, and every QuickDraw blit
    moves 4 times the bytes. That is slow on a real 68030.
- **Thousands on real hardware:** set the Mac to Thousands before booting
  Linux. The booter passes 16 bpp and macfb reports RGB 555, which matches
  the Mac's layout, and macbox offers VDEPTH_16BIT. This has not been tested.
- **Switching depth from the Monitors control panel at run time** would need
  two changes:
  1. Kernel: an `fb_set_par` in macfb for each video card, programming that
     card's depth registers. This is per-card work, and QEMU's macfb would
     need a 16-bit mode.
  2. macbox: one `video_mode` per depth, with `switch_to_current_mode`
     calling FBIOPUT_VSCREENINFO.

  This is not done.

## 3. Exceptions in Mac code go to Mac OS

Before this change, an illegal, F-line or unemulated privileged instruction
in Mac code made macbox exit with "unhandled SIGILL".
`mac_exception()` in macbox/basilisk/main_macbox.cpp now builds a 68040
format 0 frame, the same frame the A-line path builds: vector offset word,
then PC of the instruction, then SR. It sets the virtual S bit and jumps
through the Mac's vector:

| instruction | vector |
|---|---|
| line 1111 (F-line) | 0x2c |
| privileged (`si_code` ILL_PRVOPC) | 0x20 |
| other illegal | 0x10 |

macbox logs the first 20 deliveries, for example
`macbox: opcode fe00 at pc 0200f456 -> Mac exception vector 2c (0208d9fe)`.

It still quits with the old dump in these cases:

- the instruction is not in Mac RAM or ROM;
- the vector is odd, below 0x100, or outside RAM and ROM (for example the
  -1 fill early in boot);
- a7 is outside RAM;
- the same pc faults 1000 times in a row, meaning the Mac handler keeps
  returning to it.

`movec rn,vbr` and `movec vbr,rn` now work with any register. Writes are
ignored and reads return 0, as before for d0 and d1. The first test found
that the ROM's F-line handler runs `movec a2,vbr`. Without this change, that
handler ended in an endless privilege-violation loop.

How to test: leave `macbox` off the kernel command line and run macbox by
hand from the serial shell. There are two ways to inject an instruction:

- `MACBOX_BREAK=f456:fe00` writes the opcode at a ROM offset. f456 is the
  MountCheck helper, so this needs a dirty disk, and the instruction runs
  early in boot.
- `MACBOX_USR2_OPCODE=4afc` with Mac OS up: then
  `kill -USR2 $(pidof macbox)`. The next A-line trap is taken as that
  opcode.

The script used is in the work session as usr2run.sh. It runs
`hfsclean /dev/sda`, mounts the disk, removes Shutdown Check, starts macbox
in the background, waits 330 s, then sends SIGUSR2.

| run | injected | macbox log | screen | macbox |
|---|---|---|---|---|
| out/ill7 | `4afc` in place of trap a055 at 0200b578 | `-> Mac exception vector 10 (020026f4)` | "Sorry, a system error occurred. illegal instruction" with a Restart button (out/ill7/shot-400s.png) | alive (`MACBOX_ALIVE`) |
| out/ill9 | `fe00` | (log not collected, see below) | "Sorry, a system error occurred. error type 10" (out/ill9/shot-440s.png; ID 10 = line 1111 trap) | not checked: the guest livelocked afterwards. Only a running macbox can draw that box. |
| out/ill4 | `4afc` at ROM+f456, early boot | `-> Mac exception vector 10 (020026f4)` | Happy Mac, then SIGSEGV at 02045c54 | exits |
| out/ill3 | `fe00` at ROM+f456, early boot | `-> Mac exception vector 2c (0208d9fe)` | same as ill4 | exits |

ill3 and ill4 are not regressions, and they show what a real Mac does:

- Before the system heap is up, the ROM's error code goes to the "Sad Mac"
  path (Test Manager, ROM+0x46xxx and 0x4a616).
- That path plays the error sound by poking the ASC at 0x50f14800.
- Mac I/O space is not mapped in a macbox process, so this is where macbox
  stops. Before this change, it stopped one step earlier with "unhandled
  SIGILL".
- Mapping a dummy I/O page would get to the Sad Mac screen. Not done.

In ill9, the guest kernel livelocked after the bomb box was on screen. See
the hrtimer note in section 4. The macbox log could not be collected.

## 4. The CLOCK_MONOTONIC glitch (analysis only, not tested)

The symptom: about once per long run, one CLOCK_MONOTONIC read comes back
about 5480 s ahead, and the next read is back to normal. 2^32 cycles at the
783360 Hz VIA clock is 5482.7 s. So the timekeeping core saw the clocksource
step backwards by a small amount, and the 32-bit masked subtraction turned
that into +2^32 cycles.

**Where it comes from.** `mac_read_clk()` in arch/m68k/mac/via.c works out
the time like this:

    clk_total + clk_offset + (VIA_TIMER_CYCLES - (vT1CH << 8))

- `clk_offset` becomes one period as soon as a read sees the timer-1 IFR bit
  set while the counter is not 0xFF. The timer interrupt then adds one period
  to `clk_total` and clears `clk_offset`.
- This assumes one interrupt per wrap. If two wraps happen before the
  handler runs, the clock loses one period.
- Before the handler runs, a read can return
  `clk_total + period + elapsed`. After the handler, a read in the same
  period returns `clk_total + period + smaller elapsed`. That is a backward
  step of up to one period (10 ms at HZ=100).
- `timekeeping_cycles_to_ns()` cannot catch this:
  - The via1 clocksource has `.mask = CLOCKSOURCE_MASK(32)`, and its
    `max_cycles` is clamped to the mask, 0xffffffff.
  - The "negative motion" check (delta > max_cycles) therefore never fires
    for a 32-bit counter.
  - The delta becomes about 2^32 cycles.
  - The next update moves `cycle_last` past the bad read, so only one read
    is affected, which matches the symptom.

**Why QEMU makes it likely.** In QEMU's hw/misc/mos6522.c, `mos6522_read()`
handles a counter read after the expiry time by setting IFR_T1 and
rescheduling timer 1, without calling `mos6522_update_irq()`. The interrupt
is then raised late, and two expiries can merge into one interrupt. The
problem gets worse with:

- host load. Without `-icount`, QEMU's virtual clock follows host time, so
  a descheduled vCPU sees several expiries at once;
- long periods with interrupts masked at IPL 7.

One observation, made by chance: in a run with no `-icount` while the host's
load average was about 40, macbox's tick thread reported
`glitches 1 (last 5483 s)` within the first 4 minutes. The log is in
out/ill5.txt, since deleted, so the line is quoted here. That is the same
2^32-cycle jump, and it happened while the host was overloaded.

**Guest livelock under host load, probably the same bug.** With the host's
load average between 50 and 60 and no `-icount`, three guests stopped
answering the serial console: out/fin-dirty, out/fin-clean and out/ill9.
Sampling `info registers` in the QEMU monitor showed the CPU at IPL 7 in
`__hrtimer_run_queues`, `ktime_get`, `mac_read_clk`, `timerqueue_add` and
`__remove_hrtimer` (addr2line on out/vmlinux).

A bogus "now" 5483 s ahead would do exactly this, but this is a hypothesis:

- `__hrtimer_run_queues` takes basenow once and keeps running timers while
  their expiry is at or before it.
- A periodic hrtimer that re-arms from a fresh, correct `ktime_get()` stays
  behind the bogus basenow. It runs again at once, about 5483 s / period
  times, at IPL 7.

In one run (out/ill8), macbox itself froze after logging
`glitches 1 (last 5483 s)`. Its tick thread sat in `clock_nanosleep`, its
heartbeat stopped, and the Linux shell kept working. Not explained.

None of the runs with `-icount shift=7` (out/ia, out/d24, out/d24c and the
final checks) livelocked. The final checks below use it.

**Real hardware.** A real 6522 sets IFR and asserts the IRQ line in the same
cycle, so an interrupt is lost only if the timer interrupt is held off for
more than a whole period (10 ms). Linux on a Mac rarely masks interrupts for
that long, but ADB or SCSI code with interrupts masked can come close. It is
possible but rare. I would expect it on a heavily loaded LC II rather than
on a Quadra.

**Fixes (not done; the task said not to rebuild the kernel):**

- Kernel: make `mac_read_clk()` monotonic. Keep the last value returned and
  return `max(last, ticks)` with interrupts off; it is already inside
  local_irq_save. Or set the clocksource `max_raw_delta` / mask so that
  backward motion is recognised.
- QEMU: raise the IRQ from the read path when it sets IFR_T1.

## Known gap: Mac "Restart" hangs macbox

Special -> Restart in the Finder hangs macbox. Display Preferences is written
first, so the setting survives. After "macbox: Mac reset #2":

- there are no A-traps;
- privileged instructions run at about 1330/s and virtual interrupts at
  about 440/s;
- Ticks reads 0xffffffff;
- EmulatedSR is 0x2500 and InterruptFlags is 3.

The recent-trap ring loops through 0200280e, 0200282a and 020026a0. Those
are `move #..,sr` in the ROM's exception/system-error code. The likely cause
is that a virtual interrupt or exception arrives after the reset, before the
ROM has set up the vectors again. Not fixed. Shut Down was not tested;
killing macbox from Linux still works.

## Final check

Final build (commit 20b63b0, out/initramfs.cpio.gz built with SKIP_KERNEL=1
against the prebuilt out/vmlinux), QEMU q800, 128 MB, `-icount shift=7`.
The guest was started with the session's qstart.sh, which runs
qemu-system-m68k like qemu-test.py but adds FIFO serial and the extra
arguments. The MDB counts were read from the qcow2 overlay after the run.

| run | disk | S50macbox | screen (about 5 min) | macbox | MDB after (drAtrb, root files, files) |
|---|---|---|---|---|---|
| out/fin-dirty2 | out/dirty.dsk (system753 with drAtrb bit 8 clear) | "removed Shutdown Check", "was not unmounted cleanly; Mac OS will check it" | Finder, no alert (out/fin-dirty2/s1.png) | alive, no signal or exception lines in the log | 0003, 3, 445: MountCheck corrected the counts Linux left (2, 444) |
| out/fin-clean2 | images/system753.dsk | "removed Shutdown Check" | Finder, no alert (out/fin-clean2/s1.png) | alive, as above | 0000, 2, 444: no MountCheck |

The same disks without `-icount` (out/fin-dirty, out/fin-clean) ran into the
guest livelock described in section 4, while the host's load average was
50-60. fin-clean had reached the Finder at 350 s. fin-dirty was still on
"Starting up..." with the kernel spinning in hrtimer code.
