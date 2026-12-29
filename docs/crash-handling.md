# Crash handling: getting a fresh Mac back

Goal: a crashing Mac never takes the machine down, and the user can always
get a fresh Mac back. This page covers what happens when the Mac (macbox)
restarts, shuts down, crashes or hangs, and how each case was tested.

| what happens | who acts | result |
|---|---|---|
| an application crashes (illegal instruction, bus error) | Mac OS | "The application ... has unexpectedly quit"; the Mac goes on |
| Mac OS itself crashes (system error box) | the user clicks Restart | macbox exits 0 (or 81 if Mac OS's restart code hangs); the supervisor starts a fresh Mac |
| Special > Restart | Mac OS | macbox exits 0; fresh Mac |
| Special > Shut Down | Mac OS | macbox exits 80; Linux powers off |
| macbox dies (signal, SIGKILL or OOM kill included, its own error exit, a Basilisk fatal error) | supervisor | console back in text mode, crash report, fresh Mac after a back-off delay; after 5 crashes in 10 minutes it waits for the restart keys or `macbox-restart` |
| the Mac hangs | macbox's input thread | after 60 s without progress a "not responding" box offers a restart |
| anything stuck | the user holds Control-Option-Command-Escape | fresh Mac (exit 81); with no Mac running (back-off, given up) the supervisor's `macbox-console waitkey` sees the same keys |
| anything stuck, from Linux | `macbox-restart` (root) | fresh Mac |

## Exit statuses

macbox's exit status says what happened (`macbox/basilisk/macbox_exit.h`).
`rootfs/usr/sbin/macbox-supervise` acts on it.

| status | meaning | supervisor |
|---|---|---|
| 0 | the Mac restarted (Special > Restart, a system error's Restart button, any reset after the boot) | starts it again at once |
| 1 | could not start (prefs, ROM, memory, devices) | crash |
| 3 | SIGSEGV/SIGBUS that macbox could not hand to Mac OS (report in the log) | crash |
| 4 | SIGABRT | crash |
| 5 | `MACBOX_BREAK` breakpoint (debugging) | crash |
| 6 | SIGTRAP that is not the Mac's | crash |
| 7 | a Mac exception macbox could not hand to Mac OS (bad vector or stack, or the handler keeps returning to the same instruction) | crash |
| 8 | Basilisk's own fatal errors: everything that calls `QuitEmulator()` (bogus EMUL_OP, illegal SCSIDispatch selector, ExtFS or audio data block setup failure; "FATAL: ..." in the log) | crash |
| 9 | the sandbox refused to start the Mac (a layer the kernel cannot apply, an unsafe disk or folder, the instance already running; docs/sandbox.md) | shows the `REFUSING` line and waits for the restart keys or `macbox-restart`; no automatic restarts |
| 80 | the Mac was shut down (the PowerOff trap) | `poweroff` |
| 81 | restart forced by the user (restart keys, "not responding" box, a system error box whose Restart hung) | crash report, starts it again at once |
| 82 | app Macs only: the startup application ended soon after a Mac OS system error (30 s of the Mac's running time; 150 s while it is still starting) (System 7 ends the application with ExitToShell; "Crash messages" below) | crash (macbox-app: "APP unexpectedly quit: system error N (name)") |
| 128+n | killed by signal n | crash (`macbox-restart`: forced restart) |

Before round 3, Shut Down and an unhandled SIGILL also exited 0, so a
supervisor could not tell them from a restart. `QuitEmulator()` now means
status 8; the Mac's restart (EMUL_OP RESET after the boot) calls
`MacboxQuit(MACBOX_EXIT_RESTART)` itself. As a second line of defence the
supervisor counts an exit 0 less than `MACBOX_MIN_RUN` (10) seconds after
the start as a crash ("the Mac restarted only N s after it started"), so a
Mac that "restarts" at once for ever is not run in a tight loop.

The status is not proof of what happened: Mac code runs natively in macbox
and may call `exit` with any status (docs/sandbox.md). 80 then powers
Linux off, as Special > Shut Down would; 9 stops the automatic restarts.
The supervisor sends macbox's output through `macbox-logcap` (at most
4 MB, docs/sandbox.md), over a FIFO so that its `$!` is macbox itself.

## Crash messages

When a Mac ends abnormally, Linux says why in words, with the exception's
name: an alert on the desktop for an application's Mac, a line in the
crash report and on the screen for the console Mac.

    "Speedometer" has unexpectedly quit.
    Cause: system error 16 (floating point error) at 00826204.
                                            [Show Log]  [ OK ]

- **macbox** prints one machine-readable line before each abnormal exit:
  `macbox: crash: kind=signal sig=SEGV pc=0001a2b4 addr=00000000 in=mac`
  (SIGSEGV/SIGBUS, with `sent=1` for a `kill` from another process; also
  ABRT, TRAP, and FPE when no Mac vector takes it),
  `kind=exception vector=4 opcode=4afc pc=...` (a Mac exception macbox
  could not hand to Mac OS), `kind=syserr id=16 pc=... app=...` and
  `kind=fatal` (`QuitEmulator()`).
- **The Mac's system errors**: Mac OS reports a crash with `SysError`, and
  System 7 then ends the application (ExitToShell) instead of drawing the
  bomb box when it can. In an app Mac the startup application is the
  shell, so that looked exactly like a quit (exit 80, no message: the
  Speedometer report). `macbox/basilisk/syserr_macbox.cpp` patches
  `_SysError` with a trampoline in the system heap (as `sf_macbox.cpp`
  patches `_Pack3`) at the first idle point; a snapshot keeps it. Its
  EMUL_OP notes the ID and the caller, prints the `kind=syserr` line for
  IDs that mean a crash (not 20000-29999, the shutdown, restart and Force
  Quit screens; not 30, 31, 40 or 42; not the negative boot messages), and
  returns to the original. When the startup application ends within 30 s
  of the Mac's running time of one (150 s for an application that never
  reached its event loop: macbox sees that one as gone only after 120 s),
  macbox prints that error's crash line again and exits 82 instead of 80.
  The window is counted in the Mac's seconds, so a Mac suspended in the
  background does not age it, and it is short so that an error the
  application survived (a desk accessory's, a bomb box's Resume) does not
  turn a later ordinary quit into a crash.
- **`/usr/sbin/macbox-crash-cause STATUS [LOG [PID]]`** (shell; tested on
  the host by `macbox/test_crash_cause.sh`, run by
  `make -C macbox/basilisk host-test`) turns the exit status and the last
  crash line of the kind that status implies into one line: Linux signals
  (SIGSEGV "segmentation fault", SIGBUS "bus error", SIGILL, SIGFPE,
  SIGABRT, SIGKILL, SIGSYS "stopped by the sandbox: a refused system call"),
  macbox's statuses (1, 3-9, 81, 82), the 68k exception vectors (2 bus
  error ... 11 line 1111, 14 format error, 48-55 FPU, 56-58 MMU, TRAP #n)
  and the Mac OS system error IDs (1 bus error ... 16 floating point
  error, 25 out of memory, 26 bad program launch, 28 stack ran into heap,
  ...). A SIGKILL is "out of memory" only when the kernel's messages say
  the OOM killer killed that PID. It adds the program counter and the
  fault address when the line has them.
- **Mac code can print anything** and exit with any status
  (docs/sandbox.md): macbox-crash-cause reads only the exact forms above,
  with numbers of the expected lengths, and builds the words from its own
  tables; nothing from the log reaches the message as text. desk-app
  takes the cause only from macbox-app's own lines, never from the Mac's
  lines it passes on for Show Log.
- **Applications' Macs** (Dock, Finder's Applications folder): macbox-app
  prints `APP unexpectedly quit: CAUSE` and the Mac's last `macbox:` lines
  (prefixed `ID: | `); desk-app shows `deskalert` (`desktop/src/alert.c`,
  tested by `make -C desktop test`): a stop sign, the message in bold, the
  cause, Show Log (the lines in a text window) and OK (Return, Enter or
  Escape). It is black and white but for the red stop sign, so it reads
  the same on a 1-bit screen. Force Quit (137 with the Force Quit mark),
  a quit (80), `stopped` (143) and a restart (0) show nothing, as before.
- **The console Mac**: macbox-supervise adds `cause: ...` to the crash
  report and uses the same words on the screen ("The Mac quit
  unexpectedly: segmentation fault (SIGSEGV) in Mac code at ... (status
  3)."). The automatic restarts are unchanged.
- **Not covered**: exceptions that the kernel personality hands straight
  to the Mac's vectors and that Mac OS survives (the Finder's own
  "unexpectedly quit" box says so in the Mac); a system error whose bomb
  box the user answers with Restart (exit 0: a restart, as before).

## The supervisor

`/usr/sbin/macbox-supervise [--prepare CMD] [--log FILE] -- COMMAND...`
runs the Mac and loops. `/usr/sbin/macbox-start` (run as root through
doas by `/etc/profile` at a login on tty1, docs/accounts.md) ends with

    exec macbox-supervise --prepare "/usr/sbin/macbox-prepare-disk $DISK" -- \
        nice -n 5 /usr/bin/macbox --config /etc/macbox/prefs --user "$user"

so the supervisor runs **as root, in the foreground of the console login**,
for as long as that user's Mac desktop runs. macbox drops to the user
itself before the ROM runs; the supervisor stays root because it prepares
the disk, puts the console back into text mode, reads the keyboards while
no Mac runs and powers Linux off. Control-C on tty1 while no Mac runs
(macbox grabs the keyboard while it runs) stops the supervisor and gives
the login shell back; `doas macbox-start` starts it again.

- **Before every start** it runs the `--prepare` command.
  `macbox-prepare-disk` is the Shutdown Check / dirty-volume code that used
  to be inline in S50macbox, later macbox-start (unchanged; docs/known-issues.md). Running it
  before every start matters after a crash: the Mac disk is then dirty and
  has a Shutdown Check file again.
- The log is `/var/log/macbox.log`; the previous run's log is kept as
  `macbox.log.1`.
- **After every exit** it runs `macbox-console text` (`macbox/macbox-console.c`,
  a small static helper): `KDSETMODE KD_TEXT` on the current VT and an
  unblank. macbox does this itself when it quits, but not when it is
  killed (SIGKILL, the OOM killer, SIGTERM). Without it the screen kept the
  frozen Mac picture and none of the messages below were seen (reproduced:
  out/t/k0/shot-130s.png, a give-up after SIGKILLs showing only the Mac's
  "Starting up..." screen).
- **Crash reports** go to `/var/log/macbox/crash-DATE-TIME.txt` (the newest
  20 are kept): the exit status or signal, how long the Mac ran, Linux
  uptime and free memory, the command, the last 80 lines of the log
  (macbox's own SIGSEGV report with registers and recent traps, or the
  SIGUSR2 sample taken before a forced restart) and the last 20 kernel
  messages (OOM kills show there). One line per event goes to
  `/var/log/macbox/supervise.log`.
- **Back-off**: after a crash it waits 2 s, then 4, 8, 16, ... up to 60 s
  before starting again; a Mac that ran for the whole window before
  crashing starts the back-off afresh. Restarts (0, unless under
  `MACBOX_MIN_RUN` seconds) and forced restarts (81) are immediate and
  not counted. During the delay
  `macbox-console waitkey` watches the keyboards (no grab, so the keys
  also reach the console): the restart keys, or `macbox-restart`
  (SIGUSR1 to the supervisor), start the Mac at once.
- **Giving up**: after `MACBOX_MAX_CRASHES` (5) crashes within
  `MACBOX_CRASH_WINDOW` (600) seconds it stops starting Macs and clears the
  screen with:

      The Mac crashed 5 times in 10 minutes, so it was not started again.
      Last crash: it was ended by signal KILL after 3 s.
      Crash reports: /var/log/macbox/ (newest: crash-20261217-053026.txt).

      To start it again: hold Control-Option-Command-Escape,
      or run macbox-restart (as root), or restart the computer.

  The supervisor stays (it waits in `macbox-console waitkey`); the restart
  keys or `macbox-restart` start a fresh Mac with the crash count cleared.
  Between crashes the screen shows "The Mac quit unexpectedly: ... A fresh
  Mac starts in N seconds (hold Control-Option-Command-Escape to start it
  now)." for the length of the delay.
- **Shut Down** (status 80): `poweroff` (`MACBOX_ON_SHUTDOWN=halt` halts
  instead, `exit` only returns to the login shell). In a window of the
  native desktop (`MACBOX_DESKTOP`, docs/desktop.md) macbox-start sets
  `MACBOX_ON_SHUTDOWN=exit` and `MACBOX_SUPERVISE_CONSOLE=0`: Shut Down
  closes only the Mac's window, the supervisor never touches the console
  mode or text (desk owns the screen), and after giving up it exits
  instead of waiting for keys. On QEMU q800 this ends in
  `reboot: Power down` and QEMU exits.
- **Linux shutting down**: `/etc/init.d/shutdown` sends SIGTERM to the
  supervisor first (`/run/macbox/supervisor.pid`); the supervisor passes it
  to macbox, waits for it and does not start a new Mac (also when the TERM
  arrives while `--prepare` runs). The rest of the shutdown script is
  unchanged.
- **One supervisor**: a second `macbox-supervise` exits at once while the
  one in `/run/macbox/supervisor.pid` is alive (two Macs on one HFS disk
  would corrupt it). SIGHUP is ignored, and `macbox-restart` starts a
  missing supervisor with `setsid`, so it survives an ssh hang-up.
- `/var/log/macbox/supervise.log` is cut to its last 200 lines at start.
- `MACBOX_SUPERVISE=0` in its environment: start once, no restarts (the old
  behaviour).
- Files: `/run/macbox/supervisor.pid`, `/run/macbox/macbox.pid`,
  `/run/macbox/restart-requested` (set by macbox-restart).

`/usr/sbin/macbox-restart` (root) is the Linux-side way out: with a Mac
running under the supervisor it marks the restart as requested, sends
SIGTERM and after 5 s SIGKILL; the supervisor counts that as a forced
restart (81). With the supervisor waiting (back-off, or given up) it sends
it SIGUSR1: start now (a USR1 that arrives while the supervisor is still
writing the crash report is not lost: `wake` is cleared only when a Mac
starts). With no supervisor at all it runs `setsid macbox-start USER` for
the owner of `/dev/tty1` (the console login), detached from its own
session.

The supervisor is a plain `sh` script (BusyBox ash). It costs nothing while
the Mac runs (it sits in `wait`).

## Restart keys

Hold **Control-Option-Command-Escape** for 1.5 seconds. **Control-Command-
Power** (the Mac's own "restart now" combination, on keyboards with a Power
key) does the same. macbox's input thread asks the Mac thread for a SIGUSR2
sample (into the log, so the crash report shows where the Mac was), then
exits with status 81, and the supervisor starts a fresh Mac at once.

- **Why in macbox, not a separate daemon**: macbox grabs the keyboard and
  mouse (`EVIOCGRAB`) so the Linux console does not see the Mac's typing.
  While it holds the grab no other program, the kernel's SysRq handler
  included, gets the keys. The input thread is a separate thread from the
  Mac, so it keeps reading keys however the Mac is stuck (a loop with
  interrupts off, a loop with interrupts on, a deadlock in Mac OS).
  Not covered: macbox itself stopped (SIGSTOP) or its input thread dead;
  then use `macbox-restart` from a serial console or ssh.
- **With no Mac running** (the back-off delay after a crash, or after the
  supervisor gave up) nobody grabs the keyboard; the supervisor runs
  `macbox-console waitkey`, which reads the same evdev keys without a grab
  and ends the wait when they are held for 1.5 s (tested: k1).
- **No accidents**: three modifiers plus Escape, held for 1.5 s. While
  Control, Option and Command are down, Escape does not reach the Mac
  (Command-Option-Escape would open Force Quit); neither does Power with
  Control-Command (the Mac would restart itself without saving, which is
  what the user asked for anyway, but then twice). A short press does
  nothing.
- **Keyboard maps**: evdev key codes from Linux's ADB driver: Control =
  `KEY_LEFTCTRL`/`KEY_RIGHTCTRL`, Option = `KEY_LEFTALT`/`KEY_RIGHTALT`,
  Command = `KEY_LEFTMETA`/`KEY_RIGHTMETA`, Escape = `KEY_ESC`, Power =
  `KEY_POWER` (adbhid maps ADB 0x7f to it; `keymap_adb.h` maps it back).
  These are the codes the Mac's ADB keyboards produce whatever the
  language layout, since the layout is applied by Mac OS (KCHR), not by
  Linux. A PC keyboard on a USB/ADB adapter: Control, Alt (= Option) and the
  Windows key (= Command). In QEMU: `sendkey ctrl-alt-meta_l-esc 2500`.

## Hang watchdog

macbox's input thread (which wakes every 100 ms anyway) watches the Mac's
A-line trap count (`stat_atrap` plus the kernel personality's `n_aline`).
The Mac calls its OS and Toolbox all the time, even an idle Finder
(WaitNextEvent, SystemTask), while interrupt handlers rarely do. When the
count has not moved for `MACBOX_HANG_SECS` seconds (default 60; 0 turns
the watchdog off), macbox logs it, takes a SIGUSR2 sample, and draws a box
straight into the Mac's frame buffer (any depth; the 8x16 glyphs are
Linux's `font_8x16`, `macbox/basilisk/font8x16.h`):

    The Mac is not responding.

    It has not called Mac OS for a while:
    it is probably stuck. You can restart it (what
    is not saved in its applications is lost) or
    wait a little longer.

      Return  restart the Mac
      Esc     keep waiting

Return exits with 81 (fresh Mac); Esc removes the box and waits another
period. If the Mac starts calling Mac OS again the box goes away by itself
(the pixels under it are put back; if the Mac drew there meanwhile, that
part is stale until it redraws). The restart keys work while the box is up.

- **Why A-line traps**: the first version used the receive gate's
  "progress" counter (traps at interrupt level 0), but the Mac's interrupt
  exit runs a little code at level 0 once per tick (deferred tasks), so a
  loop with interrupts on never looked hung (measured: 60 counts/s,
  out/t/app1). A-line traps: 0/s in both kinds of hang, thousands per second
  in an idle Finder.
- **A system error box** waits for a click without any trap. Low memory
  `$BFF` bit 7 is set while the ROM's system error handler runs (it sets
  it at ROM+0x2740 and clears it at ROM+0x27aa); the watchdog does not show
  its box then (the system error box has its own Restart button) and logs
  "system error box up".
- **Off** with `MACBOX_PERSONALITY=nostats` (the kernel does not count its
  A-line traps then).
- **False alarms**: an application computing for over a minute without
  calling Mac OS would trigger it; the box then only offers a choice.
  A hung main line whose interrupt handlers make A-line traps (network
  traffic arriving, for example) would not be noticed; the restart keys
  still work.
- **Not done**: a supervisor-side heartbeat (macbox stopped or its input
  thread dead). The supervisor cannot draw on the Mac's screen while macbox
  holds it, and a stopped macbox is more often a debugger than a hang; use
  `macbox-restart`.

## Mac exceptions: what Mac OS gets

### The system error box's Restart button

docs/known-issues.md listed "after a Mac exception during boot the system
error box appears, but clicking Restart leaves the Mac idle at IPL 0". That
has two cases:

1. **Restart works.** With the round-2 code (any reset after the first
   exits 0) the Restart procedure reaches the ROM's reset entry (ROM+0x8c,
   Basilisk's `EMUL_OP_RESET`): `macbox: Mac reset #2`, `macbox: Mac
   restart requested; exiting`, exit 0. Seen 2 times out of 2 on the
   round-2 build before any change (out/t/bomb0: injections at 14 s, on the
   "Starting up..." screen, and at 6 s, on the plain desktop pattern as in
   the round-2 run).
2. **Restart hangs.** On the final build, an injection 12 s after macbox
   started ("Starting up...", out/t/f2/boot-bomb.png) gave the same box. A
   click on Restart left the button highlighted and nothing else happened
   (out/t/f2/after-click.png). This is the round-2 symptom: their
   screenshot shows the highlighted button too. The QEMU monitor's
   `info registers` showed where the Mac was. In user mode, the guest PC is
   the Mac's PC, because macbox runs Mac code natively. The Mac sat in a
   4-byte loop in the system heap:

   ```
   $95764: tst.l 8(a0)
           bne.s $95764
   ```

   `MBState` ($172) was $80, so the Mac had seen the button come up, and
   Ticks kept counting. The stack held:
   - ROM+0x27a6, the return address of the ROM handler's `jsr (a1)` that
     calls the button's procedure;
   - system-heap code;
   - the OS trap dispatcher (ROM+0x9a0a) with D1 = `$A20C`
     (HGetFileInfo);
   - File Manager code (ROM+0x11404).

   So the Restart procedure that Mac OS installs makes a File Manager call
   before it restarts. That call waits for a File Manager that will never
   be free, apparently because the error hit while a File Manager request
   was in progress. This is Mac OS behaviour and does not depend on how
   the click arrives. Whether it happens depends on where the error hits.

**Fix: macbox finishes the restart.** The input thread follows the box
through `$BFF` bit 7, which is set while the ROM's system error handler
runs: set at ROM+0x2740, cleared at ROM+0x27aa after the button's
procedure returns. The input thread does this:

1. Once the Mac has made no A-line trap for 2 s with the bit set, the box
   is drawn and waits for a click (ROM+0x2a38: `tst.b MBState; bne`). It
   logs "system error box up, waiting for a click".
2. A mouse button press after that on the box's button row means someone
   is using a button. The input thread sees the evdev press itself and
   takes the pointer position from the Mac (low memory `Mouse`, $830) and
   the box from `DSAlertRect` ($3F8): the press counts if it is inside the
   box and no more than 40 pixels above its bottom edge, where Restart (and
   Resume) sit. Each press is logged ("mouse press at (h,v), box
   (l,t)-(r,b): on its buttons" or "not on its buttons, ignored"); a
   counted one logs "system error box: button pressed; restarting in 10 s
   if it stays".
3. If `$BFF` bit 7 is still set 10 s later, the Mac did not restart or
   resume itself. macbox restarts it with exit 81 and a crash report
   ("system error box: still up 10 s after a click").

A Restart that works exits 0 within a second, before the 10 s are up.

The first version counted A-line traps after the box had settled as
"button pressed". That was wrong: moving the mouse over the box makes
traps too. In test f3, the harness's pointer moves set it off before any
click, and the Mac was restarted 10 s later.

Remaining false cases: a press in the button row that misses the buttons,
or pressing a button, dragging off and releasing, also restarts the Mac
10 s later. Presses elsewhere (outside the box, on its text) are ignored.
System 7.5's system error box only offers Restart, or Restart and Resume,
so a restart is still a reasonable answer. If `DSAlertRect` does not hold
a plausible box (smaller than 100 x 80), any press counts, as before.
The logic needs the trap counters, so it is off with
`MACBOX_PERSONALITY=nostats`.

### An illegal instruction with the Finder up

Round 2: `MACBOX_USR2_OPCODE=4afc` and SIGUSR2 with the Finder up made
macbox die with SIGSEGV (exit 3) in ExitToShell. Reproduced (out/t/bomb0):

    macbox: trap a0dd at 000662e0 taken as opcode 4afc
    macbox: opcode 4afc at pc 000662e0 -> Mac exception vector 10 (00021b4a)
    macbox: SIGSEGV at pc 00024dea (Mac code), fault address 0x22152a78
      recent traps: ... 000662a2:7137 0200a29a:7129 0200a2a8:46fc 02009b88:4e73
                        000662e0:a0dd 00021b32:a9c9 01fb40a8:a025 00029dd8:a9f4

**Not our frame** (as far as we can tell). macbox builds the same format $0 frame a 68040 (or
68030) builds for an illegal instruction: SR, the PC of the instruction,
then the format/vector word `$0010`; vector 4 ($10) is right. What is
unrealistic is where the injection lands: the next A-line trap after the
signal, which here was `_PPC` ($A0DD) at $662E0, right after
`EMUL_OP_IDLE_TIME` ($7137 at $662A2). That is Basilisk's SynchIdleTime
patch inside the Process Manager: the Finder was idle in WaitNextEvent and
the Process Manager was running its own idle code. Its exception handler
($21B4A) blames the current process, calls SysError ($A9C9), which
returns for an application error, and then ExitToShell ($A9F4) from inside
the Process Manager's scheduler, where its process data is not consistent;
the handle it follows reads $22152A78. Most likely a real Mac with an
illegal instruction in that place would crash as well; we have not checked
this on hardware.

On the final build the bad read is delivered to Mac OS as a bus error
(next section). The Process Manager's handler does not get any further:
the same read faults again and again. After 100 faults at the same pc,
macbox gives up with exit 3 and a report, and the supervisor starts a
fresh Mac 2 s later (out/t/f2: `crash-20261217-034543.txt`, 20 logged bus
errors at pc $24DEA, then the SIGSEGV report).

**An application's own illegal instruction is handled as on a real Mac.**
`tools/crashtest/` builds Crasher, a small application that executes
ILLEGAL (or reads from an address with nothing behind it, or hangs) when
Linux tells it to (`mbpoke a7c 00 N`). With Crasher in Startup Items and
the Finder up, ILLEGAL gives "The application "unknown" has unexpectedly
quit, because an error of type 3 occurred."; OK, and the Finder goes on
(out/t/app1/a1.png, a2.png). This ran with the kernel fast path on.

### Bus errors go to Mac OS

A SIGSEGV/SIGBUS from the kernel (not `kill -SEGV`) at a pc in Mac RAM or
ROM is what a real Mac sees as a bus error. macbox now delivers it through
vector 8 with the CPU's own access fault frame (68040: format $7, 30 words,
with the fault address in EA and FA and an SSW for a supervisor data read;
68030: format $A, 16 words), so Mac OS shows "unexpectedly quit, error of
type 1" for an application, or a system error box. Before, macbox exited
with status 3 and the whole Mac was gone. It still exits (status 3, with
the full report) when the fault is in the system error code itself ($BFF
bit 7), when the vector or the stack is unusable, or after 100 faults in a
row at the same pc. `MACBOX_BUSERR=0` restores the old behaviour.

On a 68020 or 68030 the kernel saves the CPU's format $A or $B bus fault
frame with the signal. Returning through it would continue the faulting
instruction and run the bad access again, not start at the Mac's handler.
macbox therefore sets the saved format to 0 (`buserr_frame.h`), as Linux
does itself when it enters a signal handler. The 68040's format 7 restarts
at the PC and is left alone. `tools/crashtest/buserr-frame-test.c` checks
this on any m68k Linux without a Mac: it moves the PC in a SIGSEGV/SIGBUS
handler, once with the saved frame untouched ("keep") and once through
`buserr_frame.h` ("fix"). In QEMU's q800 (68040) the kernel saves format 7
and every case lands after one fault. In Snow's SE/30 (68030) it saves
format $B for reads and writes of NuBus super slot $D, and every case lands
after one fault, with or without the change: Snow v1.5.0's RTE restarts a
format $A or $B frame at its PC, so it cannot show the bug. Not yet run on
a real 68030, where "keep" is expected to fault again.

Crasher reading `$D0000000` (NuBus super slot $D, a bus error on a real
Mac without a card there): "The application "unknown" has unexpectedly
quit, because an error of type 1 occurred." (out/t/app1/b1.png), the
Finder goes on.

### Interrupts on a 68030 page-fault frame

The same rule holds for the Mac's interrupt signal, SIG_IRQ, which no
fault raises. Linux delivers it on the way back from whatever exception
returns to user mode, and on a 68030 that is often a page fault: every
first touch of a page of Mac RAM, and every page the kernel reclaimed and
reads in again, is a bus error with a format $A or $B frame. A 68882 that
lets the CPU take an interrupt while it is busy leaves format $9. The
kernel's virq declines frames other than format 0, so the signal reaches
`sigirq_handler`, which pushed the level-1 frame on the Mac stack and moved
the PC to the Mac's handler. RTE from $A/$B ignores the new PC and
continues the interrupted instruction, so the Mac went on 8 bytes lower,
at virtual IPL 1, with the frame on top of its stack. On a real IIcx
(2026-12-29) both Macs then crashed soon after the Linux drivers were
installed. The app Mac's next RTS popped the frame's SR word and PC high
word: "bus error at pc 0028502a, address 20080020" (SR $2008, ROM at
$200000), then the ROM's boot-time bus error handler ran its diagnostics
into the ASC (SIGSEGV at 0x50f14800). The box Mac had $20040050 in D0 (SR
$2004, ROM at $500000) and ended in an RTE to garbage with A7 = 0.

`sigirq_handler` now leaves the interrupt pending on frames $9, $A and $B
(`macbox_frame_redirectable()`, `buserr_frame.h`). The next tick, trap or
IPL drop takes it, as when A7 is off the Mac stack. The first such signal
is logged once ("interrupt on a format $B frame left pending"), and a
crash report counts them (`irq-deferred`). The 68040 never saves these
formats, so the Quadra is unchanged. Snow and QEMU restart every frame at
its PC and cannot show the bug. `tools/crashtest/irq-frame-test.c` checks
the CPU without a Mac: a 1 ms timer signal moves the PC while the program
touches fresh pages, once also on $A/$B ("keep") and once only where
`buserr_frame.h` allows ("fix"). It counts moves that RTE ignored;
"fix" must lose none. The boot word `MACBOX_MAC_CPU=2|3|4` tells the
Mac a different CPUType than the host has (default: the host's), so its
68030 code paths can run under QEMU's 68040 too.

## Other changes in this round

- **QuitEmulator race**: the input thread's tick watchdog could
  `pthread_kill` the tick thread after QuitEmulator had joined it (a
  freed thread id). Both now hold `tick_thread_lock`. Quitting also arms a
  10 s alarm that `_exit`s with the intended status if a helper thread does
  not stop.
- **ether "nostats" notice** now prints after the kernel personality is
  set up (main_macbox.cpp); in EtherInit it ran before, so it never
  appeared.
- **/init**: when `e2fsck -p` exits with 4 or more the root stays
  read-only (it was remounted read-write anyway), `/var/log` becomes a
  tmpfs and a message saying what to do goes to the console and tty0. If
  `reboot -f` after a repair returns, the same happens instead of carrying
  on read-write.
- **nettest run.sh** prints the measured ping count and byte counts on
  PASS (`PASS: report received, 10/10 pings, download 262960 bytes, upload
  262144 bytes`).
- **Samples**: SIGUSR2 is blocked inside the SIGILL and virtual-interrupt
  handlers, so a sample shows the Mac's context instead of the entry of a
  nested handler.

## Debugging aids added

- `MACBOX_USR2_OPCODE=hang7` / `hang0`: the trap after SIGUSR2 goes to an
  endless loop (`bra.s *`) at interrupt level 7 (Ticks stop) or 0
  (interrupts run). For testing the watchdog and the restart keys.
- `MACBOX_SEGV_STOP=1`: after a SIGSEGV report macbox spins instead of
  exiting, so its memory can be inspected (QEMU monitor
  `memsave 0 0x2000000 FILE` while it spins: QEMU reads through the
  current MMU context, which is macbox's).
- `mbpoke ADDR BYTE...` writes Mac memory (counterpart of `mbpeek`).
- `tools/crashtest/` (Crasher, `build.sh`, `make-disk.sh`).

## Tests

QEMU q800, 128 MB, `-g 800x600x8`, no icount (host load 20-40), driven
with the scratchpad harness `qh.py` (serial over a socket, monitor,
screenshots, a pointer finder for clicks). Evidence under `out/t/`
(gitignored) in this worktree.

Session f1: final build, `out/initramfs-final.cpio.gz`, Crasher disk
(`tools/crashtest/make-disk.sh`), kernel fast path on. Session f2: same
build, plain 7.5.3 disk, `MACBOX_USR2_OPCODE=4afc` (SIGILL path). Session
f3: first version of the system-error-box fix (traps as the click signal).
Session f4: final code (`out/initramfs-final3.cpio.gz`), plain 7.5.3 disk,
`MACBOX_USR2_OPCODE=4afc`, injected when Mac Ticks reached N after a fresh
start.

| test | result | evidence |
|---|---|---|
| normal boot | Finder, no alert, Crasher ready 27 s after Linux boot; no unexpected watchdog box in the whole f1 session (about 17 minutes) | f1/boot.png, f1/restarted.png |
| app ILLEGAL with the Finder up (Crasher 1) | "unexpectedly quit ... type 3", OK, Finder goes on | f1/c1-pair.png, app1/a1.png, a2.png |
| app bus error (Crasher 2, read $D0000000) | `bus error at pc 01e77af8, address d0000000 -> vector 08`, "type 1" alert, Finder goes on | f1/c2-buserr.png, app1/b1.png |
| Special > Restart | exit 0, supervisor "the Mac restarted", fresh Mac at the Finder | f1 serial.log |
| restart keys on a healthy Mac (`sendkey ctrl-alt-meta_l-esc 2500`) | exit 81, report crash-20261217-032621.txt, fresh Mac | f1 serial.log |
| short press (300 ms) | logged "restart keys down", no restart (pid unchanged) | f1 serial.log |
| hang at IPL 7 (Crasher 3) | box after 60 s, sample shows Mac pc 01e77ac2, Return -> exit 81, fresh Mac | f1/c3-hang7-box.png |
| hang at IPL 0 (Crasher 4) | box after 60 s; Esc removes it; restart keys -> exit 81 | f1/c4-hang0-box.png, c4-hang0-esc.png, c4-pair.png |
| `kill -SEGV` x5 | delays 2, 4, 8, 16 s, then "5 crashes in 600 s; giving up" and the give-up screen; no macbox running | f1/segv1-5.png, f1/giveup.png |
| `macbox-restart` after giving up | fresh supervisor and Mac, Crasher ready | f1/restarted.png |
| Special > Shut Down | "macbox-supervise: the Mac was shut down", `reboot: Power down`, QEMU exited | f1 serial.log, f1/menu.png, quit5.png |
| boot-time bomb, Restart works (round-2 build) | exit 0, `Mac reset #2`, 2 of 2 | bomb0/b1.png, c1.png |
| boot-time bomb, wait 75 s | log "system error box up for 60 s (no 'not responding' box)", no overlay | f2/boot-bomb-75s.png |
| boot-time bomb, Restart hangs (before the fix) | button stays highlighted, Mac loops at $95764 in a File Manager wait | f2/after-click.png, f2/stuck-restart.png |
| boot-time bomb (Ticks 600), pointer moved onto Restart, no click, 15 s (final code) | box stays, no restart | f4/bomb.png, f4/moved.png |
| then a click on Restart | "system error box: mouse button pressed", `Mac reset #2`, exit 0, fresh Mac at the Finder | f4/clicked.png, f4/fresh.png |
| fallback restart (first version, set off by pointer moves) | "still up 10 s after its button was pressed", exit 81, fresh Mac at the Finder | f3/after-click.png |
| hung Restart with the final code | not reproduced: injections at Ticks 750, 900, 1000 and 1500 landed in the Process Manager case (next row) | f4 |
| illegal instruction injected with the Finder up (also f4 at Ticks 750-1500) | bus error loop at $24DEA goes to Mac OS, after 100 repeats exit 3 with report, fresh Mac 2 s later | f2 crash-20261217-034543.txt (in the guest), f2/finder-usr2.png |
| **Round-3 fixes** (`out/initramfs-fix1/fix2.cpio.gz`, `scripts/qemu-test.py` and `qh.py`, Crasher disk) | | |
| SIGKILL x5 before the fix (k0: final3 build, the reviewer's scenario) | log says "giving up", screen shows only the frozen "Starting up..." Mac picture | k0/shot-130s.png |
| SIGKILL x5 after the fix (k1) | back-off screens readable ("ended by signal KILL ... starts in 16 seconds (hold Control-Option-Command-Escape ...)"), give-up screen readable | k1/shot-75s.png, k1/shot-120s.png |
| restart keys after giving up (k1, `sendkey ctrl-alt-meta_l-esc 2500`, no macbox running) | "starting the Mac again (restart keys or macbox-restart)", fresh Mac at the Finder | k1/shot-200s.png, k1.out |
| `macbox-restart` after giving up (k2) | SIGUSR1: "the supervisor is starting the Mac now", fresh Mac | k2/shot-200s.png, k2.out |
| Basilisk fatal path (k2, `MACBOX_USR2_OPCODE=fatal`: a bogus EMUL_OP through `EmulOp()`'s default case) | "FATAL: EMUL_OP called with bogus opcode 00007139", exit 8, "the emulator hit a fatal error (status 8)", crash report, 2 s back-off | k2.out |
| boot bomb, press outside the box, then on its text (e1) | both logged "not on its buttons, ignored"; box stays, no restart after 15 s | e1/outside-15s.png, e1/text-15s.png |
| boot bomb, press in the button row beside Restart (Mac ignores it) (e1) | "on its buttons", "button pressed; restarting in 10 s if it stays", 10 s later exit 81, crash report, fresh Mac: the fallback end to end with the final code | e1/row-5s.png, e1/row-25s.png |
| boot bomb, click on Restart (e1) | "on its buttons", `Mac reset #2`, exit 0, "the Mac restarted" | e1/restart-20s.png |
| `DSAlertRect` read (k3) | box (176,112)-(624,238), matches the screenshot (the top's high bit, set by the ROM once drawn, is masked) | k3.out |
| tools/nettest/run.sh (fix1 build) | PASS: 10/10 pings, 263924 bytes down, 262144 up | out/t/net1.out |
| /init fsck handling | simulated with stub commands: rc 0/1 rw, rc 2/3 reboot then the read-only path when reboot returns, rc 4/8/12 read-only + tmpfs /var/log + message | out/t/initsim.txt |

Not tested: the 68030 format $A bus-error frame (q800 is a 68040),
Control-Command-Power (QEMU's ADB keyboard has no Power key), real
hardware, a system error box whose Restart really hangs with the final
code (not reproduced again; the fallback was driven end to end by a press
the Mac ignores instead), an OOM kill (SIGKILL stands in for it), the
SCSIDispatch / ExtFS / audio fatal paths (they share `QuitEmulator()` with
the tested bogus EMUL_OP path), the restart keys during the back-off
delay (the same `waitkey` as after giving up).

## Merge notes

- Round 4 integration (docs/integration-round4.md): merged into the
  accounts world as described under "The supervisor" (macbox-start execs
  the supervisor as root; macbox-prepare-disk replaced macbox-start's
  inline Shutdown Check block; S50macbox is gone). The desktop window
  (video_desk.cpp) calls `CrashPoll()` and `CrashKey()` too, so the
  restart keys and the hang watchdog also work for a Mac in a window.
- Snapshots (fbe-2): a forced restart or a crash could restore a snapshot
  instead of booting cold; the supervisor's COMMAND is the place.
- Overlaps: `main_macbox.cpp` (exit statuses, bus errors, sampler,
  QuitEmulator) is also changed by fbe-1, fbe-2 and fbe-6;
  `video_fbdev.cpp` gets only two lines (`CrashPoll()` in the input loop,
  `CrashKey()` at the top of the EV_KEY branch), but fbe-2, fbe-3 and
  fbe-4 change the same loop. With an offscreen frame buffer (fbe-4) the
  "not responding" box must be drawn into whatever `VideoMonitors[0]`'s
  frame base is, which is what it does now.
- `QuitEmulator()` now exits 8 (a crash). Branches merged with this one
  that call `QuitEmulator()` for a normal end must call
  `MacboxQuit(MACBOX_EXIT_RESTART)` (or another status) instead; check
  `grep -rn QuitEmulator` after the merge. The snapshots branch's RESET
  change sits next to this branch's `MacboxQuit(MACBOX_EXIT_RESTART)` in
  `emul_op.cpp`.
- `macbox/macbox-console.c` is new (built by the `macbox/*.c` loop into
  `/usr/bin`). Under the accounts stream the supervisor runs as root from
  `macbox-start`; it needs root for `KDSETMODE` and to read
  `/dev/input/event*`. When macbox-start runs the supervisor in the
  foreground of the tty1 login, the restart keys typed during the wait
  also reach that tty (harmless: Escape characters).
- No kernel patches.
