# MacBox settings

Use the top-left menu > Control Panels > MacBox to set memory, color
depth and CPU priority. Administrators can save system defaults.
Displays edits the same depth. Network shows host settings by interface.
[Startup Disk](desktop.md#startup-disk) selects the physical Mac's SCSI
disk at restart. Inside MacBox, classic panels affect only the guest.

**Match desktop** is the initial color depth. It follows the active Linux
display on each boot. Choose 256, Thousands or Millions in either panel
to set a fixed default. For one private application use **Get Info >
MacBox > Color depth**. **Inherit** follows the system setting and leaves
the app's memory choice unchanged. See [Displays](desktop.md#displays)
for the supported screen formats.

Select an application in Linux Finder and choose File > MacBox Settings
or Get Info > MacBox. Each setting can inherit its default independently.
Use Defaults resets all three and selects **Run in: Its own MacBox**, or
**Bluebox** where that is this Mac's default (below). Save applies
CPU priority immediately. Relaunch for memory, color or sharing changes.
Settings live in `/var/lib/macbox-settings`
by user and profile or installation. They persist on a writable Linux
disk. A disposable QEMU overlay loses changes when discarded.

## Startup extensions

An installed application runs in a private MacBox with its own System
Folder. To see which extensions load when it starts, select the
application in Linux Finder, choose File > MacBox Settings and click
**Extensions...** on the System row. The button is dimmed while **Use
Bluebox** is selected, because that application then uses the Bluebox's System
Folder. Application profiles and the system defaults have no Extensions
button. Their System disk is shared and frozen.

The list shows the files in the System Folder's Extensions folder.
Select one and click **-** (or press Delete) to move it to Extensions
(Disabled). Nothing is deleted. **+** offers two kinds of item:

* the extensions in Extensions (Disabled), including those that Apple's
  Minimal System and `build753.sh` left disabled
  ([Component sets](system753.md#component-sets));
* extensions in the `Extensions` folder of your Mac folder
  (`~/Mac/Extensions`), shown as "NAME (Mac folder)". Copy one there from
  any Mac through its shared folder so that both forks and its Finder
  information come along. **+** copies it into the System Folder and
  leaves the original in place. A file whose name is already in
  Extensions or Extensions (Disabled) is not offered; rename it first.

Only startup code and the files that the Chooser and the Toolbox look for
can be added this way. These types are accepted: `INIT`, `appe`, `thng`,
`shlb`, `libr`, `RDEV`, `PRER`, `PRES`, `adev`, `ddev`, `scri`, `fext`
and `ostl`, up to 8 MB. Applications and control panels are refused.

Each change is written straight away and takes effect the next time the
application starts. Save and Cancel in the settings do not undo it. While
the application's Mac is running, its disk is in use: the panel asks you
to quit it, then lists the extensions again when you come back to the
window. An extension that loads at startup takes System heap, so the
application may need more memory (set Memory above).

`/usr/bin/macbox-extensions` does the work as the desktop user, using
libhfs on the installation's disk (the fixed System 7 base plus the user's
`system.delta`, [snapshots.md](snapshots.md#5-copy-on-write-disk-overlay-disk_overlaycpp)).
The desktop server opens the base read-only and parses no HFS itself.
libhfs's writes stay in memory until it has unmounted cleanly and a second
mount from memory shows every change. Only then do the blocks go to the
delta: the data first, then the bitmap bits that publish new blocks.
A change that is refused writes nothing. A power cut during those few
writes can leave the catalog half-updated, the same risk as a power cut
while Mac OS moves a file. The helper also
clears an in-place snapshot's mark, and `macbox-local` already discards
that snapshot when the delta changes, so a hidden boot's snapshot never
resumes on the changed disk.

Test the helper with `macbox/extensions/test.sh` (Docker, a made-up
volume) and the panel with `make -C desktop test` (`test_boxsettings`,
with a stand-in for the helper).

On 2026-12-29 the helper changed a copy of a full System 7.5.3 disk
(disabled Color Picker and Apple CD-ROM, enabled QuickTime and Find
File Extension, added Apple Photo Access from `~/Mac/Extensions` under
another name), and the result was booted in Basilisk II with a Quadra
ROM: the Finder listed the seven extensions the helper reported, and
QuickTime's icon appeared at startup, as it did not on the unchanged
disk. Not yet tried in MacBox itself or on a real Mac.

## SCSI devices (scanners)

An application's private MacBox can be given a SCSI scanner. Choose one
from the **SCSI device** menu in File > MacBox Settings. The menu lists only
devices MacBox may hand over: scanners, printers, processors (HP ScanJets
report themselves as processors) and communications devices. It never
lists disks, CD drives or the DaynaPort. The scanner's own Mac driver then
finds it at its SCSI ID. See [scsi-passthrough.md](scsi-passthrough.md).

## CPU priority

* **Automatic** favors the front MacBox when Linux reports up to 64 MB of
  physical RAM, including on a 48 MB Quadra. Larger machines and machines
  with an unknown memory size use Balanced.
* **Balanced** gives the desktop and ordinary native tasks higher priority
  than the active MacBox. Background Macs have lower priority again.
* **Favor foreground** puts the active MacBox ahead of ordinary native
  tasks while keeping the desktop input loop first. It also reduces
  background emulation priority and the cost of unattended display scans.
* **Inherit** follows the system setting for this private app. Apps sharing
  the Bluebox share its scheduler priority.

A dedicated MacBox Space temporarily uses **Favor foreground**. The active
MacBox runs at nice −3 while its Space is shown (−2 with Favor foreground
in a window). The desktop input loop stays ahead at −5 and briefly rises
to −8 during mouse movement. Opening Mission Control or switching to
another Space lowers the MacBox to +15. Returning the MacBox to windowed
mode restores its saved preference.

### Sound priority

While a MacBox plays sound, the threads that carry it move up desk's
ladder. The `macbox-tick` thread, which times the 60 Hz interrupt in
which the Mac's Sound Manager mixes, goes one step above that Mac's
emulation thread. It also gets a 0.3 ms scheduler slice: shorter than the
kernel's 0.7 ms default, so it runs as soon as it wakes instead of
waiting out a busy thread's slice (up to a 10 ms tick on the Quadra), but
longer than desk's 0.2 ms, so it never cuts ahead of desk. The tick
thread uses almost no CPU, so this changes how fast it runs, not how
much. The emulation thread, where the mixer runs, goes one step up unless
it is already on the active Mac's high rungs (Favor foreground, full
screen); it keeps the default slice. Only the active Mac's tick thread is
raised. A Mac behind keeps its tick thread at its launch value (0),
where all of a Mac's helper threads run, and desk never lowers it. Blocks
of pure silence do not count as playing. One second after the last
sound, everything drops back. The steps make one ladder (nice values;
lower runs first):

| MacBox | silent | playing: emulation | playing: `macbox-tick` |
|---|---|---|---|
| desktop server (`desk`) | −5 (−8 during mouse movement) | | |
| active, full screen in its own Space | −3 | −3 | −4 |
| active, Favor foreground or a Space | −2 | −2 | −3 |
| active, Balanced | +2 | +1 | −1 |
| sshd, Wi-Fi, other Mac threads | 0 | | |
| behind, Balanced | +10 | +9 | 0 (unchanged) |
| behind, Favor foreground or a Space | +15 | +14 | 0 (unchanged) |

A full-screen game that plays sound all the time is therefore the most
favoured work on the machine after desk itself, and its sound thread is
just under desk. Only one Mac is active. A Mac behind stays at least
seven steps below the active Mac even while it plays, and its tick
thread stays below the active Mac's raised tick thread, so its sound gets
spare time but never time the front Mac needs.

With MacBox's tick signal, which is on unless `/etc/macbox/no-tick-signal`
exists ([Quadra speed](quadra-speed.md#the-tick-signal)), the 60 Hz
interrupt no longer passes through `macbox-tick`: a kernel timer
interrupts the emulation thread itself, and `macbox-tick` wakes once a
second. Raising it then changes nothing, and the emulation thread's own
step decides how soon a tick is taken. desk still raises it, for a Mac
with the switch set. Nothing runs real-time, so
sshd and the Wi-Fi helper at 0 keep their share. The table and its rules
are in `desktop/src/mac_priority.h` and tested on the host
(`make -C desktop test`).

The ladder runs only while desk really holds −5. If desk could not set
its own priority (started at another nice, or refused by the kernel), the
ladder stays off, so no Mac can rank level with or above desk. To compare,
create `/etc/desk/no-sound-priority` (or start desk with
`DESK_NO_SOUND_PRIORITY` set). Within a second the sound steps, the tick
slice and the full-screen step are off and the Macs return to the values
before them. desk's own −5 returns to −3 only at desk's next start;
removing the file again turns the ladder back on only if desk started
without it. The SIGUSR1 stats line `sound priority:` shows desk's
intended, starting and current nice, and counts sound rungs applied and
dropped and Macs without a named tick thread (an older macbox).

#### Review decisions

Two reviews (correctness; security and CPU cost) checked this work before
it ran on a Quadra. Fixed: the slice was 1 ms, longer than the default,
so it delayed the sound threads instead of hurrying them; the tick thread
sat level with its main thread and was lowered behind; the ladder could
rank a Mac above desk when desk had not reached −5; the end of a launch
boost could reset a raised tick thread; silent blocks held the rung; the
counters counted rungs never applied; and a "FIFO full" reading in the
Quadra driver (patch 0097) set the level estimate to the whole FIFO,
which would starve the feed if the real EASC uses that bit differently,
so it now raises the estimate only to the lead. Not changed, with reasons:

- **The tick thread is found by its name.** Another process of the same
  user can rename a thread of that Mac to `macbox-tick`, and a thread id
  can be reused between the check and the change. Either way the thread
  gets only that Mac's own rung, never real-time and never above desk;
  the reuse needs a full PID wrap within microseconds; and the launch
  boost already works the same way. Having macbox report the tid over the
  desk socket would need a protocol change in both programs.
- **MacBox treats an open sound channel as sound.** While a channel is
  open, even silent, a Mac waits for every 60 Hz tick. Before this work it
  slept a fixed 10 ms instead (about 50 wakeups a second); neither case
  gets the long foreground wait. In QEMU, HyperCard 1.2.5 keeps a channel
  open from launch: its `sound:` line read `pulls 7396 ... empty 7374
  ... sent 0`. The mixer returns no frames rather than silent ones, so
  nothing reaches desk and the ladder stays down; an empty pull now also
  ends that interrupt's pulls. Waking 60 instead of 50 times a second in
  that state was kept: telling a silent channel from a starting sound
  would need the wait to guess.
- **The Quadra driver pads for up to 300 ms after a stream ends.** That
  is about 10 ms of CPU per sound end, only after sound. Stopping the pad
  sooner would let the FIFO run empty, which may click on a real EASC; it
  is kept until that is heard on the Quadra.
- **desk's own nice moves from −3 to −5.** desk can take more CPU from a
  front Mac while it composites. Speedometer is to be measured on the
  Quadra with the ladder on and off (`/etc/desk/no-sound-priority`,
  restart desk) before this is kept.
- **The clock is read on every sound pull even with pacing off.** About
  60 calls a second while sound plays, under 0.1% of the CPU.

These settings change how Linux divides CPU time when several tasks need
it. A busy MacBox can use spare CPU time. No mode reserves a fixed percentage
or suspends background work.

## Sharing the Bluebox

Set **Run in** to **Bluebox** for a trusted application in the Unix share
or an application profile whose startup name identifies a unique app on
the Bluebox's disk outside the System Folder. The desktop starts or
selects the Bluebox and sends the request to its Finder. This requires a current Linux
Toolbox in Startup Items. To prepare a fresh copy, run
`scripts/install-mac-apps.sh --copy out/console-with-tools.dsk`.

Shared apps appear inside the Bluebox window and share RAM, extensions,
files and crashes. Their private settings take effect again when switched
back. Quit individual apps normally. Shut down the Bluebox to reclaim its
memory. Shortcuts to private disks need their own Mac: for those,
**Bluebox** is dimmed. An installer asks each time where it installs
([Installing classic applications](desktop.md#installing-classic-applications)). Copy the application's folder to Mac to
run it in the Bluebox. Direct `macbox-app` invocations always request a
private launch.

An application in Mac with nothing saved for it runs in its own MacBox,
except on a 68030 with more than 24 MB visible to Linux (`COPLAND_CPU=030`,
`COPLAND_MEM_TIER=normal` and `COPLAND_MEM_MB` over 24 in
`/run/copland/macbox.env`, written by `S05machine`; a Mac whose memory
size could not be read keeps its own MacBox). There it runs in the Bluebox: a private MacBox boots its
own System 7 and holds its own RAM, which costs much more on a 68030 than
opening the application in the Bluebox, which is already running. Below
25 MB the Bluebox and app Macs cannot run at the same time, so those Macs
keep their own MacBox as the default: a Bluebox default for some
applications would refuse the launch of others. MacBox Settings shows
this default, and while **Its own MacBox** is chosen on such a Mac it says
"On this Mac, apps start faster in the Bluebox." The installer question
defaults to **Bluebox** there too. A setting saved in MacBox Settings,
including one saved before this default existed, keeps its own choice.
Save records the **Run in** choice the panel shows along with the other
settings, even when only Memory or Color was changed: the settings file
has no "this Mac's default" value for it, and older launchers read only
0 or 1 there. A setting saved as **Bluebox** on such a Mac stays
**Bluebox** if the disk moves to a 68040 or a Mac with 13 to 24 MB;
choose **Its own MacBox** there and Save to change it.
The default does not look at the application's memory: an application
too large for the Bluebox's free RAM needs **Its own MacBox**. Application
profiles (SimpleText, Photoshop) and applications opened from outside Mac
(which run from a temporary copy) keep their own MacBox unless saved
otherwise: the Bluebox may have no copy of a profile's application, a
prepared snapshot starts it quickly, and a temporary copy would stay
until the Bluebox quits. MacBox Settings shows **Its own MacBox** for
those too, and Use Defaults chooses it (`desk-import` tells the panel
that the application is outside Mac). Startup times on a real 68030 have not been
measured for this.

To choose for one launch only, leaving the saved setting alone, select
the application in Linux Finder and choose **File > Open in Bluebox**
(Option-Command-O) or **File > Open in Own MacBox**. The same two
commands are in the item's Control-click menu and in the Dock menu of a
Mac application pinned to the Dock while it is not running.
Option-double-click opens an application in the Bluebox.

A document opened with an application set to the Bluebox goes to the
Bluebox when its creator is that application, because the Bluebox's
Finder opens a document with the application of its creator. Any other
document, such as a plain `.txt` without Finder information, opens in
that application's own MacBox instead.

## Control Panels list

Apple menu > Control Panels lists the native panels alphabetically, as a
System Folder would. Desktop Patterns and Accessibility appear when the
Finder desktop is running. Guest panels from a mounted System Folder stay
out of this menu; opening one from the Linux Finder starts it in Mac OS.

## System 7.5 panels

Appearance, General Controls, Date & Time, Keyboard, Mouse, Labels and
Views follow System 7.5's panels. Each has **Defaults**, **Cancel** and
**Save**. Save applies the panel immediately for your account and leaves
the other panels' settings alone. Escape cancels. Inside MacBox the guest's
own panels still configure only Mac OS.

| Panel | Settings | Applies to |
|---|---|---|
| Appearance | Highlight color (System 7.5 list, or Other in 20% steps), accent color, window style (Automatic, System 7, Platinum), scroll arrow placement, collapse by double-clicking the title bar | Selected list rows and text use the highlight color with black text. The accent colors the Platinum menu highlight, Mission Control focus and title-bar stripes. Automatic style follows `DESK_PLATINUM`. One-bit screens keep black and white. |
| General Controls | Menu blinking (0-3), warn before emptying the Trash, protect System and Applications folders | Menu blinking applies to every native menu, also on low-overhead images where DESK_NO_EFFECTS turns other animation off. The Trash and protection settings are published for Finder. |
| Date & Time | Date, time, time zone, 24-hour clock, menu bar clock | Administrators can set the Linux clock and the Mac's clock chip (`/dev/rtc0`, written in UTC; the kernel keeps the chip in Mac OS local time using the GMT bias from the Map control panel, patch 0212; `/etc/adjtime` says UTC, so `hwclock -w` and `hwclock -r` need no `-u`). The time zone is a POSIX rule because the 68k root has no zoneinfo database; it applies to the desktop and programs it starts afterwards. "System setting" is the zone Mac OS was set to: at boot `mac-localtime` writes the kernel's offset (`/sys/module/kernel/parameters/mac_gmt_offset`, seconds east of UTC) as `/run/localtime`, which `/etc/localtime` points at, so programs without `TZ`, MacBox's Mac clock among them, show the time Mac OS showed. It is a fixed offset that does not follow daylight saving time; with an offset of 0 (Map never set, every emulator) it is UTC. `mac_gmt_offset=SECONDS` on the kernel command line overrides the booter's value. The 12-hour clock omits AM/PM to fit the menu bar. |
| Keyboard | Key repeat rate and delay until repeat | Sets the kernel repeat of every grabbed keyboard. Off drops repeats in the desktop. A MacBox's own Keyboard panel still controls repeat inside Mac OS. |
| Mouse | Tracking speed (Very slow to Fastest; Normal is one pixel per count), double-click speed | Tracking scales pointer motion in the desktop, Macs included. Double-click speed scales the 450 ms title-bar and 500 ms Finder intervals; `DESK_DOUBLE_CLICK_MS` still overrides it. |
| Labels | Color and name of each Finder label | The desktop's Label menu shows the names. Names cannot be empty. |
| Views | Text size, icon arrangement and grid, list view columns, folder sizes, disk info | Published for Finder. |
| Memory | Read-only: built-in memory, available, disk cache and swap from `/proc/meminfo` | Reopen to refresh. |

The following System 7.5 settings are not offered: system font size (the
desktop draws fixed bitmap fonts), insertion point blinking (native text
fields do not blink) and seconds in the menu bar clock (they do not fit
its width).

### Storage and clients

Settings live in `/var/lib/macbox-settings/UID-prefs`, written by the
desktop: one `key=value` per line. Unknown keys are ignored and missing or
out-of-range values take the default, so older and newer desktops can read
the file. `label.1` to `label.7` hold the label names (at most 15 bytes).
`desktop/src/prefs.h` names every key and its range.

Clients never read the file. After `DESK_WELCOME` and after every Save the
server sends `DESK_PREFS` (`struct desk_prefs` in `deskproto.h`): 64 small
value slots, the seven label names and a mask of changed groups. `deskc.c`
stores it in `desk_prefs` and recolours `C_SELECT`, `C_HILITE` and
`C_TITLE_LINE`. A client that sets `desk_appearance_events` also receives a
`DESK_EV_APPEARANCE` event (window 0, `code` = changed `DESK_PREFS_*`
groups) and should repaint. Use `prefs_label_name()`, `prefs_label_rgb()`,
`prefs_click_ms()` and the `P_*` slots instead of hard-coded values.

## Printers, Sharing and other panels

These panels follow the same **Cancel** and **Save** pattern. Escape
cancels. Settings go to the same `UID-prefs` file unless a row says
otherwise.

| Panel | Settings | Applies to |
|---|---|---|
| Energy Saver | Dim the screen after Never, 2, 5, 10, 20 or 60 minutes. Turn it off after Never, 5, 10, 20, 30 or 60 minutes (`dim`, `display.off`) | Any key or pointer movement restarts the timer. The click or key that wakes the screen does nothing else. Dimming darkens an 8-bit colour table. Off blacks it, or uses `FBIOBLANK` on screens without one (black pixels if that also fails, as on every macfb screen whose colour table Linux cannot set; an 8-bit one is repainted when it wakes). While the screen is off the desktop draws nothing, schedules no wake-ups and does not poll Mac windows, so idle costs nothing. A dim time at or after the off time is skipped. |
| Region | Date format (six styles such as `21 Dec 2026` or `2026-12-21`), 24-hour clock, decimal separator, digit grouping (`date.format`, `clock24`, `decimal`, `thousands`) | The desktop Clock and Finder's modified dates and sizes. The 24-hour clock is the same setting as in Date & Time. A sample shows the unsaved choices. The menu bar clock keeps its fixed width. |
| Apple Menu Options | Submenus on or off. Recent documents and applications: 0, 5, 10, 15, 20 or 30 each (`apple.submenus`, `recent.documents`, `recent.applications`) | With submenus on, the Apple menu shows **Recent Applications** and **Recent Documents** under Control Panels. A count of 0 hides its submenu. Finder records opened items as aliases in `~/.recent`, lists the applications among them in `~/.recent/.apps` and keeps only as many as the counts allow. It sends the lists to the desktop, which opens a pick through Finder. |
| Sharing | Computer name. Read-only service list: Remote login (SSH), Screen sharing, AppleTalk printers | Administrators set the name: 1 to 63 letters, digits and hyphens, with no hyphen at either end. The desktop calls `sethostname` and writes `/etc/hostname`, which `rcS` reads at boot. **Remote Access...** and **Printers...** open those panels. |
| Printers | The **Show** menu picks Printers, PDF Printer or Print Queue | See below. |

Sound also has an **Alert sound** menu: Simple Beep, Chime, Click,
Droplet or Two Tone (`alert`). The sounds are generated with integer
arithmetic at 22,050 Hz and play as you choose them. Desktop alerts do not
play them yet.

### Printers

**Printers** lists `/etc/macprint/printers.conf` (see
[the printing spec](printing-spec.md)) with a dot beside the default.
Administrators can make another printer the default, remove one (the PDF
printer stays) and set the AppleTalk name that the Chooser shows. They can
also add a network printer by name, kind (IPP, Socket or LPD) and address:

* IPP: `ipp://host[:port][/path]` or `ipps://...`
* Socket: `host:port`
* LPD: `lpd://host[:port]/queue`

Names and addresses are checked as you add them and again by the desktop
before it writes the file. Host names may use only letters, digits, dots
and hyphens. AppleTalk names are at most 32 characters without
`: @ = ~ " \ #`. If the file does not parse, the list is read-only and
the panel names the bad line. Other users can see the list but not
change it.

**PDF Printer** sets the folder for your PDFs (an absolute path, default
`~/Documents/Printed`) and whether to open each PDF when it is done. It
is saved as `~/.macprint` (`pdf_folder PATH`, `open_pdf 0|1`). Lines the
panel does not know are kept. Save creates the folder if it changed.

**Print Queue** asks `macprintd` on `/run/macprint/socket` for its jobs
when the page opens and when you click **Refresh**. It shows **Print
service not running** when the socket is missing. **Cancel Job** sends
`CNCL` for the selected job. The service decides whose jobs you may
cancel by the connection's credentials.

### Privileged changes

The desktop server runs as root, as for Date & Time. It accepts the
computer name and `printers.conf` only from a session whose user is
root or in group `admin` (80). It validates them again itself and writes
`printers.conf` in canonical form to a temporary file before renaming it.
`/etc/macprint` must be root-owned and not writable by group or others.
Files in your home folder, and the connection to `macprintd`, are made
by a child process running as you.

The pure parser and checks are in `desktop/src/printconf.c`, tested by
`make -C desktop test` (`test_printconf`). `test_render` covers the panels.
`tools/desktop/control-panels-test.py` runs them under QEMU.

## Dock

Open **Apple menu > Control Panels > Dock**, select a visibility option
and click **Save**. The change applies immediately and is saved for your
account.

- **Hide only when a window overlaps the Dock** is the default. The Dock
  stays visible until a window covers at least a third of its height. A
  window edge that only grazes the Dock leaves it in place. Moving the
  window away reveals the Dock again. Windows beside the Dock can still
  use the bottom edge.
- **Hide when any window is open** hides the Dock whenever a window is
  open. The Dock returns when you minimize or close the last window on
  the current Space.
- **Always show the Dock** turns off automatic hiding on the desktop.
  Fullscreen Macs and Mission Control still use the entire display.
- **Turn off the Dock** removes it. Windows zoom to the full screen, and
  the desktop does no Dock drawing or hit testing, which helps small
  screens and slow Macs. A Mac that is starting shows the progress dialog
  at the bottom of the screen instead of a bouncing Dock icon. Minimized
  windows go to the Application menu at the right of the menu bar, which
  lists them. Open applications from the Finder or the Apple menu.

Move the pointer to the bottom edge to reveal a hidden Dock. Press **F12**
or **Command-Option-D** to toggle between always visible and the last
hiding mode for this session. These shortcuts leave the saved choice
intact, and do nothing while the Dock is turned off.

## Mission Control

Open **Apple menu > Control Panels > Mission Control**. Choose **Save**, then
press **F9** to try the changes. Each user has separate settings. Choose
**Defaults** and then **Save** to restore Automatic, Normal and 512 KB.

- **Animation** determines how previews move. Automatic follows the desktop
  profile. The low-overhead Quadra profile uses Bounding boxes. Choose
  Window images for animated previews or Instant to skip transitions.
- **Speed** offers Fast, Normal and Slow. Instant ignores speed.
- **Preview cache** limits the RAM used for scaled window images while
  Mission Control is open. Choose Off, 128 KB, 256 KB, 512 KB, 1 MB or
  2 MB. Images that do not fit are drawn directly. Closing Mission Control
  frees the cache.

## Sound

### Quadra speaker (experimental)

On the Quadra 610 and 800, the desktop can play mixed MacBox audio
through the built-in sound chip. Open Apple menu > Control Panels >
Sound, check for **Quadra speaker**, clear Mute and click **Test Sound**.
Expect a short 440 Hz tone. The output label indicates that the desktop
opened the device. It cannot confirm that the physical speaker works.

The root desktop writes 368-byte blocks of unsigned mono audio at
22,050 Hz to `/dev/quadra-pcm`. The driver mirrors samples to both
channels and feeds the FIFOs on timer ticks. This output path supports
neither physical microphone capture nor direct Mac application register
access. The `copland-audio` boot option selects the QEMU bridge instead.

### Machines without sound output

Every other Mac, including every 68030, has no Linux sound driver, and the
Sound panel says **No audio output**. The desktop then tells each Mac
window, in its DESK_WELCOME message, that no sound is played. MacBox
installs no Mac sound driver, as with `nosound`, so the Mac's Sound
Manager does not mix sound that nobody hears. The log says "the desktop
has no sound output: Mac sound is off". Mac sound input goes too; on such
a machine it could only record the desktop's test tone. For a comparison,
`MACBOX_SOUND_ANYWAY=1` keeps the driver.

Each stage keeps sound going through short delays. Each has its own off
switch for comparisons on the hardware:

- **MacBox.** The Mac's Sound Manager is pulled from its 60 Hz
  interrupt. While a sound plays, an idle Mac waits for the next tick
  instead of sleeping a fixed 10 ms (about 20 ms on this kernel), which
  let ticks merge and lost about ten blocks a second. Blocks follow the
  sample clock (59.92 a second), not the tick (60.15). After a late
  interrupt the owed blocks, at most three, are made at once; an empty
  pull ends them, so a channel held open in silence (HyperCard keeps one)
  costs one mixer call per interrupt.
  `MACBOX_SOUND_WAIT=0` or `/etc/macbox/no-sound-wait` turns the wait
  off. With the tick signal the tick's own signal ends the wait; with
  `/etc/macbox/no-tick-signal` the tick thread wakes it, as before.
  `MACBOX_AUDIO_PACE=0` or `/etc/macbox/no-audio-pace` returns to
  one block per interrupt. Both are read when the Mac starts.
- **Desktop.** After a pause the first block waits up to 20 ms for a
  second, and both are written back to back. A block that is due is
  mixed before the screen is composited as well as after.
  `/etc/desk/no-sound-prefill` turns both off within a second.
- **Driver.** The driver estimates how much the chip's FIFO holds, from
  the time since the last run, and tops it up to `lead_samples` (768,
  35 ms) on every timer run. A late run or a late block then costs
  latency instead of a gap. Playback starts with two blocks queued.
  When the queue runs dry, the last sample is held. The chip stops only
  after 300 ms without sound, so short pauses do not pop. Total output
  latency is about 50 to 70 ms. As root,
  `echo 0 > /sys/module/quadra_pcm/parameters/feed_mode` restores the
  older feed from the next start of playback. `lead_samples` takes
  368 to 960.

To find where choppy sound loses samples, play a sustained sound and
read three sets of counters twice, a known time apart. All count from
start and wrap at 2^32, so subtract the readings.

- **MacBox** (`kill -USR2 PID`, the line `sound:` in
  `/var/log/macbox.log`): `pulls` are 60 Hz interrupts while a source
  plays. `late` counts interrupts more than 1.5 periods after the last,
  `missed blocks` the periods they skipped, `max gap` the worst gap. With
  pacing on, those blocks are still made afterwards: `pace extra` counts
  blocks beyond one at an interrupt, `skipped` interrupts that owed none
  (about one every 4.3 s), `debt dropped` frames forgiven after a stall
  longer than 50 ms. `empty` and `partial` are pulls that produced no or
  fewer than 368 frames. `sent` blocks reached the desktop socket,
  `refused` did not. `sound wait` counts waits for the next tick,
  `timeouts` waits that hit the 33 ms failsafe, and `ready` waits ended at
  once by a pending interrupt.
- **Desktop** (`kill -USR1 $(pidof desk)`, the line `sound:` in
  `desk.log`): `mixed` guest blocks, `dropped (queue full)` blocks
  arriving while a Mac already had three queued, `gaps` mixer ticks
  without a block right after one with a block, `late ticks` more than
  17 ms behind the sample clock (`max` the worst), `resyncs` clock resets
  after 50 ms behind. `written` and `refused` are blocks the driver took
  or refused with EAGAIN.
- **Driver** (`grep . /sys/module/quadra_pcm/parameters/*`): `ticks`
  timer runs while playing, `late_ticks` and `lost_jiffies` runs that
  came more than one jiffy late, `starved_ticks` and `short_samples`
  runs that found too few samples queued (each stream end counts once),
  `rejected` full-queue writes, `max_queued` the deepest queue. With
  `feed_mode` 1, `padded_samples` counts held samples written because
  the queue ran dry, and `half_empty` and `empty_seen` count runs that
  found the FIFO had fallen below half or run empty. `full_seen` counts
  runs that found it full. Those three read the FIFO status register as
  MAME models it, which is unverified on a real EASC.

Late MacBox pulls with few desktop gaps point at the Mac thread,
desktop late ticks at desk, and driver late ticks at the kernel timer.

After building an HDA, run
`python3 tools/desktop/quadra-sound-test.py PATH/HD30_512.hda` with
the matching `build.log` beside it and matching kernel in `out/vmlinux`.
The test uses a disk overlay and QEMU WAV capture.

### QEMU host bridge

On macOS, launch with `tools/appmacs/run-across-test.sh --interactive`.
The launcher builds a Core Audio helper with clang and connects QEMU to
its private Unix socket using user networking. The title ends in Audio
when this route is configured. Set `COPLAND_AUDIO=0` to skip it.

In Linux Finder, choose Apple menu > Control Panels > Sound. Use Test
Sound to check the default host output. Volume and mute apply to the
mixed output of all desktop MacBoxes. Choose an input source.

- **Off** starts each session with silence.
- **Test tone** feeds a generated 440 Hz signal to a recording app
  without using the microphone.
- **Microphone** requires approval in the host session and macOS
  microphone access. Wait for the panel to confirm the selection.
  If denied, check the host's microphone permissions and restart the
  session. The helper opens the device only on a recording request.
  Only the front MacBox receives input. Switching away substitutes
  silence. Select Off to disable input for the session.

Close the panel and open SimpleText. Choose Sound > Record, press the
round Record button, then Stop, Play and Save. Sound > Play plays the
recording attached to the document. Save the document to keep changes.

The shared format is 22,050 Hz, unsigned 8-bit mono. The desktop mixes
short queues, applies gain and clips output at the sample limits. It
does not change the host's system volume. The host helper uses the default
macOS input and output devices. This bridge does not drive physical
68k audio hardware or Snow. The microphone setting applies to the whole
foreground MacBox, including applications sharing that Mac.

To test a prepared Finder disk pair without accessing audio hardware,
run `python3 tools/desktop/sound-test.py CONSOLE.dsk APPS.dsk`. The test
supplies a synthetic 550 Hz microphone stream on a private socket and
checks the frequency after recording, stopping, saving and playing.

## Automatic memory

MacBox Settings shows the next launch size. Per-app settings take
precedence over system defaults. With both on automatic, Finder reads the
application's classic `SIZE` resource as the desktop user. It uses the
original preferred and minimum byte counts from ID −1 and applies Finder's
overrides from IDs 0 and 1 respectively. Each is rounded up to whole MiB.
Unix applications use the adjacent `.rsrc` fork. Profiles with a
`#@creator` tag use the corresponding application on the read-only HFS
source volume in the Finder demo. A shared Mac already has its RAM assigned.

Automatic sizing adds 4 MiB for System 7 and extensions, or 1 MiB for an
experimental minimal system. These are estimates. Photoshop 3.0.4 on the
test disk requests 6,000 KiB with a 5 MiB minimum, so the default private
MacBox gets 10 MiB. The automatic budget per guest is half of Linux-visible
physical memory, up to 128 MiB. If necessary the app partition can shrink
to its minimum. If even that will not fit, the launcher reports the minimum
needed. Other running guests and Linux also need memory.

When resources are absent or unusable, including shortcuts to apps inside
private installer disks, automatic sizing uses the profile or 48 MiB for
imports, capped at 4 MiB through 24 MiB of physical RAM, 6 through 40,
8 through 64 and 16 through 128. On machines with up to 24 MiB, the desktop
defers console startup unless booted with `showmac`, gives the console
4 MiB and keeps the desktop's color depth. Choosing 256 colors explicitly
reduces the guest framebuffer size on higher-depth displays.

## Component sets

Build a frozen disk from your own System 7.5.3 image on a host with hfsutils.

```sh
tools/appmacs/mkappdisk.sh --set minimal images/system753.dsk out/tiny.dsk ':Apple Extras:SimpleText'
```

In the root-owned SimpleText profile, point `disk` at the installed copy
of that image, add `#@set minimal` and set `ramsize 2` for the experimental
2 MB configuration. Only minimal profiles allow 2 or 3 MB in Get Info.
This budget includes the application. Test a real workload before relying
on it. Other profiles and the system-wide setting start at 4 MB.

These sets trim a disk you supply. The disks from `build753.sh` start
from Apple's Minimal System and add components back. See
[Component sets](system753.md#component-sets) for what each role holds.

The default `full` keeps the source configuration. On the supplied disk
`minimal` moves active extensions, control panels and startup items into
disabled folders. `network` retains MacTCP, and `printing` retains ImageWriter.
Use the corresponding `#@set` tag and disk in each profile. These sets
do not configure Linux connectivity or printer hardware. Each app, user,
depth, RAM size and set has its own desktop snapshot, built on first use or [prepared while idle](snapshots.md#preparing-desktop-apps-before-first-use).
Apps can share a frozen base disk. Independent processes still use separate
guest RAM. Use `macbox-app --forget APP` when replacing the underlying image.

After building Linux, run `tools/appmacs/run-low-memory-test.sh` for
a 20 MB QEMU test with a disk-backed root, minimal SimpleText snapshot,
shared Finder launch and document reopen. Screenshots are in
`out/low-private` and `out/low-shared`.

## Future scope

| Setting | Owner | MacBox choice | When applied |
| --- | --- | --- | --- |
| Wi-Fi, routes, DNS, physical display, clock | Linux system | No direct hardware edits | Live where supported |
| Keyboard, mouse, sound volume | Linux desktop | Layout, speed or lower volume where the device bridge supports it | Live where supported |
| Screen depth, virtual screen dimensions | Desktop defaults | Supported values for the guest | Next launch |
| System version, ROM, RAM | Trusted environment profile | Compatible profile and bounded RAM | Next launch |
| Extensions of a private installation | The user's private System Folder | [Startup extensions](#startup-extensions) | Next launch |
| Network, sound, clipboard, shared folders | Linux permissions | Deny or narrow the allowed access | Before granting access |
| Preferences specific to a classic extension | Guest System Folder | Private guest preferences | As required by Mac OS |
