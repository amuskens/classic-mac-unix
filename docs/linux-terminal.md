# Linux Terminal

"Linux Terminal" is a classic Mac application in the Apple menu of the Mac
that runs inside macbox. Each of its windows is an interactive Linux shell
(BusyBox ash) on a pseudo-terminal, with a VT100 emulator good enough for
`ls --color`, `top` and `vi`.

![Linux Terminal running top](terminal-top.png)

## Using it

* **Open**: Apple menu > Linux Terminal. The first time after the Mac
  starts, Linux (not the Mac) asks first, in a box in the middle of the
  screen: "Allow this Mac to open a Linux shell? Return = allow, Esc =
  deny". Return: a window with a `mac@main:~$` prompt (the console user)
  appears, and there is no more question until the Mac quits. Esc: the
  window says Linux could not start a shell, and the Terminal stays off
  until the Mac quits. File > New Window (Command-N) opens another shell; up to 8 at a
  time.
* **Keys**: Return, Tab, Esc, Delete (sends DEL, 0x7F; Terminal > "Delete
  Key Sends Control-H" switches to ^H), arrows (normal or application
  cursor mode), Home/End/Page Up/Page Down/forward delete/Help (as
  Insert), F1-F12, and the Control key (Control-C, Control-D, Control-Z,
  Control-L...). Option characters are sent as UTF-8.
* **Interrupt**: Control-C or Command-period (Terminal > Send Interrupt).
  Terminal > Send End of File sends Control-D.
* **Copy and paste**: drag over the text to select it, Edit > Copy
  (Command-C). Edit > Select All selects the whole screen. Edit > Paste
  (Command-V) types the clipboard into the shell (Mac Roman converted to
  UTF-8, CR line endings).
* **Size**: drag the grow box, or click the zoom box for the largest grid
  that fits the screen (click it again for 80 x 24). The shell learns the
  new size at once (TIOCSWINSZ, SIGWINCH: `stty size`, `top` and `vi`
  follow it). Terminal > Standard Size goes back to 80 x 24.
* **End**: `exit` (or Control-D) shows "[Process completed. Press Return
  for a new shell.]". Close Window (Command-W) hangs up the shell and every
  process started from it (background jobs too; `nohup` still protects a
  job). Quit (Command-Q, or Special > Shut Down) closes every shell.
* On a real Mac, or in an emulator without macbox, the application shows
  an alert ("Linux Terminal only works on apple-linux…") and quits.

**Security:** the shells run as the Mac's user (docs/accounts.md), never
root, with `HOME` = the Mac's share (`~/Mac`). In a sandboxed Mac (the
default, docs/sandbox.md) they are started by a helper process
(`macbox-pty`), not by macbox, and are confined: the box's own process,
`/tmp` and pseudo-terminal namespaces, writes only in the share and the
private `/tmp` (no links, FIFOs or sockets in the share), a private `/run`
with only this Mac's Remote Toolbox in it, a system-call denylist, memory
and process limits.

**Plainly: while the Linux Terminal is on, every Mac program can use it.**
Any Mac program can open the `.LinuxPTY` driver and type into a shell
itself, without anybody choosing Linux Terminal. A Mac running a hostile
program therefore can do whatever a Terminal shell can: run Linux
programs as you, read `/etc` and `/proc`, write your `~/Mac` folder, and
use the network as you. That is why Linux asks before the first shell of
each session, and why the extra Macs started with `macbox-run` have no
Linux Terminal unless their instance file turns it on. If the question
appears when you did not open Linux Terminal, press Esc. `nolinuxterminal
true` in `/etc/macbox/prefs` turns the Terminal off for the console Mac.
In the native desktop's window mode macbox cannot draw the question, so
the Terminal is off there unless the prefs say `linuxterminalconfirm
false`.

## Installing it

The app is built with Retro68 into `out/terminal/LinuxTerminal.bin`
(`tools/terminal/build.sh`) and copied into
`System Folder:Apple Menu Items` by `scripts/install-mac-apps.sh`. The
script never writes `images/system753.dsk`:

```
scripts/run-desktop.sh --apps          # install into the desktop overlay, then boot
scripts/install-mac-apps.sh            # the same without booting (stop QEMU first)
scripts/install-mac-apps.sh --copy out/my.dsk   # a fresh copy of the base image + app
scripts/install-mac-apps.sh my-own.dsk          # any raw HFS disk image you own, in place
```

The overlay mode keeps everything already changed in
`out/desktop-overlay.qcow2`: it flattens the overlay to a temporary raw image
(hfsutils cannot open qcow2), installs there, and writes only the 64 KB
clusters that changed back into the overlay with `qemu-io` (about 6
clusters, 0.4 MB). QEMU must not be running (the overlay is locked).
Needs hfsutils (`brew install hfsutils`), qemu-img, qemu-io and python3.

The Linux side needs nothing extra: the driver is part of `/usr/bin/macbox`
and `/init` mounts devpts on `/dev/pts`.

On a real 68k Mac with apple-linux the same MacBinary file can be copied to
the Mac with any tool that keeps resource forks.

## Design

```
 Mac app (Retro68)          macbox (Linux process)             Linux
 ----------------           ----------------------             -----
 PBControl/PBStatus  --->   .LinuxPTY DRVR stub (system heap)
   on ".LinuxPTY"            EMUL_OP 0x71E0-0x71E4  (SIGILL)
                             -> PtyEmulOp() pty_macbox.cpp
                                posix_openpt, posix_spawn  --->  /bin/sh (-sh, login)
                                read/write master (O_NONBLOCK)    on /dev/pts/N
                                TIOCSWINSZ, TIOCSIG
                                reaper thread: waitpid(pid)
```

### macbox side: the .LinuxPTY driver (`macbox/basilisk/pty_macbox.cpp`)

* A private channel: not the network and not the Mac serial ports, which
  stay free for real serial hardware.
* A Mac device driver built like Basilisk II's own (.Sony, .Disk in
  `rom_patches.cpp`): a small 68k DRVR whose Open/Prime/Control/Status/Close
  entries are EMUL_OP opcodes, with Basilisk's IOReturn tail (jIODone).
  The opcodes are 0x71E0-0x71E4, outside Basilisk's `emul_op.h` enum, so no
  shared Basilisk file changes; `macbox_emulop()` in `main_macbox.cpp`
  hands them to `PtyEmulOp()` (a 10-line hook). The same hook calls
  `PtyInstallDriver()` right after Basilisk's `InstallDrivers()`
  (EMUL_OP_INSTALL_DRIVERS): the stub is copied into the system heap
  (NewPtrSysClear) and installed with DrvrInstallRsrvMem in the highest free
  unit-table entry at or above 48 (unit 63, refNum -64, on System 7.5.3).
* The interface is Control/Status calls with a session number, not
  Prime reads and writes, so one driver serves several windows (Prime
  returns paramErr). The csParam layout is documented at the top of
  `pty_macbox.cpp`: OpenSession (rows, cols, owner), Write, SetSize,
  Signal, CloseSession, CloseOwner; Read, Info, Version ('LPT1').
* Nothing blocks the Mac: the pty master is non-blocking (a full pty input
  buffer makes Write return a short count and the app keeps the rest), and
  the Mac polls with Status. The child is started with `posix_spawn`
  (vfork-style: no copy of the Mac's address space) with
  `POSIX_SPAWN_SETSID`, the slave opened as fd 0 (so it becomes the
  controlling terminal), fds 1/2 duplicated, every other macbox fd closed
  (`addclosefrom_np`), all signals unblocked and set to default. The
  environment is clean: `TERM=vt100`, `HOME` (the Mac's share), `PATH`, `SHELL`,
  `USER`, `LOGNAME`, `PS1`; the window size goes in through TIOCSWINSZ
  before the shell starts.
* Reaping: one detached helper thread per shell, all signals blocked (like
  macbox's other helper threads: SIGUSR1 is the Mac's virtual interrupt),
  blocks in `waitpid()` for that pid only. No SIGCHLD handler, no effect on
  any other child of macbox.
* Closing a session closes the master (the kernel hangs up the terminal:
  SIGHUP to the shell and the foreground job), then sends SIGHUP and
  SIGCONT to every process in the shell's session (found through
  `getsid()` over /proc; BusyBox ash does not forward SIGHUP to background
  jobs). If the shell is still alive 3 s later its process group gets
  SIGKILL.
* Sessions have an owner (the app's creator code, 'LTRM'). The app closes
  all of its sessions on Quit and, at launch, any left over from an
  earlier copy that crashed. When macbox exits, the kernel closes every
  master and the shells get SIGHUP.
* Driver calls run on the calling Mac application's stack (as all EMUL_OPs
  do), so the app reserves 48 KB of stack.

### Mac side: the application (`tools/terminal/`)

| file | what |
|---|---|
| `vt.c`, `vt.h` | the VT100/ANSI emulator, plain C (no Toolbox), unit-tested on the host |
| `main.c` | windows, drawing, keyboard, mouse selection, menus, event loop |
| `pty.c`, `pty.h` | the .LinuxPTY calls |
| `terminal.r` | SIZE, MENU, ALRT/DITL, vers, BNDL/FREF/ICN#/ics#/ICON (from `make-icon.py`) |
| `test_vt.c` | host unit test (94 checks), run by `build.sh` |
| `qemu-test.py` | the end-to-end QEMU test below |

* **Emulation** (`vt.c`): CUP/HVP, CUU/CUD/CUF/CUB, CNL/CPL, CHA/HPA/VPA,
  ED/EL/ECH, ICH/DCH/IL/DL, SU/SD, IND/RI/NEL, DECSTBM scrolling regions,
  DECOM, DECAWM with the VT100 "pending wrap" rule, IRM, LNM, DECCKM,
  DECTCEM, DECSC/DECRC and CSI s/u, alternate screen (47/1047/1049), tabs
  (HT, HTS, TBC, CBT), REP, SGR (bold, underline, blink, reverse, 8 and 16
  colours; 256-colour and RGB mapped to the nearest of 16), DA, DSR 5/6
  (BusyBox vi asks for the screen size with CPR), DECALN, DEC special
  graphics (line drawing as `+ - |`), SO/SI, OSC/DCS swallowed. UTF-8 is
  decoded and mapped to Mac Roman (box drawing to ASCII, the rest to `?`).
* **Drawing**: Monaco 9 in a character grid (6 x 11 pixels). Each changed
  row is drawn in runs of equal attributes (EraseRect + DrawText); bold is
  a one-pixel overstrike (real bold would widen Monaco). The emulator
  records whole-region scrolls, so the app moves the pixels with
  ScrollRect and draws only the exposed rows; if a covered part of the
  window comes back, ScrollRect's update region is invalidated. The cursor
  is an inverted cell (a frame when the window is inactive). Colours use
  Color QuickDraw (RGBForeColor/RGBBackColor, a slightly dark ANSI palette so
  yellow stays readable on white) and fall back to the eight classic
  QuickDraw colours on a black-and-white Mac. system753.dsk starts in 256
  grays, so colours show as grays until Monitors is set to Colors.
* **MultiFinder**: WaitNextEvent with a sleep of 1 tick while output is
  flowing (30 ticks after the last activity), 4 ticks for 5 s after that,
  then 10 ticks (30 in the background). Each wake-up costs one Status call
  per window. The app keeps running and updating in the background
  (canBackground). It answers the Quit Apple event, so Shut Down does not
  stall (the retro-writer apps' lesson).
* Patterns taken from the owner's retro-writer classic apps
  (`set-clock/src/main.c`, `main.r`, `icon.r`, `mac-shared/mac_toolbox.h`):
  real key fields in MENU resources (not "/Q" text), the Quit Apple-event
  handler and SIZE flags, the signature resource that makes the BNDL
  count, Toolbox_EnsureStack.

## Tests and results

**Unit test** (host): `tools/terminal/build.sh` builds and runs
`test_vt.c`: 94 checks covering cursor movement, erase, insert/delete,
scrolling regions, origin mode, SGR, modes, the alternate screen,
DA/DSR/CPR (including BusyBox vi's size query), DEC graphics, UTF-8 and
resizing. It also replays 20,000 random mixes of text and control
sequences through a simulated screen that applies only the reported damage
(ScrollRect + dirty rows), and checks that it always matches the buffer.

**End-to-end** in QEMU (`python3 tools/terminal/qemu-test.py`, see its
docstring): boots to the Finder, opens the Apple menu and selects Linux
Terminal (closed loop on screenshots: the pointer is moved until the
highlighted item is the right one), types commands on the Mac keyboard and
checks their results from the Linux serial console. 

Last run (2026-12-17, QEMU 11.1.2 q800, 128 MB,
host load average about 17 from other QEMU jobs; this branch's macbox and
initramfs, kernel from the clock-fix branch, see Known gaps):

```
PASS: Linux boots - 6 s
PASS: Finder desktop - 28 s after power on
PASS: .LinuxPTY installed at boot - macbox: .LinuxPTY driver installed, unit 63 (refNum -64)
PASS: Apple menu opens
PASS: Linux Terminal highlighted in the Apple menu - bar at y=182.5
PASS: Linux Terminal opens a shell - macbox: .LinuxPTY: session 0: shell pid 78 on /dev/pts/0 (80x24)
PASS: typed commands run in the shell - Linux aux68 6.18.68 ... m68k GNU/Linux | vt100 | 24 80 |
PASS: vi edits and saves a file - Hello from the Mac
PASS: top runs and quits with q
PASS: Control-C and Command-period interrupt - status 130 | nosleep |
PASS: idle CPU with the terminal open - macbox 87 ticks in 30 s = 2.9% of the CPU (Finder alone before launch: 89 ticks = 3.0%)
PASS: Command-W hangs up the shell and its background job - before: sleep pid ['103'], macbox children ['1']; after: ['nosleep', '0']
PASS: no zombie processes - ['0'] zombies
PASS: Command-N opens a second shell; Command-Q quits and none is left - sessions opened 2, macbox children after quit 0, 2 s
PASS: Finder in front again
15/15 passed
```

A repeat run on the committed tree (macbox rebuilt) also passed 15/15;
idle CPU there was 2.3 % with the terminal open against 6.1 % for the
Finder alone before launch.

Idle CPU is measured from macbox's utime+stime in /proc over 30 s. With
the terminal open and idle it is within the noise of the Finder alone
(2.9 % vs 3.0 %, and 2.3 % vs 6.1 %; 4.4 % and 7.4 % in two earlier runs
on a busier host, no baseline taken then). Earlier runs also found two bugs that are fixed:
the Quit item disabled by wrong MENU enable masks (Rez's MENU template
takes a 31-bit item mask, bit i-1 = item i, plus a separate menu flag),
and the test's own menu-highlight detector.

**Interactive run** (out/i2, QEMU q800, 128 MB, 2026-12-17), screenshots
in this repository's `docs/` (`terminal-resized.png` is from this run; it
predates the fix for the Finder-menu-bar font, hence the thin menu bar
titles; the other three are from the automated run):

| check | result |
|---|---|
| Apple menu shows "Linux Terminal" with its icon | yes (`docs/terminal-apple-menu.png`) |
| shell prompt in the window | `root:~#` after launch |
| `uname -a`, `echo $TERM`, `ls /` with colours, `cat /proc/cpuinfo`, `seq` scrolling | correct (`docs/terminal-commands.png`) |
| `stty size` | `24 80`; after dragging the grow box `36 105`, and `ls -C` used the new width (`docs/terminal-resized.png`) |
| `top` | full screen with the reverse-video header, refreshes, `q` quits (`docs/terminal-top.png`) |
| `vi` | insert, Esc, `k`, `x`, `:wq` saved the file |
| shell history | Up arrow recalled the last line, Left Left, insert: correct |
| Control-C / Command-period | interrupted `sleep` (status 130) |
| Select All, Copy, then Paste into `cat > file` | 35 lines, identical text |
| `exit` | "[Process completed…]", the shell was reaped (no zombie); Return started a new one at 105 x 36 |
| Command-W | shell (pid 127) reaped; a background `sleep 1000 &` survived in that run, so close now hangs up the whole session (verified by the automated test above) |
| Command-Q | app quit, Finder in front, no shells left |
| idle CPU, terminal open and frontmost | macbox 17 ticks in 20 s = **0.85 %** of the emulated CPU (`top` inside the terminal showed macbox at 0.2 %) |
| idle CPU, Finder only (after Quit) | 46 ticks in 20 s = 2.3 % (same order: the terminal adds nothing measurable when idle) |
| `ps` while open | `-sh` is a child of macbox (`ppid` = macbox), on `/dev/pts/0` |

## Known gaps

* ~~Root shell~~: the shells run as the Mac's user (docs/accounts.md),
  sandboxed (docs/sandbox.md 2.6).
* The question before the first shell is drawn on the frame buffer by
  Linux; a hostile Mac program can draw a look-alike before it and ask you
  to press Return. The question says it comes from Linux; when in doubt,
  press Esc (docs/sandbox.md 2.6, 6). `doas` does not work in the Terminal, on
  purpose: administration is on the console. With the sandbox on, `-sh` is a child of
  `macbox-pty`, not of macbox.
* No scrollback: what scrolls off the top is gone (the right-hand gutter
  is where a scroll bar would go). No mouse reporting, no double-click
  word selection, no Find.
* VT100 only: `TERM=vt100`. There is no terminfo in the root filesystem;
  BusyBox programs do not need one. Wide (CJK) characters and combining
  characters are not supported; characters outside Mac Roman show as `?`.
* Only Monaco 9.
* The Finder does not show the app's own icon until the desktop is
  rebuilt (hfsutils cannot set the bundle bit); the Apple menu shows it.
* Polling: output can take up to 10 ticks (1/6 s) to appear after a long
  idle period (keystrokes wake the loop at once, and the poll is fast while
  output flows). An interrupt-driven completion (a reader thread plus
  SetInterruptFlag/TriggerInterrupt) would remove that, but needs a hook in
  Basilisk's EMUL_OP_IRQ (shared file).
* The delayed SIGKILL only targets the shell's own process group; a job
  that ignores SIGHUP keeps running after the window closes (as with
  `nohup`).
* Testing note: under heavy host load the guest kernel's VIA clocksource
  can step backwards (`mac_read_clk`), which parks macbox's 60 Hz tick
  thread (seen in out/i1 and in one automated run); in another run the
  guest kernel spun in `__hrtimer_run_queues`/`mac_read_clk` with the Mac
  frozen mid-typing (probably the same bug). That is a pre-existing
  kernel/macbox timing bug, not part of this feature. It is fixed on
  branch `worktree-wf_1288fd86-654-1` (commit 823df0c: kernel patch 0002
  keeps the clocksource monotonic, plus a more robust tick thread), not yet
  on main. The automated results above used that branch's kernel
  (`qemu-test.py --kernel`) with this branch's macbox and initramfs.
* Resize, zoom, copy and paste were verified by hand (Interactive run),
  not by the automated test.
