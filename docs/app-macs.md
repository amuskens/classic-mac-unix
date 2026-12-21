# App Macs: one application per Mac

See [Clean System 7.5.3 disks](system753.md) for the Apple installer, disk profiles and QEMU checks.
To start an entire system, see [Boot a whole Mac in a window or Space](boot-macbox.md).
For hardware comparisons, see [MacBench 4.0 measurements](macbench4.md).

An app Mac is a macbox that boots straight into one application instead of
the Finder, runs it on a shared, frozen System disk through its own
copy-on-write delta, starts from a snapshot taken just after the
application came up, and ends when the application quits. It is the first
part of roadmap section 3 ("one app per Mac").

```
doas /usr/sbin/macbox-app SimpleText          start SimpleText in a Mac of its own
doas /usr/sbin/macbox-app SimpleText --fg     ... and wait until it ends
doas /usr/sbin/macbox-app SimpleText --screen on the frame buffer (console user only)
doas /usr/sbin/macbox-app --stop SimpleText   stop all your launches of it
doas /usr/sbin/macbox-app --forget SimpleText delete your snapshots of it
macbox-app --list                             the applications (and your launches)
```

Code: `macbox/basilisk/appmac_macbox.cpp` (startup application, end on
quit), `disk_overlay.cpp` and `snapshot_macbox.cpp` (snapshot of a cold
boot on a delta: the layer file), `rootfs/usr/sbin/macbox-app` (launcher),
`rootfs/etc/macbox/apps/SimpleText` (profile), `tools/appmacs/` (base disk
tool and QEMU test).

## Choosing a System version

Each root-managed app profile selects its own `disk`, `rom`, `modelid`
and memory size. For example, testing an older System 7 release alongside
7.5.3 would use a separate profile name and frozen startup disk with the
application in its blessed System Folder. Keep snapshots and overlays
separate. The imported application launcher (`macbox-local`) still uses
a common base disk. There is no per-file OS picker.

The current native MacBox requires 32-bit addressing and a 32-bit-clean
ROM even on a IIcx host (see [MacBox design](macbox-design.md)). System 6
requires 24-bit addressing. A System 6 disk alone cannot provide that.
A separate emulated CPU and memory backend would need its own startup,
application launch, window integration and quit tests. The behavior
documented below was measured on System 7.5.3.

## 1. How System 7 picks the startup application

Measured in QEMU (System 7.5.3, Quadra ROM):

- The boot blocks (block 0 of the startup volume) hold the name of the
  startup application, "shell", at offset 0x1A (`bbShellName`, a Str15,
  normally "Finder"). The System copies it to low memory `FinderName`
  ($2E0) and the Process Manager launches the file of that name **in the
  blessed System Folder**. A path is not accepted. A name that is not in
  the System Folder stops the boot at an empty system alert (out/exp e1).
- macbox does not change the disk. With the pref `startupapp NAME` it
  changes `bbShellName` in the buffer as the Mac reads block 0
  (`DiskPrime` calls `appmac_disk_read`), so the shared base disk and its
  delta stay as they are. The base disk only needs the application copied
  into its System Folder (`tools/appmacs/mkappdisk.sh`).
- When the shell quits, the Process Manager does not relaunch it. It
  shows "If you wish to continue using your Macintosh, press Restart. If
  not, press Shut Down." on an empty screen. At that point `CurApName`
  ($910) still names the application, but its menu list (`MenuList`,
  $A1C) and window list (`WindowList`, $9D6) are both NIL, which does not
  happen while it runs.
- macbox checks these once a second from the 1 Hz interrupt
  (`appmac_second`). After it has seen the application running (front,
  with a menu bar, and at an idle point of its event loop), two samples in
  a row with both lists NIL end macbox as a Mac Shut Down: exit status 80
  (`MACBOX_EXIT_SHUTDOWN`), which macbox-app reports as "SimpleText quit".
- Both lists are also NIL while the Process Manager starts the
  application, until it calls `InitMenus` and opens its first window. On
  a 16 MHz 68030 (Snow, SE/30) that gap lasted seconds, and a menu bar
  alone, from stale low memory before the System set it, had already
  counted as "running": every cold launch of a 2 MB SimpleText Mac ended
  as "quit" before its snapshot. So "running" now waits for the first idle
  point (`appmac_idle`, from the `SynchIdleTime` patch). Before it, a quit
  needs 120 samples in a row, so an application that dies while starting
  still ends the Mac. With `idlewait` off there are no idle points and the
  menu bar alone counts, as before.

## 2. Snapshot of the running application

`--snapshot-when app:SECS` takes the snapshot once the startup application
is the front application (`CurApName`) and has been idle for SECS seconds
(the existing trigger, `finder:SECS`, waits for "Finder").

The first launch cold-boots on a delta: the base disk is shared and must
never be written, so the old way (write the base until the snapshot, then
continue on a delta) does not work. `--snapshot-save` may now be combined
with `--overlay` on a cold boot: at the snapshot, each disk's delta is
written into a read-only **layer** file next to the snapshot
(`APP.msnap.layer`, `.layer.N` for disk N; same format as a delta, with the
snapshot's id). The DSKB chunk records that the disk has a layer. A clone
opens the layer before the sandbox (trusted like the snapshot) and reads a
block from its own delta, else from the layer, else from the base. A clone
refuses a missing layer, a layer of another snapshot or of another base.
Snapshots of clones are still refused.

The first boot writes 84 blocks (42 KB) to the disk before SimpleText is
idle (desktop database, preferences), so the layer is small.

## 3. The launcher: macbox-app

`macbox-app` follows macbox-run's security model (docs/sandbox.md):

- Run through doas (`permit nopass :staff as root cmd /usr/sbin/macbox-app`);
  it starts the Mac as the user who asked (`DOAS_USER`), never root.
- Profiles are root's files in `/etc/macbox/apps/APP` (refused if anyone
  else can write them). A profile names the frozen base disk, the startup
  application, RAM size and `extfs ~/Mac` (documents go through the user's
  shared folder). It must not set `instance`, `statedir` or
  `fbdevicefile`; macbox-app sets these per launch. Base disks must be
  root's and not writable by others, and may not be the console Mac's disk
  or the Mac boot volume.
- Per user, in root's `/var/lib/macbox/apps/USER/`: `snap/VARIANT/` (the
  snapshot and its layer; only the launch that takes the snapshot is given
  this folder), `launch/APP-N/` (launch N's control FIFO and screenshots),
  `run/` (deltas and PRAM, deleted when the launch ends), `state/`. Deltas
  stay outside the snapshot folder (PR #4's rule). A folder that is a link
  or belongs to another uid is refused.
- The launcher takes a per-user, per-profile lock before startup. Reopening
  a running desktop app selects its window. A duplicate request during
  startup exits without launching another Mac. Document requests can use
  a running app's control FIFO. Retry if the first app is still starting.
  Creating `/etc/macbox/allow-duplicates` as root enables the optional
  eight-instance mode for isolation tests. Each launch has its own sandbox
  (`app<UID>-APP-N`). A number is claimed with an
  atomic `mkdir` in root's `/run/macbox`; one launch at a time takes the
  snapshot of a variant (a noclobber lock file); pids are checked against
  `MACBOX_RUN` in the process environment before root signals them.
- Without a prepared cache, the first launch starts a cold boot with `--snapshot-save --snapshot-when app:2
  --snapshot-exit`, then a clone of the new snapshot. Later launches clone
  it. A snapshot that this macbox cannot restore (new build, other ROM or
  base) is removed and taken again.
- Variants: without `--screen` the Mac is headless (screenshots through
  its control FIFO); with `--screen` it uses the frame buffer (only for
  the user who owns tty1). The screen is part of a snapshot, so each has
  its own snapshot.
- Desktop: when the native desktop runs for the user (`/run/desk/socket`
  owned by them, in root's `/run/desk`), macbox-app exports
  `MACBOX_DESKTOP=/run/desk/socket`, `MACBOX_DESKTOP_TITLE=APP` and
  `MACBOX_DESKTOP_CLOSE=shutdown`. The app Mac boots offscreen.
  Desktop snapshots include depth and RAM (for example
  `SimpleText-desk-8-ram2-set-minimal`). See [component sets](control-panels.md#component-sets). A cold launch can show the application's splash while
  its icon bounces in the Dock. The clone then shows its windows. Subsequent launches restore directly. The desktop displays
  the application's document windows and dialogs, with its menus in the
  global bar ([desktop.md](desktop.md), section 5). A document's close box
  closes that document. Use File > Quit or Command-Q to end the launch.
- Finder's **Applications** folder includes the profiles from
  `/etc/macbox/apps`. Double-click the profile or run `desk-app APP` in
  Terminal as the desktop user. The launcher checks the name, runs
  `doas -n /usr/sbin/macbox-app APP --fg` and waits. The privileged helper
  checks the name and profile again. If the launch fails or ends
  unexpectedly, the launcher shows the last log lines in a note window.

### Cooperative background suspension

The SimpleText profile opts in with `#@nap SimpleText`. The Photoshop
profile generated by `scripts/make-hda.sh` uses `#@nap Photoshop`.
The name must match `startupapp` exactly, so copying another application's
profile does not implicitly opt in. Changes take effect at the next launch.
Of the profile Macs only a restored desktop application can pause. The
main Mac, Finder profiles, snapshot preparation, Macs with networking,
serial ports, NuBus passthrough or terminal access are excluded.

An application launched from the Finder (`macbox-local`) has no profile
to opt in with. It pauses by default, slirp networking included: a
received packet wakes it. One background Mac took a third of a Quadra
610 away from a computing process
([measurements](quadra-speed.md#what-takes-time-from-a-computing-process)).
Measured on the Quadra without the pause, an idle background Quill's
Mac thread woke 58 to 60 times a second. With the pause working it
woke 17 to 22 times and paused about 7 times a second.

The pause did not work at first: an active Time Manager task in every
Finder-launched Mac was always overdue at the idle point, and an
overdue task made the pause length 0. Overdue tasks no longer limit it
(the timer thread's interrupt for a due task wakes any idle wait;
[quadra-speed.md](quadra-speed.md#what-takes-time-from-a-computing-process),
change 3). A Mac does not pause until the desktop has shown its window,
or, if it shows none, for three minutes from the first time it is idle
in the background, so a launch behind other windows
is never slowed by it.

After 12 consecutive quiet idle visits in the background, the Mac can
sleep for up to 120 ms at a time. With tick batching the pause covers at
most six 60 Hz periods and ends before the next Time Manager deadline.
A Mac started from the Finder also runs the Finder and the Linux Toolbox
agent, and both reach the idle hook several times a second. Their
visits count like the application's own and can pause the Mac. A visit
by any other process does not pause it and does not restart the count.
A busy application that does not reach
the idle hook continues to run. Active audio, pending documents, Toolbox
requests and shutdown prevent a pause. The input thread wakes the Mac on
activation, keyboard, mouse or close events. The watchdog and time-of-day
clock continue running.

The pause cannot tell an idle application from one that works in short
slices on null events. Such an application gets about 8 null events a
second in place of 50 and should run without the pause. After a pause
the slot-0 VBL queue (the cursor and SlotVInstall tasks) runs once for
each period slept, at most 9 times, so such a task keeps its rate, but
it can run up to 100 ms late and several times in a row. System VBL
tasks (VInstall), the video and the audio callbacks still run once per
pause.

To turn the pause off:

* For one Finder-launched application, as root add a line to
  `/etc/macbox/nonap` with the application's name as the Finder shows
  it, or its whole Mac path (`Disk:Folder:Name`). The line must match
  exactly. It takes effect when the application is next opened, and its
  log then lacks "background idle suspension enabled".
* For a profile, leave out or remove its `#@nap` line.
* For every Mac, set `MACBOX_BG_SLEEP=0` on the kernel command line.

`MACBOX_APP_NAP=0` in the environment of `macbox` itself has the same
effect for that process, but `macbox-local` and `macbox-app` replace the
variable, so it is of use only when starting `macbox` by hand.
The SIGUSR2 sample includes the number of background idle pauses.

### Launch boost

From the moment an app Mac's window is created until the desktop shows
it, `desk` runs the Mac's emulation thread at nice -3, desk's own
value (the first Quadra run used -6, above `desk`), whether the
window is in front or not, and none of the usual front and background
values apply. Once the window is shown the normal rules decide again;
a Mac that never shows a window loses the boost after 180 s. This covers
Finder-launched Macs and profile Macs alike. Create
`/etc/desk/no-launch-boost` as root (looked at about once a second; it
also ends a boost that is running) or set
`DESK_NO_LAUNCH_BOOST=1` for `desk` to turn it off. `desk.log` has one
line when a boost starts and one when it ends, with its length and
reason; `kill -USR1 $(pidof desk)` logs the counters.

A thread the Mac creates while boosted inherits the boost nice, and
`desk` renices only the main thread, so when a boost ends `desk` also
puts every helper thread still at the boost nice back to the Mac's launch nice (the end
line says how many). Without this, measured on the Quadra on 21
December, one helper of an idle front Speedometer stayed at -6 for the
life of the Mac, waking 25 times a second.

Measured once on the Quadra (21 December, before that thread fix):
desk.log logged the start and "ended after 42471 ms (window shown)",
the main thread sat at -6 meanwhile, and the window was shown and came
to the front. That launch was slower than the ORIGINAL build's (window
72.4 s after `desk-import` against 33.5 to 36.6 s), but the snapshot
checks desk runs after a restart were booting Macs at the same time, so
it says nothing about the boost. Whether it shortens a launch has not
been measured yet.

Run `python3 tools/appmacs/background-test.py` with a built kernel,
initramfs and `out/appbase.dsk` to check a restored SimpleText Mac, switch
it out and back, and copy text after waking.

## 4. Measurements

QEMU q800, 256 MB, `tools/appmacs/run-test.sh` (21/21 passed on main after
PRs #6 and #7; 25/25 with the ExtFS delete fix, which added the document
checks of section 5):

| | |
|---|---|
| cold boot to SimpleText running | 7.6 s |
| snapshot (2 s after SimpleText is idle) | 9.3 s after start, written in 0.1 s |
| snapshot file | 10 MB (8 MB RAM + 1 MB ROM, 2376 KB non-zero) |
| layer | 84 blocks, 42 KB |
| first launch, `doas macbox-app` to clone running | 14 s |
| clone: restore done after start | 0.20-0.35 s |
| second launch on the screen, `doas` to SimpleText on screen | about 4 s wall time (measured by polling the log every 3 s) |
| two headless clones at once, each | VmRSS 3396 KB: RssAnon 820 KB, RssShmem 2576 KB |

Each clone of SimpleText has about 0.8 MB of private memory; the rest of
what it touches is the snapshot's pages, shared between clones.

For the desktop run `tools/appmacs/run-desktop-test.sh` (QEMU q800,
512 MB, 1152x870, `desktop macbox`). It records the snapshot and clone
timings in `out/appmacs-desktop/report.txt` and captures screenshots of
the global File menu and overlapping documents.

### Launch times on the Quadra 610

Measured on 21 December 2026 on the Quadra 610 (68040, 48 MB, kernel
#31), seconds from `desk-import app PATH` (what the Finder runs) to the
app window in `/run/desk/desk.log`, on the Dec 20 userland. "Finder
idle" is wall time, in brackets after macbox started.

| Run | Staging done | macbox start | Finder idle | Window shown |
|---|---:|---:|---:|---:|
| Quill, cold cache | 15.4 to 18.0 | 20.3 to 23.4 | 55.4 to 57.6 (34 to 36) | 62.6 to 63.8 |
| Quill, warm | 5.6 to 17.6 | 8.7 to 21.4 | 29.3 to 45.2 (20.5 to 28.7) | 35.5 to 52.4 |
| Speedometer alone | 2.8 to 3.5 | 5.8 to 6.6 | 26.7 to 27.8 (20.4 to 21.7) | 33.5 to 36.6 |
| Speedometer, idle Quill behind | 4.6 | 8.6 | 37.0 (28.7) | 45.7 |
| Two started together, each | 5.7 to 7.8 | 11.9 to 15.2 | 69.5 to 75.7 (57.9 to 61.4) | 88.2 to 90.5 |

* Every Finder-launched Mac boots System 7.5.3 in full; these Macs are
  given a snapshot folder for document routing but never save a
  snapshot. The boot is the largest part of every launch.
* Staging an application from `/Volumes/SCSI` (desk reads that HFS disk
  itself and copies the application's folder into `~/Mac/Launch.*`)
  took 3 to 19 s for Quill's 1.3 MB, and varied widely.
* The integration build of main with the fixes above launched
  Speedometer alone in 34.8 s, as before. No build showed the stuck
  window seen once with the experimental build (22 launches).
* While a Mac starts, repeated double-clicks queue launch requests and
  "Could not open" notes; a request sent to a Mac that is already
  running is queued, and its Finder opens the application again after
  it quits.
* Main's Finderless start (below) was not active on the Quadra: it
  needs `/var/lib/macbox/appbase.shell`, which only a rebuilt HDA has.

### What the Finder costs

`tools/appmacs/finderless-test.py` boots the same System 7.5.3 disk
(minimal set, 8 MB Mac, headless) two ways. With `startupapp SimpleText`,
the Finder never starts. Without it, the Finder starts and launches
SimpleText from Startup Items, the way a Finder-launched private Mac
(`macbox-local`) gets to its application. Until the snapshot, macbox logs
each change of `CurApName` ("current application ... at T s"). The figures
below are QEMU q800 with `-icount 6`, three runs of each mode (min and max
within 0.6 s). Guest time follows instructions executed, about 15.6 MIPS,
so it does not depend on host load. It is not a measurement of a real Mac.

| | startupapp | Finder, then SimpleText |
|---|---:|---:|
| SimpleText first runs (`CurApName`) | 7.7 s | 13.5 s (Finder idle at 7.7 s) |
| non-zero Mac RAM at the snapshot, 2 s after the window | 2136 KB | 2719 KB |
| macbox private memory (RssAnon) | 2056 kB | 2635 kB |
| disk blocks written before the snapshot (layer) | 0 KB | 30 KB |

Both Macs reach the same point of the boot by 7.7 s. The Finder then
spends about 5.8 s, drawing the desktop and writing its desktop database,
before it launches the startup item. The Finder also keeps about 580 KB of
the Mac's RAM, and with it the Linux memory of every launch. It stays a
background process and gets time about every 5 s. The screen-poll column in
the report is coarse: the control FIFO is read only at idle points, and each
screenshot takes the Mac's time.

## 5. Limits and open issues

- Saving into ~/Mac (the "Unix" volume) works since ExtFS refuses to
  delete an open file. SimpleText's Save As creates the new document,
  opens both forks, writes the text, adds its `styl` resource and then
  calls `FSpDelete` on the document while both forks are still open
  (unconditionally, also when the write succeeded). On HFS that call fails
  with `fBsyErr` (-47) and nothing happens; ExtFS used to remove the file,
  so the document was gone once the dialog closed. This was not specific
  to app Macs: SimpleText from the Finder lost its documents on the Unix
  volume the same way. `fs_delete` in `third_party/basilisk/src/extfs.cpp`
  now looks for an FCB of the volume with the file's number and returns
  `fBsyErr` as HFS does. The test saves a document in one app Mac and
  opens it in the next launch (section 4).
- Left over from that search: some system code calls `PBMakeFSSpec`
  (selector $1B, which ExtFS does not implement, so it gets `paramErr`) and
  then looks the name up with its last character not copied ("noteo" for
  "note1"). That lookup fails and the code goes on with the parent
  directory; nothing was seen to break because of it, and it is not the
  cause of the lost documents.
- A desktop snapshot contains the guest screen geometry. A different
  virtual screen size requires a fresh snapshot. The launcher retries
  a refused restore with a cold boot. Document positions are chosen by
  the application. Windows within one launch share a stacking group.
- A crash of an app Mac ends only that launch. In the desktop test a bomb
  in one app Mac (an illegal instruction, MACBOX_USR2_OPCODE) left the
  other app Mac and the console Mac running. Mac OS ends the application
  after the bomb, so macbox sees the startup application quit and exits
  80: macbox-app reports that as a quit, and desk-app shows no note.
- The application must be in the System Folder of the base disk, with a
  name of at most 15 characters.
- One application per profile. The Finder can route a document when it
  launches the application. If a local copy is already running, System 7
  may send it the event directly.

## Private Macs without the Finder

A private MacBox (`macbox-local`, started by `desk-local` for a local or
installed application) used to boot the Finder, then ask the Linux Toolbox
agent to have the Finder launch the application. Now it boots with the
agent as its startup application:

- `scripts/install-mac-apps.sh` puts a second copy of the agent in the
  System Folder (the startup application must be there). The copy in
  Startup Items is unchanged and still runs when the Finder starts.
- `make-hda.sh` checks the app base with hfsutils and writes
  `/var/lib/macbox/appbase.shell` only if its System Folder holds the
  agent. `macbox-local` passes `--startupapp "Linux Toolbox"` for `app` and
  `installed` launches with a target, only on that fixed base. Installers,
  disk images and CDs keep the Finder. **Start with the Finder** in the
  application's MacBox Settings keeps the Finder for that installation (a
  fifth number, 1, in `/var/lib/macbox-settings/UID-i-KEY`, read with
  `desk box-finder UID i-KEY`). Root's `/etc/macbox/local-finder` keeps it
  for every launch. Use the setting for an application that sends Apple
  events to the Finder or needs a control panel.
- The agent sees that `FinderName` names its own process. It opens the
  applications in Startup Items (aliases resolved, never itself), as the
  Finder does, so setup helpers such as Netscape Setup still run.
  `mactool launch` calls `LaunchApplication` directly instead of sending an
  open event to the Finder.
- Once the target has been launched, the agent quits as soon as no
  foreground process other than itself is left, so a helper that the
  application starts keeps the Mac running. macbox sees the startup
  application quit and ends the Mac (exit 80, section 1). If nothing is
  launched within two minutes, the agent quits as well. The agent may be in
  front for less than a second, so macbox counts the startup application
  as running once any process has a menu bar, not only when it saw the
  startup application in front.
- Documents (`open REL` on the control FIFO) go to the launch's target,
  never to the startup application.
- Without the Finder, Apple menu items and control panels cannot be opened
  through the agent. The agent sends those to the Finder, and the request
  fails.

`tools/appmacs/local-shell-test.py` runs SimpleText through `macbox-local`
on the desktop both ways. QEMU q800, 48 MB, `-icount 6` (time from
instructions executed, not a real Mac), guest seconds from the start of
`macbox-local`:

| | without the Finder | with the Finder |
|---|---:|---:|
| the agent answers `mactool ping` | 11.0 s | 13.7 s |
| SimpleText's window on the desktop | 13.0 s | 16.3 s |

In both modes a document in `~/Mac` opens in SimpleText, and Command-Q ends
SimpleText, the Mac and `macbox-local`.

## 6. Opening documents across Macs

From a built tree with QEMU, hfsutils, Retro68, the Quadra ROM and
`images/system753.dsk`, run:

```sh
tools/appmacs/run-across-test.sh --interactive
```

Bring the Mac OS console forward. On a freshly built System disk, open
**Apple Extras** in the classic Finder once so it registers SimpleText,
then close the folder. Open **Unix** and double-click **Read Me.txt**.
SimpleText starts in a separate Mac. Close the document with Command-W,
bring the Finder forward and open it again. The same SimpleText Mac
receives the document. Drag the document by its title bar. Choose
**File → New** in the desktop bar to open another document in the same
Mac. Use the rightmost menu to switch windows,
or Command-Tab if the host passes it through. Close QEMU to finish.
This test session uses temporary overlays and a RAM filesystem. Copy out
anything you want to keep before quitting.

Run `tools/appmacs/run-across-test.sh` without arguments for the automated
test. It checks the Finder launch, text copied from the opened file,
reuse of a running Mac and refusal of a symbolic link. The switching test
enables duplicate launches only in the disposable guest so it can check
two SimpleText windows, clipboard handoff and the console Mac. The test
also checks that the app base disk stayed unchanged. Results and
screenshots go in `out/across-test/`.

### Routing a document

The [Linux Finder's Open with setting](desktop.md#choosing-the-application-for-a-document)
selects an application for a file type. A private Finder-launched APPL or
installed `.macapp` can receive a document without a startup profile.
The session user writes an `open` request to that application's private
FIFO. Before sending the Apple event the guest checks the current process
and matches its executable's volume, parent directory and name against
the requested Mac path. A different application sharing the installation
disk cannot receive the request. The main Mac uses its own Finder and
associations. Choose a private MacBox to target a specific local program.

The following steps concern launches initiated in the classic Mac Finder.
The console Mac needs the current Linux Toolbox in Startup Items. The
test installs it on a copy of the disk. On an existing installation,
update it with `scripts/install-mac-apps.sh` while QEMU is stopped.
A root-owned profile in `/etc/macbox/apps` opts in with the application's
four-character creator code, for example `#@creator ttxt` for SimpleText.
Use one profile per creator. Both Macs must share the same folder
(`extfs ~/Mac` by default).

When Finder launches a matching application with an open-documents Apple
event, macbox asks Linux Toolbox to resolve the documents. Files on the
Mac's own disk open locally. Shared files go to the desktop, which chooses
the frontmost other launch of that profile or starts a new one. An older
or missing agent leaves the launch local. Set `MACBOX_OPEN_IN_APPS=off`
in the console macbox environment before startup to disable routing.

The desktop accepts a request only from a front Mac that has received
user input, at most eight requests per client in ten seconds. Selections
of more than eight documents stay local. It runs
`desk-app` with separate arguments as the desktop user. The receiving
Mac walks the share without following symbolic links and sends an
`odoc` Apple event when its startup application is in front. File names
are limited to 31 bytes per component and the Mac path to 255 bytes.
Delivery is asynchronous. Check the desktop and app logs for refusals.

To open a file from the Linux shell in a new app Mac, use a path relative
to the profile's shared folder:

```sh
doas /usr/sbin/macbox-app SimpleText --open "Read Me.txt"
```

### Photoshop in the Finder demo

`tools/appmacs/run-across-test.sh --interactive` prepares a disposable
app disk with `mkfinderbase.sh`. With Adobe Photoshop 3.0 installed in
the System 7 World image, the script moves the APPL/8BIM file within
that private HFS copy to `:System Folder:Photoshop` so its startup name
fits the boot blocks. It also moves the adjacent Plug-ins folder into
the System Folder. The originals on the console volume remain intact.
The demo uses a 48 MB app Mac for Photoshop. Its document share is
the same as SimpleText's. See [Linux Finder](desktop.md#linux-finder).

## Standard MacBox fonts

The [System 7.5.3 builder](system753.md) installs nine font suitcases from
your local Easy Install disk in the MacBox guests. They are Chicago,
Courier, Geneva, Helvetica, Monaco, New York, Palatino, Symbol and Times.
The physical Mac's startup disk stays minimal. Keep the System software,
font files, derived disks and snapshots local. The same builder adds the
[baseline component set](system753.md#component-sets): the Chooser on
every guest disk, and desk accessories and control panels on Finder disks.

To check a frozen base before preparing snapshots, run
`python3 tools/appmacs/standard_fonts.py out/system753/finder.dsk`.
The audit checks each family and the TrueType resources referenced by its
FOND, including regular, bold, italic and bold italic for Times. You can
pass several HFS images. The audit works on disposable copies.

When building from older disks, `compat753.sh` and `add-photoshop.py` fill
missing families from their local donor. For HDA builds with `APPBASE`,
`scripts/make-hda.sh` checks the private copies of the app, Open Transport
and shared MacBox volumes. Its default font donor is `images/system753.dsk`.
To choose a different donor, set `FONT_SOURCE` to an Easy Install disk
before running the builders, for example
`export FONT_SOURCE=out/install753/extras.dsk`. Existing suitcases are
preserved. An invalid family stops the build. Use `FONT_SOURCE=none` for
an intentional custom set when packaging an HDA.

System 7 discovers the fonts at startup. After changing fonts, build a
fresh image and prepare new snapshots and layers from it. Keep old bases
with their original snapshots and private overlays. To check a restored
session, open SimpleText's **Font** menu and select **Times**.


## Preparing the 48 MB Quadra test image

Start with a frozen network app disk, an Open Transport disk and a local
System 7 disk containing an installed copy of Photoshop 3. Use a private
build directory. The source disks are left unchanged.

```sh
mkdir -m 700 out/quadra-test
python3 tools/appmacs/add-photoshop.py images/system753.dsk classic.dsk out/quadra-test/apps.dsk
MAC_ON_DEMAND=1 APPBASE=out/quadra-test/apps.dsk APPSET=network OTBASE=OpenTransport.dsk \
  PHOTOSHOP_MB=18 scripts/make-hda.sh out/quadra-test/cold.hda >out/quadra-test/build.log 2>&1
python3 scripts/precache-quadra.py --photoshop --test-hfs out/quadra-test/apps.dsk \
  out/quadra-test/cold.hda out/quadra-test/HD30_512.hda
```

The cache builder uses the matching `out/vmlinux`, QEMU q800 with 48 MB
and 640×480 indexed video, and the trusted boot arguments in the sibling
build log. It copies only completed snapshots and layers from the disposable
boot and checks the filesystem. Independent boots check restore and reject
duplicate launches. The optional HFS test reads Photoshop's SIZE resource
from a second SCSI disk. Without Photoshop, omit the copy step and both
Photoshop options, and point APPBASE at the original network disk.

The bundled mac account uses 8 MB each for SimpleText and the Open Transport
Finder and an explicit 18 MB for Photoshop. Changing desktop depth or guest
memory selects a different cache. A console Mac or an arbitrary imported
application uses a separate launch path.
