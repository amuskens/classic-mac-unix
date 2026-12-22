# Remote Toolbox: Linux programs with a Mac OS user interface

Linux programs can use the Mac OS Toolbox inside macbox for their user
interface. The real Dialog Manager draws an alert, a text prompt, a simple
form or a Standard File dialog on the Mac desktop, and the answer comes back
to the Linux program. Linux and Mac OS also share one clipboard. This is what
A/UX's "CommandShell + Toolbox" and Mac OS X's `osascript -e 'display dialog'`
/ `pbcopy` / `pbpaste` give a Unix user.

The other direction, Mac applications using the desktop's Open and Save
dialogs, is docs/native-file-dialogs.md.

Phase 1 (this document, implemented) is a set of shell tools. Phase 2
(design only, at the end) is Linux programs that own Mac windows.

## Pieces

| piece | where | what |
|---|---|---|
| protocol | `macbox/rtb_proto.h` | frame layout, types, fields, status codes, driver calls. One header for all three programs |
| charset | `macbox/rtb_charset.h` | MacRoman <-> UTF-8, CR <-> LF (unit test: `tools/toolbox/test_rtb.c`) |
| server + driver + clipboard | `macbox/basilisk/rtb_macbox.cpp` | in macbox: the Unix socket, the `.LinuxToolbox` Mac driver (EMUL_OPs `0x71E8`-`0x71EC`), the shared clipboard (Basilisk's `clip.h`, replaces `clip_dummy`) |
| Linux tools | `macbox/mactool.c` -> `/usr/bin/mactool`, linked as `macalert macask macdialog macfile maccopy macpaste` | static m68k binary, ~520 KB |
| Mac agent | `tools/toolbox/` -> "Linux Toolbox" (APPL/`LTBX`) in `System Folder:Startup Items` | Retro68 application, 59 KB, 128 KB partition |

Build and install the agent into a disk image the same way as Linux
Terminal: `tools/toolbox/build.sh`, then `scripts/install-mac-apps.sh`
(the run-desktop overlay) or `scripts/install-mac-apps.sh IMAGE.dsk`.

```
Linux program ──unix socket──▶ macbox server thread ──queue──▶ .LinuxToolbox driver
 (macalert ...)  SO_PEERCRED     (UTF-8 -> MacRoman,             ▲ Status 301 "next"  (polled)
                 0600 socket      checks every field)            │ Control 310 "reply"
                                                                 │
                                          Linux Toolbox (Mac app, background)
                                          comes to the front, Dialog Manager /
                                          Standard File, goes back
```

## Using the tools

```
macalert [-i INFO] [-b BUTTON]... [--default B] [--cancel B]
         [--icon note|caution|stop|none] [-t SECS] [-p] MESSAGE
macask   [-d DEFAULT] [-b BUTTON]... [-t SECS] PROMPT        # prints the text
macdialog [--title T] [--text TEXT] [--field NAME=LABEL[=DEFAULT]]
         [--check NAME=LABEL[=1]] [-b BUTTON]... [-t SECS] [--shell]
macfile open [--type TYPE]... [--dir DIR] [--mac]            # prints a Linux path
macfile save [--name NAME] [--prompt TEXT] [--dir DIR] [--mac]
maccopy [--desk|--mac] [TEXT...]   # no TEXT: copies standard input
macpaste [--desk|--mac]            # prints the clipboard's text
mactool apple Calculator # open an installed Apple Menu Item via Finder
mactool ping             # is macbox / the agent there?
```

* **Buttons** are laid out Mac-style from the right in the order given: the
  first is the default (bold outline, Return/Enter). `--cancel` names the one
  for Esc and Command-period (`macask`/`macdialog` default to OK + Cancel,
  Cancel being the cancel button). `--default`/`--cancel` take a title or a
  1-based number.
* **Exit status** is the 0-based index of the clicked button, so the default
  button is success: `macalert -b Delete -b Cancel "Delete it?" && rm f`.
  Other codes: 1 macpaste with no text / Cancel in macfile; 2 macfile chose a
  file outside the shared folder; 64 usage; 65 too large; 69 macbox or its
  agent not running; 70 protocol error; 71 Mac error; 75 busy; 77 not
  allowed; 124 `--timeout` ran out; 125 cancelled (the agent quit).
* `-p` prints the title of the clicked button (to stderr for macask and
  macdialog, whose stdout carries the values).
* **macdialog** prints `NAME=value` per field/checkbox (checkboxes `1`/`0`),
  in order; `--shell` quotes the values for `eval "$(macdialog ...)"`.
* **macfile** starts in the folder shared with the Mac (the "Unix" volume,
  `extfs` in `/etc/macbox/prefs`, `~/Mac` (`/home/mac/Mac`) by default
  since the sandbox review; it was the whole home) or in `--dir`,
  which must be inside it. It prints the Linux path. A file on another Mac
  volume has no Linux path: exit 2 and the Mac path on stderr, or with
  `--mac` the Mac path (`Volume:Folder:File`, UTF-8) on stdout and exit 0.
* Text is UTF-8 on the Linux side. Characters with no MacRoman equivalent
  (CJK, emoji, ...) become `?`. Edit-field values are at most 255 bytes of
  MacRoman (a Dialog Manager limit), messages 2048, button titles 63.
* Killing the Linux program (Ctrl-C) closes its dialog on the Mac.

Scripts find the box through `$MACBOX_TOOLBOX` (`off`: none), or
`/run/macbox/<uid>/$MACBOX_INSTANCE/toolbox`, or else the only one of the
user's Macs that runs (with several and no `MACBOX_INSTANCE`, the console
Mac `main`). Each Mac has its own socket, `/run/macbox/<uid>/<instance>/toolbox`
(the console Mac's instance is `main`; `macbox-run NAME` Macs are `NAME`).
In a Mac's Linux Terminal both variables name that Mac. macbox reads
`MACBOX_TOOLBOX` too; `off` turns the feature off.

## Clipboard

* **Mac -> Linux.** Basilisk's ROM patch routes every `PutScrap` to macbox;
  macbox keeps the last `TEXT` (up to 256 KB). A `ZeroScrap` followed by a
  non-text `PutScrap` (for example a picture) clears it, so `macpaste` never
  prints stale text after a picture was copied.
* **Linux -> Mac.** `maccopy` stores the text in macbox; the next
  `GetScrap` by any Mac application first gets it put into the scrap
  (`ZeroScrap` + `PutScrap`, as Basilisk's `clip_unix.cpp` does).
* **Scrap coordination with the agent.** System 7 hands the scrap from one
  application to the next only when the front application changes (the
  resume event's "convert clipboard" flag). An application that is already
  in front would keep pasting its old private scrap, and one that copies
  into a private scrap only exports it when suspended. So while the agent
  runs, `maccopy` and `macpaste` go through it (`CLIP_SYNC`): it comes to
  the front (the old front application exports its scrap; macbox sees the
  `PutScrap`), reads the scrap (macbox's pending Linux text goes in) and
  gives the front back (the application imports it with its resume event).
  The menu bar flickers once. If the agent is busy with a dialog for more
  than 2 s, or not running, macbox answers from its own copy.
* **Taking the front.** `SetFrontProcess` in System 7 only asks for a
  switch. The switch happens when the front application next calls
  `WaitNextEvent` or `GetNextEvent`, and an application in a long
  computation (Speedometer's CPU test, for example) may not do that for many
  seconds. The agent waits 3 s at most for its resume event and then reads
  the scrap anyway, so its "give the front back" could reach the Process
  Manager while its own switch was still pending. Asking for the process
  that is already in front does nothing, so the late switch still happened
  and left the agent in front: the menu bar showed only its File menu and
  keys meant for the user's application went to it. The agent now remembers
  that it has given the front back. If its resume arrives after that, it
  gives the front back again at once (`tools/toolbox/front.h`). A suspend
  event before then, meaning the user picked another application, cancels
  that. `test_front.c` checks this against a model of the Process Manager.
* Line ends and characters are converted (CR <-> LF, MacRoman <-> UTF-8;
  MacRoman 0xDB is the currency sign of System 7's fonts, U+20AC is accepted
  for it).
* **The desktop's clipboard.** With the native desktop running, a Mac in a
  desktop window shares the desktop's session clipboard (`TEXT`, `styl`,
  `PICT`; docs/desktop.md, "Clipboard"): what Mac applications copy goes
  to the desktop while the Mac's window is in front, and the desktop's
  clipboard comes into the scrap when the user brings the window to the
  front (the same `CLIP_SYNC` with the agent). `maccopy` and `macpaste`
  then use the desktop's clipboard when neither `MACBOX_TOOLBOX` nor
  `MACBOX_INSTANCE` is set (so in a Mac's Linux Terminal they still reach
  that Mac); `--desk` forces the desktop's, `--mac` the Mac's own through
  the Remote Toolbox socket. The desktop holds at most 65,532 bytes:
  `maccopy --desk` of more exits 65; a refusal by the desktop exits 77
  (`EPERM`), 75 (too often) or 70. `macpaste --desk` prints the `TEXT`
  flavour and exits 1 without one.
* **PICT later.** The frame already carries a type (`RTB_F_CLIPTYPE`,
  only `'TEXT'` accepted today). PICT would be kept as bytes in macbox;
  `macpaste -t png` would convert with a small PICT decoder on the Linux side
  (opcodes 0x0098/0x009A PackBits pixmaps cover screenshots and most paint
  programs), and `maccopy -t png` would wrap an image as a PICT 2 with one
  `DirectBitsRect`. `styl` could map to/from RTF the same way.

## Protocol

All integers big-endian. One frame:

| offset | size | field |
|---|---|---|
| 0 | 4 | magic `'MTBX'` |
| 4 | 2 | version (1) |
| 6 | 2 | type |
| 8 | 4 | request id (the sender's; echoed in the reply) |
| 12 | 4 | status (replies; `RTB_E_*`, 0 = OK) |
| 16 | 4 | payload length |
| 20 | n | fields: `u16 tag, u16 len, len bytes`, repeatable, in order |

Types: `ALERT 1, ASK 2, DIALOG 3, FILE_OPEN 4, FILE_SAVE 5` (UI requests,
forwarded to the Mac agent), `CLIP_SYNC 6` and `OPEN_DOCS 7` (macbox to
agent only), `APPLE 8` (one NAME in the Apple Menu Items folder),
`CLIP_SET 32, CLIP_GET 33, PING 34` (answered by macbox), `REPLY 64`,
`CANCEL 65` (macbox -> agent). Tags below `0x40` are strings (UTF-8 on the
socket, MacRoman on the Mac side), the rest integers. The full list with
sizes is in `rtb_proto.h`.

* **Apple menu.** The agent resolves a single Mac filename of up to 31
  bytes in the system Apple Menu Items folder, rejecting NULs and colons.
  It sends an open-documents Apple event to Finder. Success means the
  event was sent. The Finder handles launching and resolving aliases.
  The Linux menu uses `mactool apple --mac` for raw MacRoman names.
* **Versioning.** A frame with another version gets `RTB_E_VERSION` and the
  connection is closed. New fields may be added within a version (unknown
  ones are refused by macbox, so a newer tool talking to an older macbox
  fails cleanly with `RTB_E_PROTO`).
* **Request ids.** The client chooses its id (mactool uses its pid). macbox
  gives each request its own internal id for the Mac side, so a client can
  neither guess nor answer someone else's request.
* **Async events.** The Mac agent cannot send anything unasked. The only
  unsolicited frame is `CANCEL` (macbox -> agent).
* **Cancellation.** If the client's connection closes, a queued request is
  dropped; one already shown is answered by a `CANCEL` frame that the agent
  sees within 10 ticks (it polls with "cancels only" while a dialog is up)
  and the dialog closes. `--timeout` is enforced by the agent
  (`RTB_E_TIMEOUT`); the client also gives up 120 s after it.
* **Limits.** Frame payload 256 KB (clipboard), UI payload 8 KB after
  conversion, message/info text 2048 bytes, labels and values 255, 4
  buttons, 12 dialog items, 4 file types, 32 path components of 31 bytes, 8
  queued UI requests, one in-flight request per connection, 8 connections.
* **Agent liveness.** The agent polls about 4 times a second; macbox calls
  it live if it polled within 5 s. A request waits up to 60 s for an agent
  to appear (boot), then fails with `RTB_E_NOAGENT` (exit 69).

### The driver (`.LinuxToolbox`)

Same stub as `.LinuxPTY` (Basilisk's `.Sony` pattern), installed after
Basilisk's drivers into the highest free unit-table entry. csParam offsets:

| call | code | in | out |
|---|---|---|---|
| Status | 300 version | | +10 `'LTB1'`, +14 protocol version, +16 max frame |
| Status | 301 next | +2 buf.l, +6 len.l, +14 flags.w (bit 0: cancels only) | +10 count.l (0: nothing) |
| Control | 310 reply | +2 buf.l, +6 len.l | |
| Control | 311 register / 312 goodbye | | |
| Control | 313 log | +2 buf.l, +6 len.l | a line in macbox's log (button positions; used by the QEMU test) |

Every call returns at once (the Mac must never block in host code). A reply
is copied out of Mac memory, checked and converted, and put in the client's
output buffer; a pipe wakes the server thread to send it.

## Security model

* **Who can talk to a box.** The socket is
  `/run/macbox/<uid>/<instance>/toolbox`, where `<uid>` is the user the box
  runs as (`--user`, docs/accounts.md) and `<instance>` the Mac's name: one
  socket per Mac (the sandbox's second review, E2: with one socket per user,
  a Linux Terminal shell of one Mac, which Mac code can drive, read and set
  another Mac's clipboard). macbox sets it up while it is still root
  (`MacboxSandboxInit`, before Landlock): both directories are opened one
  at a time without following links, made 0700 if missing, and handed to
  that user with `fchown` on the descriptor if root made them (or a
  root-owned one is left over); the socket is bound through the directory's
  descriptor (`/proc/self/fd/N/toolbox`), mode 0600 from the umask, and
  `fchownat`ed to the user without following links. A directory owned by
  anybody else, or a path that exists and is not a socket, turns the
  feature off; nothing is unlinked that is not a socket. Each connection is
  checked with `SO_PEERCRED`: only the box's user and root are served,
  everyone else is disconnected and logged. A peer in the Mac's own PID
  namespace (one of its own Linux Terminal shells) must also be in its own
  cgroup (`/proc/PID/cgroup` = `/macbox-<instance>`); a process of another
  Mac's box is refused ("refused a connection from another Mac's box").
  Other Macs' shells do not even see `/run/macbox`: their `/run` is a
  private, empty tmpfs with only their own Mac's folder in it
  (docs/sandbox.md 2.6). A process outside every box shows as pid 0 to the
  sandboxed macbox and is judged by its uid. The native desktop
  (`/run/desk/socket`) likewise refuses any peer in a `macbox-*` cgroup
  that is not root (macbox itself connects while still root). macbox does not take
  over a socket that another live macbox answers on (checked with a
  `connect` before `unlink`). While a client has replies it has not read,
  macbox reads nothing more from it, so a client cannot grow macbox's heap
  by pipelining requests; an allocation failure drops that client, not the
  Mac.
* **What the Mac side can do.** Nothing it was not asked. The agent can
  only answer requests Linux made, with a button index, values and path
  components. It cannot start Linux programs, read or write Linux files, or
  see other clients. The Linux path that `macfile` prints is built by macbox
  from the shared-folder root and the components, refusing `.`, `..` and
  NUL (a Mac file may well be called `..`); `/` in a Mac name is `:` on
  Linux, as ExtFS does it. A path through a symbolic link in the share is
  refused too (`RTB_E_NOTSHARED`, `macfile` exits 2, the log says "refused a
  Standard File path through a symbolic link in the share"): each component
  is looked up from the share folder macbox checked at start-up with
  `O_NOFOLLOW`; the last one may not exist yet (a Save dialog). Otherwise a
  Mac could hand a Linux program `~/Mac/notes.txt` while that name is a
  link to `~/.profile` (the sandbox's second review, E1; the Terminal
  shells can no longer make links in the share either).
  **mactool checks the path itself.** macbox's checks above run in the
  Mac's address space, so Mac code can skip them and send `macfile` any
  path at all (the sandbox's third review, R1: a forged reply made
  `macfile save` print `~/.profile`). The check that counts is in `mactool`,
  outside the box: macbox writes the shared folder's path to
  `SOCKET.share` next to its socket (`/run/macbox/UID/INSTANCE/toolbox.share`,
  one line, mode 0644) while it is still root and before any Mac code runs;
  the confined macbox has no rights in `/run`, so Mac code cannot change it.
  `mactool` prints a path only if it is that folder, `/`, then names that
  are not empty, `.` or `..`, without NUL or newline, every folder on the
  way opens with `O_NOFOLLOW` from the shared folder, and the last name is
  a plain file, a folder or does not exist yet (a Save dialog). Anything
  else exits 2 with `refusing the path the Mac returned (why)`. No record
  (no shared folder, or an older macbox) means no Linux paths. Test:
  `tools/toolbox/forge-test.py` (a fake, hostile macbox; 16 cases).
  Clipboard text from the Mac is only ever data.
  (Mac code in general can do anything macbox can, because they share an
  address space; that is the box boundary of `docs/macbox-design.md` §4,
  unchanged by this feature.)
* **Sizes and parsing.** Every frame from Linux is length-checked before it
  is buffered (256 KB) and every field before it is used; unknown types and
  fields are refused, integers must have their exact size. macbox rebuilds
  the frame the Mac sees, so the agent only parses frames macbox wrote (and
  still bounds-checks them). Replies from the Mac are copied out of Mac RAM
  only if the whole buffer lies inside it, then parsed the same way. A
  client that sends half a frame is dropped after 30 s. `mactool selftest`
  throws twelve kinds of malformed frames at macbox and checks the errors
  and that macbox still answers.
* **Denial of service** is limited to the user's own box: 8 connections, 8
  queued requests, one at a time per connection.

## Tests

`tools/toolbox/build.sh` runs the charset unit test and the front-switch
test (`test_front.c`) on the host.
`tools/toolbox/qemu-test.py --disk DISK` boots QEMU into the Mac desktop and
runs the end-to-end checks (ping, selftest, alert by keyboard and by mouse
click, macask with typed é and curly quotes, macdialog, macfile open/save,
cancel by killing the client, timeout, maccopy -> paste in Note Pad -> copy
-> macpaste). `tools/toolbox/make-test-disk.sh` makes its disk (a copy of
`images/system753.dsk` with Linux Toolbox and Note Pad in Startup Items).
Results: see "Status" below.

## Phase 2 (design only)

**Linux programs that own Mac windows.** A new request family on the same
socket, but connection-scoped and asynchronous:

* `WIN_NEW` (title, bounds, kind: document/dialog/palette) returns a window
  id that belongs to the connection; closing the connection disposes of all
  its windows. `WIN_SET` changes title/bounds/visibility; `WIN_DISPOSE`.
* Content is a list of controls and simple views, declarative, owned and
  drawn by the agent: button, checkbox, radio group, popup menu, static text,
  edit text (TextEdit, up to 32 KB), scrolling list (List Manager), progress
  bar, and a "canvas" that takes a PICT (QuickDraw recorded by macbox from a
  small drawing language) for anything else. `CTL_SET`/`CTL_GET` change and
  read values.
* Events go the other way as unsolicited `EVENT` frames on the connection
  (button hit, value changed, window closed, activate, key in a canvas).
  This needs one change to the channel: the agent gets a per-window event
  queue it pushes with a new Control call, and macbox routes those frames to
  the owning connection. Back-pressure: at most 64 queued events per
  connection, coalescing value changes.
* The agent becomes a real multi-window application in the background: its
  windows float in the Mac layer like any application's, and it switches to
  the front only on a click. A small C library (`librtb`) and a Python
  module would wrap the frames; `macdialog` would become one of its users.
* Menus: a Linux program can add a menu to the agent's menu bar while one
  of its windows is in front (`MENU_SET`), with item hits as events.

**A "Linux" control panel.** A cdev (or a 7.5-style control panel
application) that talks to macbox through the same driver with a separate
set of control-panel requests (`CP_GET/CP_SET`): the shared folder path
(read-only display), whether Remote Toolbox and the shared clipboard are on,
network state (read-only), macbox's memory and CPU use, and a "Restart
macbox" button. Anything that changes Linux configuration must be checked
by macbox against a fixed list of settings; the control panel never sends
paths or commands.

**Linux application stubs in the Finder and the Apple menu.** A Linux
desktop entry (`/usr/share/applications/*.desktop`-like, but a small
`/etc/macbox/apps/NAME` file with name, icon and command) becomes a tiny
Mac application file ("stub", creator `LXAP`) that macbox generates in the
shared folder or Apple Menu Items. Double-clicking it sends `APP_LAUNCH
NAME` through the driver; macbox looks NAME up in its own list and starts
that command as the box's user (with the terminal if it is a terminal
program, or with no terminal for programs that use the Remote Toolbox). The
Mac side never supplies a command line, only a name from macbox's list,
so the security model above holds. Dropping documents on a stub would pass
Linux paths of shared-folder files only.

## Status

Implemented: everything in Phase 1 above. Tested on QEMU q800 (128 MB,
System 7.5.3, host load around 40-60) with `tools/toolbox/qemu-test.py`:

| check | result |
|---|---|
| `mactool ping`, `mactool selftest` (12 malformed frames + truncated one), macbox alive after | pass |
| `macalert` with é and curly quotes in the info text; Return -> exit 0 | pass (screenshot 02) |
| `macalert -b Yes -b No -b Maybe`, pointer moved onto "No" through the QEMU monitor, click -> exit 1 | pass (03) |
| `macask`: typed `Caf` Option-e e ` ` Option-[ `Mac` Option-Shift-[ -> stdout bytes `43 61 66 c3 a9 20 e2 80 9c 4d 61 63 e2 80 9d 0a` ("Café “Mac”") | pass (04) |
| `macdialog` title, text, two fields, two checkboxes -> `user='anders' shell='/bin/sh' admin='0' ssh='1'` | pass (05) |
| `macfile open --dir /home/mac/Projects` -> `/home/mac/Projects/readme.txt`; `macfile save --name report.txt` -> `/home/mac/report.txt` (with the share at `~/Mac`: `/home/mac/Mac/...`, `out/rtb-f1`) | pass (06, 07) |
| Linux program killed while its alert is up -> the alert closes | pass (08, 09) |
| `macalert -t 4` -> exit 124 | pass |
| `maccopy` of "From Linux: café “double” ‘single’ naïve — done…", Command-V in Note Pad shows it | pass (11) |
| typed ö and ’ in Note Pad, Select All, Copy, `macpaste` -> the UTF-8 of both texts | pass (12) |
| `perm`: user `tester` -> `/run/macbox/0/toolbox` in its 0700 directory -> exit 77; directory 0755 and socket 0666 -> `SO_PEERCRED` disconnects it (exit 69, one "refused a connection from another user" line in the log); no socket -> exit 69 | pass |

Round 3 (accounts merged: macbox runs as `mac`, uid 501): the socket used
to be created as root in `/run/macbox/0`, so after the privilege drop the
user's tools found no socket and exited 69, and only root could use them.
Now the `perm` test checks, as the logged-in user, that
`/run/macbox/501` is `501:20 700` and the socket `501:20 600`, that root's
path is refused, and that `macask -p -t 3` exits 124 (it used to read past
the button array). With `--append rootshell` it also runs the other-user
checks against `/run/macbox/501`. Results: docs/integration-round3.md.

Runs before round 3 (screenshots, `serial.log` and `results.txt` under
`out/<run>/`, not committed):

* `rtb-qemu3`: this branch (main + Linux Terminal + this stream), main's
  kernel. All the checks above except `perm` pass.
* `rtb-int1` / `rtb-int2`: this branch merged with the integration branch
  (`worktree-wf_1288fd86-654-1` at 37190a9; the merge had no conflicts),
  integration kernel (patches 0001 and 0002, Mac personality). `rtb-int1`
  passed every check except `perm`, whose test was wrong at the time (the
  other user looked for its own `/run/macbox/1000`). `rtb-int2` reran
  `ping,perm` with the fixed test: all pass.
* `rtb-qemu4`: the same code on main's kernel failed. The agent stopped
  polling ("Mac agent not running" after 73 s) and the Mac clock in the
  menu bar stayed at the same minute from 73 s to 168 s: `Ticks` stopped.
  This looks like the main-kernel tick stall that the integration branch
  fixes, not a Remote Toolbox fault. It did not happen on the integration
  kernel.

Not done:

* masked password entry in `macask` (`RTB_F_PASSWORD` is reserved and
  refused);
* PICT / `styl` clipboard data for Linux (`maccopy`/`macpaste` handle
  text only; between Macs the desktop carries `styl` and `PICT`);
* edit-field values longer than 255 bytes (Dialog Manager `GetDialogItemText`);
* very long messages are clipped to about half the screen height, not
  scrolled;
* the "agent not running" path (requests fail after 60 s with exit 69) and
  the agent's Quit/goodbye path were not exercised by the test;
* runs on the LC II (10 MB) floor (MAME), on Snow or on real hardware:
  only QEMU q800 was tested. The kernel Mac personality was tested only in
  the merge with the integration branch (runs `rtb-int1`/`rtb-int2`);
* on main's kernel the test can fail when `Ticks` stalls (run `rtb-qemu4`). Memory cost:
  macbox +1 thread (64 KB stack) and small buffers; the agent's partition
  is 128 KB of Mac RAM; `mactool` is 520 KB on disk.
