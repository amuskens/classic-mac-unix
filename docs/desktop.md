# The native desktop: design and first prototype

See [Quadra optimization and PowerPC portability](desktop-portability.md) for the C reference build and fast-path tests.

A small, System 7-inspired desktop that Linux draws itself on the frame
buffer. It has three jobs:

1. a home for Linux programs with a Toolbox-like look (menus, windows,
   About This Computer, [Terminal](linux-apps.md), the
   [Expedition](expedition.md) web browser);
2. the compositor for several macbox instances: each Mac becomes a window;
3. the session: one desktop per logged-in user, as Mac OS X's WindowServer
   and loginwindow do.

Today the default boot still runs one Mac full screen (`macbox` on the kernel
command line, the console login). The desktop starts only with `desktop` on the
command line. With `desktop macbox` the Bluebox starts hidden at login and the
startup picture waits for it ("The Bluebox at login", below),
and every extra Mac started with `macbox-run NAME` gets a window of its own
(section 5, "Several Macs").

Code: `desktop/` (C, one static m68k binary), `macbox/basilisk/video_desk.cpp`
(the Mac-in-a-window backend), `rootfs/etc/init.d/S49desktop`,
`rootfs/etc/desk/session`, `rootfs/usr/bin/desk-macos`, `rootfs/usr/bin/deskstat`.

## Copland startup

The Linux Finder launcher uses `console=ttyS0 logo.nologo vt.global_cursor_default=0`
with `desktop`. This keeps kernel and service messages on serial. On the SE/30,
use `console=ttyS0,38400` as in [the Snow instructions](se30-boot.md).
The ROM and Penguin run before Linux takes control of the display.

At the start of services, `desk -B` draws the Copland emblem and wordmark.
The session keeps the picture until Finder paints, with an eight-second
fallback after the window manager starts. About This Computer uses the same
emblem in the desktop palette. For a diagnostic boot use
`console=tty0 console=ttyS0 desktop nosplash`.

### The Bluebox at login

When this Mac starts the Bluebox with the session, desk starts it itself
right after login (`desk-macos`, which runs `macbox-start` through doas)
and keeps the startup picture on the screen, with a panel under it, until
the Bluebox is ready for applications. Then the desktop opens. This
happens at every login: after the boot splash, after the first-password
step, after Log In or Switch User in the login window and on a
`nosplash` boot (there desk paints the picture itself). This
replaces the console login's `macbox-start` (`/etc/profile`), which now
only runs the Mac when the desktop did not start.

Which Macs do this (`bluebox_login_wanted`, `desktop/src/bluebox_pref.h`;
desk.log says which rule applied, "bluebox: starting it at login (...)" or
"bluebox: not started at login: ..."):

| Situation | At login |
|---|---|
| `macbox` on the kernel command line, 25 MB or more of MemTotal (Quadra, 32 MB IIci) | started, hidden; the picture waits |
| `macbox showmac` | started and shown, at any memory size |
| `macbox`, under 25 MB (16 MB IIcx, 20 MB) | not started: the Bluebox and app Macs do not fit at the same time (S05machine's "small" tier), so it starts from the Apple menu |
| no `macbox` word (an image made with `MAC_ON_DEMAND=1`) | not started: on demand |
| `/etc/desk/bluebox-login` says `on` | started, at any size that has a Bluebox at all |
| `/etc/desk/bluebox-login` says `off` | never started at login |
| 12 MB or less (`COPLAND_CONSOLE_RAM=0`), `copland.safe` | never |

The rule is the one `/etc/profile` used before, moved into desk;
`/etc/desk/bluebox-login` is root's file, one word.

**The steps come from macbox, not from a timer.** desk counts the start of
the supervisor and the Bluebox's window, then macbox's `DESK_LAUNCH`
messages for that window (`deskproto.h`): the ROM is done, the extensions
have loaded (the first process), the Finder is in front, the Finder is at
its event loop with its menu bar, and **ready**: the Linux Toolbox agent in
its Startup Items has registered, which is what an application in the
Bluebox needs (`desk-main`). "Ready" goes as soon as the agent registers,
whatever is in front. The Finder counts as running once it reached its
event loop in front, or once another application with a menu bar is in
front after it (a Startup Item that stays in front). macbox cannot tell
whether the disk has the agent (`scripts/install-mac-apps.sh` puts it on
make-hda's disks), so a disk without it counts as ready 20 of the Mac's
seconds after the Finder runs on a 68040, 60 on a 68020 or 68030
(`bluebox_second`, `macbox/basilisk/appmac_macbox.cpp`; macbox.log:
"Bluebox: the Finder is running", "Bluebox: ready for applications").
"Ready" is sent again each second until desk's socket takes it. Only the
window of the supervisor desk started counts: desk checks that the
window's client descends from it (`bluebox_descendant`, `server.c`). The bar is determinate, six
steps, and creeps towards the next step so that a slow one still moves.
Code: `desktop/src/bluebox_login.h` (state, text and drawing, host-tested
by `test_bluebox_login`), `wm.c` (the panel on the startup picture),
`server.c` (`bluebox_login`).

**It never locks anyone out.** The pointer works on the picture, and
**Skip** (or Escape, or Command-period) opens the desktop at once; the
Bluebox goes on starting, hidden. The wait also ends, with a note on the
desktop that says why, when:

- the supervisor exits before "ready" (macbox-start refused, too little
  free memory, the sandbox refused, or the Mac crashed too often: two
  crashes on a real Mac, `MACBOX_MAX_CRASHES`); see `/var/log/macbox.log`;
- no step comes for 2 minutes on a 68040 (`COPLAND_CPU=040`) or 4 minutes
  on any other Mac. The Bluebox goes on starting; once its window is up,
  Bluebox in the Apple menu shows it.

A Mac that crashes while it starts is started again by its supervisor; its
new window continues the same wait, and stays hidden. Once the wait is
over, a Bluebox that restarts comes back shown, as before.

After Switch User or Log Out, the next session waits up to 30 s for the
last session's Bluebox to shut down before it starts its own.

### Text console

The first thing rcS does is `desk console-font`. It gives the Linux text
console on tty1 the Mac's own fixed-width font and black text on white.

* **Font.** With the F1ACAD13 Quadra ROM at `/etc/macbox/ROM`, Monaco 9 is
  read from the ROM and loaded with `KDFONTOP`. The glyphs are 6 by 11 pixels,
  which gives 106 by 43 characters on a 640 by 480 screen instead of 80 by 30.
  The glyphs go in CP437 order, so the kernel's default Unicode map finds
  them. Accented letters come from Monaco. Box drawing, shades and block
  characters are drawn by `desktop/src/consolefont.c`, because Monaco lacks
  them. No font data is part of the build. Without a supported ROM the kernel
  font stays. Kernel messages from before rcS use the kernel font until the
  switch, then the whole screen is redrawn in Monaco.
* **Colours.** At 4 bits per pixel and up, the console palette of tty1 gets
  white for entry 0, the background, and black for entry 7, the text. The
  bright colours are darkened so they stay readable on white. Text already on
  the screen changes with the palette. Explicit black text (`ESC [30m`) is
  white and is not visible on the default background. At 1 and 2 bits per
  pixel fbcon ignores the palette, so the screen is shown in reverse video
  instead. A terminal reset (`reset`, `ESC c`) restores the kernel's colours
  until the next boot.
* `nomacfont` on the kernel command line keeps the kernel font and colours.

This needs `CONFIG_CONSOLE_TRANSLATIONS` (config/kernel.fragment). Without
it the console took each Unicode character below 256 as a glyph number and
dropped the rest, so é showed as Θ and box drawing showed nothing.

## 1. Constraints

The design is set by the smallest machine, the **LC II**: a 68030 at 16 MHz,
no FPU, 10 MB of RAM, V8 video with 256 KB of VRAM (512x384 at 8 bits, or
640x480 at 4 bits; 640x480x8 needs the 512 KB VRAM SIMM). The IIcx (NuBus
video card) and the Quadra 610 (DAFB, 640x480 or 832x624 at 8 bits) have
more room. The consequences:

* **No back buffer on 8-bit color hardware.** A full 8-bit 640x480 back buffer is 300 KB, 3% of the
  LC II's RAM, and copying it costs about as much as drawing. The desktop
  draws straight into the frame buffer, each pixel once (section 3).
* **Indexed native controls** use one palette. Compact Macs can dither to
  one bit. Direct-color screens retain a parallel RGB plane for Mac
  windows, so the desktop palette does not limit QuickDraw colors. It
  exists only while a Thousands or Millions Mac window does, at 2 bytes a
  pixel on a 16-bit screen (RGB555 as the Mac drew it) and 4 on a 24 or
  32-bit one: 3.8 MB at 1152x870 in Millions, none with no such Mac.
* **No floating point.** Everything is integer: clock hands use a 60-entry
  sine table.
* **Idle costs nothing.** A blocked `poll()` and no timers unless a window
  needs them. The 60 Hz world belongs to the Macs.
* **One copy of the program text.** The server and all clients are one
  static binary (busybox style), so the text pages are shared.

## 2. Architecture: server, library or hybrid

Three shapes were considered:

| | display server (X11, Wayland) | library (SVGAlib, DirectFB, classic Mac OS) | **hybrid (chosen)** |
|---|---|---|---|
| who touches the frame buffer | the server only | every program | the server only |
| who draws window contents | server (X11) or client (Wayland) | the program | the client, into its own buffer |
| a crashing program | loses its windows | can take the screen and input down | loses its windows |
| memory protection between programs | yes | no | yes |
| cost per program | a connection + a buffer | none | a connection + a buffer |
| menus, window frames, cursor | server or window manager | the library in each program | the server |

The library model is what the Toolbox was: every application links QuickDraw
and the Window Manager and draws to the screen itself. It is the cheapest, but
it is exactly what this project is moving away from: one bad program can
scribble over everything. A full X11-style server that renders on behalf of
clients needs a large drawing protocol and a lot of server code.

The hybrid keeps the Toolbox's split of work but puts a process boundary in
the right place:

* **The server (`desk`)** owns the frame buffer, the palette, the keyboard and
  mouse (evdev, grabbed). It draws the desktop pattern, the menu bar, menus,
  window frames and the cursor: the jobs of the Menu Manager and the Window
  Manager. It composites client windows from their buffers.
* **Clients** draw their window contents into a shared-memory buffer with a
  small drawing library (`gfx.c`, QuickDraw's job) and tell the server which
  rectangle changed. They get input events for their windows.
* **A Mac is a client** whose "drawing library" is QuickDraw itself, running
  inside macbox, drawing into the same kind of buffer.

This is close to how Mac OS X split the work (WindowServer composites, each
application draws into its own backing store), scaled down to a 16 MHz
machine.

## 3. Painting

The screen is painted in layers: the open menu, the menu bar, the windows
front to back, then the desktop pattern. To repaint a damaged rectangle the
server walks the layers front to back with a rectangle list: each layer draws
only into what is still uncovered and then subtracts itself (`paint()` in
`wm.c`). That is the classic Window Manager's visible-region scheme. Every
pixel is written once, nothing flickers, and no back buffer is needed. A
fall-back (painting back to front) exists for pathological fragmentation (more
than 256 rectangles), which has not occurred.

* **Damage.** A client sends `DESK_DAMAGE` with a rectangle in its window;
  the server repaints that rectangle of the screen, which copies only the
  visible parts of the window.
* **Moving windows** works as in System 7.5: a gray (dotted) outline of the
  window's outer frame follows the pointer, without a separate title bar
  line, and the window moves when the button is released (one repaint of
  the old and new rectangles). Live dragging would repaint the window and what
  it uncovers 20-60 times a second, which a 68030 cannot do at 640x480. The
  outline saves the pixels under it and is taken off and put back by any
  repaint underneath it.
* **Menus** are a layer like windows: opening one paints its box; closing it
  repaints what was under it from the windows' buffers. No "save bits behind".
* **The cursor** is a 12x16 software sprite with a saved background. Every
  drawing operation that overlaps it takes it off first and puts it back after
  (`screen_begin`/`screen_end`).
* **Palette.** One 256-entry palette for the whole screen, loaded once with
  `FBIOPUTCMAP`. It is the usual algorithmic layout (6x6x6 colour cube from
  white, ten-step red, green, blue and gray ramps, black last), which is also
  what classic Mac OS uses by default. Client buffers hold indices into it.

## 4. Protocol

`desktop/src/deskproto.h`. An `AF_UNIX` `SOCK_SEQPACKET` socket
(`/run/desk/socket`; `DESK_SOCKET` overrides): one message per packet, fixed
C structs, no parsing. The pixels never travel through the socket.

| client to server | | server to client | |
|---|---|---|---|
| `HELLO` name | | `WELCOME` screen size, depth, menu bar height | |
| `NEW_WINDOW` size, position, flags, title | | `WINDOW` id, stride, size **+ memfd** | or `ERROR` |
| `DAMAGE` window, rectangle | | `EVENT` mouse down/up/move, key, activate, deactivate, close | |
| `TITLE`, `DESTROY`, `SELECT` | | | |
| `PALETTE` window, first, count, RGB | | | |
| `CLIP_SET` flavours, `CLIP_GET`, `CLIP_WANT` | | `CLIP` generation, flavours | or `ERROR` |
| `SHAPE` rectangles, serial (app Macs) | | | |
| `SYNC_WANT` (app Macs) | | `SYNC` **+ memfd** of one page | |
| `MENU` window, one of its menus (native windows) | | | |

* **Buffers.** The server creates each window's buffer with
  `memfd_create(MFD_ALLOW_SEALING)`, sizes it, seals it against shrinking and
  growing, maps it read-only for itself and passes the descriptor with
  `SCM_RIGHTS`. The seal matters: a client that could shrink its buffer would
  make the server die of SIGBUS while compositing. Clients map it read/write
  and draw. A client can only reach its own buffers.
* **Window flags.** `DESK_WF_POLL`: the server looks for changes itself (a Mac
  never says where it drew). `DESK_WF_RAW`: input as raw evdev key codes and an
  absolute pointer position while the window is active, and no desktop cursor
  over it (the Mac draws its own). `DESK_WF_NOCLOSE`: no close box.
  `DESK_WF_TERMINAL` and `DESK_WF_BROWSER` put the window under the Dock's
  Terminal or Expedition tile, whatever its title. Each goes with
  `DESK_WF_ZOOM`, with or without `DESK_WF_GROW`, and nothing else: with
  any other flag the window is neither zoomable nor under the tile.
* **Input routing.** Keys go to the front window. A click in a background
  window only brings it forward (System 7's first click). A click in the front
  window's content goes to its client, with moves until the button is
  released. When a window loses the front, the server sends key-up and
  button-up for whatever it had sent down, so no key sticks in a Mac.
* **Close box** sends `EVENT CLOSE`; the client decides (a document could
  ask to save). The server's own windows (About, notes) close directly.
* **Native editing.** Call `desk_edit(window, mask)` after a change of focus,
  selection or undo history. Use the `DESK_EDIT_*` bits from `deskproto.h`.
  The helper sends a `DESK_EDIT` packet only when the mask changes. Each
  window starts with no editing actions. Handle the advertised commands
  as `DESK_EV_MENU` events and check that the selection is still valid.
  The server owns the labels, keyboard equivalents and target window.
  Clients can update only their own windows. The server checks for a
  nonempty TEXT flavour before dispatching Paste. A client must validate
  pasted input before replacing a selection.
* **Slow clients.** Events are sent non-blocking; if a client's socket buffer
  is full the event is dropped and counted (`deskstat -u` shows it), so a hung
  client never blocks the desktop.

## 5. A Mac in a window

`MACBOX_DESKTOP=/run/desk/socket` in macbox's environment selects
`video_desk.cpp` instead of the fbdev backend (a 10-line hook in
`video_fbdev.cpp`). macbox connects, asks for a `DESK_WF_POLL | DESK_WF_RAW |
DESK_WF_NOCLOSE` window and maps the memfd it gets. Basilisk's video driver
gets a mode at the selected depth whose frame buffer is that buffer, exactly as it gets
`/dev/fb0` in full-screen mode: QuickDraw draws straight into it and macbox
does no per-frame work at all. The depths below it go through a shadow
screen ([Lower screen depths](#lower-screen-depths)).

**Finding what changed.** QuickDraw writes directly to shared memory.
On a patched kernel, the server asks for the client's 4 KiB pages with
PMMU activity since the previous check. Both reads and writes count.
The kernel checks the shared mapping and the client's identity. The
server starts with a full refresh, then checks only visible parts of
those pages. Large updates and full-screen Macs can copy those spans
straight to 8-bit video memory when the palettes match. Small updates
usually compare against the current screen before copying.

A rotating sample checks for missed changes. If a clean poll turns up
new pixels, the server collects the page bits again and copies any pages
touched during the scan. Two unexplained discrepancies disable tracking
for that window. For a foreground Mac at least 320 pixels high, each
sample covers one quarter of the screen. The server checks tracked
changes across the entire visible area on every poll. The row scanner
also handles unsupported kernels, ambiguous mappings and the
**Displays** panel's manual fallback. It samples one row per band of
eight, rotating each poll. A differing row triggers a check of that band
and its neighbours. Very thin changes can take up to eight row polls.

During mouse motion the optional rotating sample can wait up to 250 ms
past its deadline. The server continues collecting reported changes.
On a long tracked update, the server checks for a waiting physical mouse
after copying groups of four pages. It saves the remaining page bits,
restores the cursor and lets the event loop dispatch input. The next
pass recomputes clipping before copying the rest, since a click can move
or close a window.

**Refresh rate.** Pointer motion requests a foreground check in 10 ms,
clicks and keys in 17 ms. A scan already in progress can delay these
requests. The target interval starts at 25 ms during interaction and
grows to 300 ms for a quiet tracked window (200 ms with the row scanner).
An isolated change up to 32 × 32 pixels, such as a blinking caret, can
keep the quiet interval. Consecutive changes restore the active rate.
When input interrupts a scan, the server counts all of its parts once.
It resumes the remaining work immediately after handling input. On
completion, it leaves at least 17 ms for the Mac to draw the next cursor.
With **Favor foreground**, that interval grows to half the cost of a
slow scan, up to 50 ms. Queued movement and keystrokes respect the
same minimum. Neither delays input delivery to the application.
Once scans have consumed 8 ms in a pass, the server checks for input
before starting another window. It resumes at the first deferred window.
Background windows have separate limits. See the [Phase 2 tests](phase2.md)
for measurements and the manual switch.

**Quiet front Mac.** The interval is never shorter than a budget of 1.5 to
2 times the window's poll cost. So on a slow machine desk takes a fixed
share of the CPU, whatever a poll costs. On the Snow SE/30 model it was
about 20% while Speedometer ran in a visible window, and Mac code got 9%
(`out/snow-bench/quiet-front/`). A faster or cheaper poll only means more
polls in the same share. macbox therefore tells desk when Mac OS is
computing: its tick thread sends `DESK_BUSY` 1 once the Mac has not
reached a task-level idle point (the SynchIdleTime EMUL_OP) for 30 ticks
(half a second), and the Mac thread sends 0 at the next idle point.
Only changes are sent. Start-up, before the first idle point, and the
idle waits do not count as busy. While the front Mac is busy, has had no
input for 2 s, and no mouse button is down, desk polls it every 25 poll
costs, kept between 1 and 2 s. It runs the rotating audit every 5 s
instead of every 300 ms. Several things return it to the usual schedule
at once:
- input (motion asks for a poll in 10 ms as before);
- the Mac's next idle point, so a finished computation shows at once;
- two complete polls in a row that each change a quarter of the window
  or more (video or animation in a loop that never idles).

A progress bar or counter in a busy Mac is updated once or twice a
second.

On the Snow SE/30 model (16 MB, CPU-only Speedometer 4.02, three tests
each, `out/snow-bench/quiet-front-impl/`), the CPU score with the window
visible went from 0.026 on main (0.025 with the switch off) to 0.038 to
0.039, +47%. desk's share went from 20.6% to 6.1%, and Mac code from 8.9%
to 13.2% of the cycles. Minimised, the score stayed at 0.046 to 0.047.
These figures are emulated time, not a measurement of a real SE/30. On
the Quadra the earlier runs put desk at about 15 polls a second during a
visible CPU test; the expected gain there is 6 to 9%, not measured yet
([test plan](quiet-front-test-plan.md)).

To turn this off, create `/etc/desk/no-quiet-front` or start desk
with `DESK_NO_QUIET_FRONT` set. desk reads the file at start and again, at
most once a second, when a Mac reports that it is busy, so the switch
applies from the next busy Mac without a restart. With `-v`, desk logs each
report (`mac TITLE: busy` and `idle again`).

**Unattended display share.** Quiet polling does not cover a Mac that
redraws much of its window without stopping. Speedometer's Graphics tests
are one example, a game or a movie another. Quiet polling ends after two
large changes in a row, and Speedometer also reaches an idle point between
tests. Such a Mac falls back to the usual budget. The interval starts a
poll cost after the start of the previous poll, so a budget of twice the
cost gives desk half the processor, and four times the cost (Favor
foreground) gives it a quarter. On the Quadra 610, desk took 33 to 40% in
the display part of a visible CPU test
(`out/quadra-overnight-2026-12-22/gap.md`). Once nobody has touched the
front Mac for 2 s and no button is down, desk now spaces its polls at
least 100 / *share* poll costs apart, so they take at most *share* percent
of the time. The default share is 20%. The interval never exceeds 1 s for
this reason, and input brings back the interactive rate at once. With a
40 ms poll the Mac is shown 5 times a second instead of 12 (Balanced) or
6 (Favor foreground).

Expected effect, from arithmetic only, not measured: if desk takes the
33 to 40% seen in the CPU test, a visible Graphics test gets about 0.72
of the processor instead of 0.57. That would take it from 0.49 to about
0.58 to 0.62. If desk takes the 19 to 24% seen on Snow, the gain is at
most about 5%. `DESK_DISPLAY_SHARE=N` sets the share in percent (0 or
100 turns it off). `/etc/desk/no-display-share` turns it off. desk reads
both at the same times as the quiet front switch.

**Changed rectangles.** A poll used to present the bounding rectangle of
everything it changed. On a screen that desk keeps in a shadow (1, 2 and
4 bits, such as the SE/30's) presenting converts every pixel of that
rectangle, so two small changes far apart made desk convert all the
unchanged rows between them. In Snow one poll changed 6,096 pixels and
presented 90,916. Spacing polls further apart, as the display share does,
gathers changes from more places and makes this worse. A poll now keeps up
to six rectangles (`note_change` in `wm.c`): each changed row joins the
rectangle it extends with at most 2,048 pixels of unchanged area, or
starts a new one, and each is presented on its own. The large-change count
that ends quiet polling still uses the bounding rectangle, so when desk
polls is unchanged.

**Write-only copies.** On an 8-bit frame buffer the desktop draws into
video memory itself (`wm_direct_fb`). On the 68040 that memory is mapped
cache-inhibited and serialized, so each longword read costs a bus cycle,
about as much as a write. The comparing copy (`sync_row`) reads each
longword of a written page from video memory and writes the ones that
differ. For a page the Mac redrew completely, that is twice the traffic of
a plain write. For a page it did not change, it is the same traffic.
Before, a windowed Mac's pages went through the comparing copy unless a
quarter of the window or more had been written. Now they are written
blind whenever more pages were written than a change 32 rows tall can
touch: (32 × stride + 4095) / 4096 + 1 pages, which is 6 for a 640-pixel
Mac, so 7 pages or more are written blind. Smaller changes such as a caret or a blinking icon are still
compared, so their damage stays small and the interval can back off. The
four rows under the rounded corner are still compared, and so are the
rows the native arrow covers (it is hidden over the Mac's own content,
but it can reach in from the frame). Comparing them keeps the arrow's
saved background current.

Estimate for the Quadra 610, from a bus model, not measured. A longword
of video memory costs *T*, assumed to be 0.25 to 0.5 µs. A 640-pixel page
holds 1024 longwords. A fully redrawn page then costs 0.5 to 1 ms
compared and 0.25 to 0.5 ms written blind. A Graphics poll that collects
7 to 18 pages costs 3.5 to 18 ms before and 1.8 to 9 ms after, besides the
collection system call. Where the 65 ms floor sets the interval (a poll
under 13 ms), desk's share falls in proportion. Elsewhere the Mac is
shown more often within the same share. A host micro-benchmark cannot
show this, because a host has no uncached video memory.
`/etc/desk/no-write-only` or `DESK_NO_WRITE_ONLY` turns it off. Both
changes have a [test plan](visible-graphics-test-plan.md).

**Cache mode of the frame buffer (68040).** Whether the serialized,
cache-inhibited mapping costs more than the copying itself has not been
measured. The kernel parameter `m68k_fbcache=` (patch 0187, macfb only:
the Quadra's DAFB and QEMU's q800) chooses how user space maps video memory.
Each mode applies to desk, to a Mac drawing directly in its Space, and to
the Bluebox alike. The boot line `macfb: frame buffer mapped <mode>
for user space` names the mode in use:

| Value | Mapping | What it risks |
|---|---|---|
| `ser` (default) | cache-inhibited, serialized: every access is its own bus cycle and waits for the one before | nothing new. This is every earlier kernel |
| `nonser` | cache-inhibited, not serialized (as Amiga Zorro III frame buffers): the 040 runs on past a store | a card that relies on strict ordering of writes to video memory. DAFB's registers are not in video memory and are not part of this mapping |
| `wt` | cachable, write-through: reads can hit the data cache, every store still reaches video memory | stale lines: the kernel's own mapping (fbcon, the panic and power-off messages) is uncached and does not update the cache, so after the kernel writes video memory while desk runs, a comparing copy can read an old value and skip a store, leaving wrong pixels until that line leaves the 4 KB data cache or the area changes again. While desk (or a full-screen Mac) holds the console in graphics mode the kernel console does not draw, so the writers left are a `write()` to `/dev/fb0` and the console once desk has given it back. desk does not repaint by itself after either, and it grabs the keyboard, so Control-Alt-F*n* does not switch VTs under it. desk and every Mac stay coherent with each other, because the 040's caches are physically tagged |

Copyback is never offered, because the display controller reads memory and
not the cache. On a 68020/030 the parameter is ignored and logged. Any offset past the
video memory keeps the serialized mapping. `fbprobe` (run as root with desk stopped) prints nanoseconds
per longword for writes, reads, a 2 KB read that fits the data cache,
desk's comparing and write-only copies, and optionally MOVE16 (`-M`), each
next to the same loop on RAM. It then restores the rows it used. If all
three modes give the same figures, the bus mode is not the cost. The
measurement plan is in the [test plan](visible-graphics-test-plan.md#68040-cache-mode-of-the-frame-buffer).

**Minimising on a slow Mac.** Three things keep a minimise short where
the processor or the screen is slow
([figures](performance-030.md#the-minimised-start)):

- The screen is painted once. The Dock was painted twice before, and the
  zoom's first outline was drawn before the paint and taken off and put
  back twice during it. Now the zoom starts on the finished picture.
- The zoom is spaced by what its steps cost. desk times each step of the
  outlines with the clock and leaves four times that long before the
  next, so drawing takes a quarter of the processor at most; the frames
  in between are skipped and the zoom ends when it always did. When a
  second step would not fit at all, the zoom is one picture of its
  middle (three rectangles on the way from the window to the Dock) for
  the same 0.2 s. A fast display draws every frame as before; nothing
  depends on the model of Mac or the depth. `/etc/desk/no-zoom-pacing`
  or `DESK_NO_ZOOM_PACING` gives the old zoom and the old order.
- On a 1-bit screen, the copy to the frame buffer reuses the byte of a
  repeated group of eight pixels (a row of desktop pattern or of white
  repeats the same eight), instead of eight table lookups for every
  byte. `/etc/desk/no-present-runs` or `DESK_NO_PRESENT_RUNS` turns it
  off. This applies to every copy to a 1-bit screen, not only to a
  minimise.

desk also keeps the code that draws the screen in memory: `display.c`,
`wm.c` (with the Dock), `gfx.c` and `deskc.c` are linked between two
markers and locked with `mlock()` at start, within a budget of 1/64 of
the memory Linux has and at most 256 K (`src/pin.h`). Without swap, the
kernel otherwise drops code that has not run for a while when memory is
short, and a minimise after a long time in a full-screen Mac would read
it back from the disk in the middle of its repaint. On the Snow SE/30
bench that did not happen: the pages read back at a minimise were the
Finder's and libc's, none in the locked range, so there the pin costs
its memory and saves nothing
([figures](performance-030.md#the-minimised-start)). The pages are shared
with every client, which run the same file. `/etc/desk/no-pin` or
`DESK_NO_PIN` turns it off; desk logs what it locked (`pin:` in
`/run/desk/desk.log`).

**Screen size.** A Mac's screen size is fixed when it boots (Basilisk offers
the modes, the Mac chooses at startup and in the Monitors control panel). The
window is that size and cannot be resized; it is `MACBOX_DESKTOP_SIZE=WxH`,
else the `screen win/W/H` pref, else 512x384, at most what fits under the menu
bar. **Control–Command–F** toggles a dedicated [MacBox Space](#macbox-spaces).
The server keeps ownership of the framebuffer. A mode change inside
Monitors still cannot resize a running MacBox window.

**Palette.** When the Mac sets its colour table (Basilisk's `set_palette`),
macbox sends it as `DESK_PALETTE`. The server builds a 256-byte lookup table
(nearest desktop colour) and translates while copying. With the Mac's default
table the lookup table is the identity and the copy is a plain `memcpy`.
Programs that animate the palette (games, some screen savers) would lose that
effect; the alternative, kept for later, is the X11 approach: when the Mac
window is in front, load its palette into the hardware CLUT and let the rest
of the desktop be shown in the Mac's colours (the "palette flash" of
PseudoColor visuals).

### Lower screen depths

A real Quadra's built-in video has 1, 2, 4 and 8 bits per pixel. A Mac in
MacBox used to have only the depth of its window or frame buffer, so
Speedometer refused its Monochrome, 2-bit and 4-bit graphics tests and a
program that insists on black and white or 16 colours could not switch.
Both video drivers now also offer the indexed depths below their own at
the same size.

| Window or screen | Depths in Monitors |
| --- | --- |
| 8 bits (256 colours) | Black & White, 4, 16, 256 |
| 16 bits (Thousands) | Black & White, 4, 16, 256, Thousands |
| 32 bits (Millions) | Black & White, 4, 16, 256, Millions |

An 8-bit screen does not get Thousands. A frame buffer that is itself
below 8 bits, or an 8-bit one without a Linux palette driver
(docs/cards.md), keeps its one depth. So does a "Generic NuBus" card on a
kernel without patch 0040, which probably has none.

**How.** At the window's own depth nothing changed: QuickDraw draws into
the window and no MacBox code runs. At a lower depth QuickDraw draws into
a private shadow screen (`video_shadow.cpp`), allocated once when the Mac
starts, and a thread copies the rows that changed into the window. In an
8-bit window a shadow pixel becomes the same index number and the Mac's 2,
4 or 16 colours are the first entries of the window's palette, sent as
`DESK_PALETTE` like any other. In a 16- or 32-bit window MacBox converts
through the Mac's colour table, and a palette change repaints the window.
The server needs no change: it still sees 8-, 16- or 32-bit pixels. The
full-screen Mac works the same way on `/dev/fb0`.

On the full screen another process draws Linux's question before the first
Linux Terminal shell (docs/sandbox.md 2.6) and puts back what was under it.
MacBox copies the shadow screen once more before the question, stops the
thread while it is up, and copies the whole screen again afterwards.

**Cost.** The thread compares each row of the shadow with a copy
(`sync_row`, the same loop the server polls windows with) and expands only
the changed part of a changed row (`shadow_expand.h`, with a host test in
`make -C desktop test`). After a pass it sleeps nine times as long as the
pass took, so it uses at most a tenth of the processor, and it runs at most
30 passes a second (`MACBOX_SHADOW_HZ=1`..`60` in MacBox's environment
changes that; a low value keeps it out of a benchmark). While nothing
changes the interval grows to 250 ms. A key or a mouse movement brings the
full rate back at once. When the Mac leaves a lower depth MacBox logs what
the thread did:

```
macbox: shadow screen at 1 bpp: 740 passes in 49.6 s (69 found changes, 5323 rows written), 647 us per pass, 1.0% of the time
```

(QEMU, a 512×384 window. Not measured on a Quadra yet.) A pass that
writes every row of a Millions window took 0.7 to 2 ms at 512×384 and 2.6
to 4.2 ms at 800×600, also under QEMU, with a test build that logged it
(the guest's clock has 0.33 ms steps).

**Mode numbers.** The window's own depth is depth mode `0x80`, as it was
when it was the only mode, and the lower depths follow from `0x81`.
Display Preferences written by earlier versions and by
`scripts/mac-display-colors.py` name mode `0x80`, so existing disks start
at the same depth as before. Monitors lists the depths in the usual order.

**Starting depth.** A Mac in a framed window or on the full screen starts
at the depth chosen in Monitors, once Mac OS has saved it (it does so at
Restart or Shut Down). An app Mac in a desktop window, and a Mac being
prepared for a snapshot in one, start at the window's own depth: MacBox
sets it back when the Finder or the application first reaches idle. It
cannot tell a depth the System Folder saved from one the application set
before that moment, so both are set back. An app Mac on the full screen or
without a screen (`--headless`) is not set back.

**Snapshots.** No snapshot is taken at a lower depth. The Mac's screen
address would be the shadow screen's. The log says `snapshot postponed:
the Mac's screen is at 4 bpp, below its own depth` and the snapshot is
taken once Monitors is back at the window's depth.

A Mac that exists only to take its snapshot (the first start of an app
Mac) has nobody to set Monitors back, so it does not wait. In a desktop
window MacBox sets the depth back again and takes the snapshot at the next
idle point, also when the application lowered the depth after it started.
On the full screen and with `--headless`, or after three such corrections
that the application undid, the log says `no snapshot to ...: the Mac's
screen is at 4 bpp, below its own depth; continuing without it`. The Mac
then runs on as an ordinary app Mac, and the next launch boots from cold
again.

**Keyboard.** The Apple Extended Keyboard keypad always types digits in
native applications. Shift leaves its digits and operators unchanged.
Finder accepts keypad Enter wherever it accepts Return. Clear sends
Control-L in Terminal. It leaves the keypad in numeric mode.

MacBox converts evdev codes back to ADB with the same table in windowed
and full-screen modes (`keymap_adb.h`). Linux reports two Apple Enter
codes as `KEY_KPENTER`. The reverse map uses Extended Keyboard Enter
(`0x4c`) and preserves Return (`0x24`) and Clear (`0x47`) as distinct
keys. Rebuild the app snapshots with the matching MacBox executable
after a keymap change.

**Pointer.** The pointer is absolute. Over the Mac's content the desktop hides its cursor, since the
Mac draws one. An integrated Mac gets a pointer update when it activates
or a palette moves under a stationary mouse. This replaces the cursor
position stored in a snapshot. On exit the server parks the guest cursor
under the native end of the menu bar if it covers at least 16 pixels.
Further movement over Finder leaves the guest asleep until the pointer
returns. Drags still reach the window that received the press. On direct
video a palette refresh leaves the native arrow in place unless a
visible part of the window intersects it.

The server reads local input before client redraws and remote screen
updates. Between stages of the event loop it rechecks the input devices
when at least 4 ms have elapsed since the previous check. This interval
is a scheduling target. A slow operation can still delay a report.
It combines queued hover positions within a single device read,
clamping each at the screen edges. Keys, clicks, scrolling and tracked
gestures keep their order. As root, run `deskstat -u` to see the cumulative
mouse report count, counts delayed at least 17 and 50 ms, and the maximum
delay. A verbose server also records these figures when a polled window
closes. They measure time from a monotonic evdev timestamp to the server
read. They exclude remote motion, guest processing and display latency.

### App windows and the global menu bar

An app Mac has one shared screen aligned with the Linux desktop.
The Mac draws the interface using its own System file and ROM. Linux
composites the document frames, dialogs and menu rectangles directly
over its desktop. There is no outer frame around an app Mac. The Finder
Mac and ordinary `macbox-run` instances keep their full screens in windows.

* **Launch and quit.** `DESK_WF_APP` reserves an offscreen buffer. While
  the first launch takes its snapshot the previous window keeps focus.
  The [Opening dialog](#the-opening-dialog) says what is happening, and
  the Dock's icon bounces during boot, snapshot creation and restore.
  A cold app can publish a centered splash window with DESK_PREVIEW.
  The preview accepts no input. A local app or installer may enter a
  modal dialog before its first idle event. Copland enables input for
  the first centered window belonging to that local launch target.
  Warm restores skip the original splash. The
  clone publishes its first shape once the startup app has a menu bar
  and reaches an idle point. A concurrent cold launch uses the same
  readiness check. When both WindowList and MenuList disappear, desk
  withdraws the app before the guest finishes shutting down. Closing
  the last document alone leaves the app's menus available.
* **Geometry.** The macbox input thread samples the System 7 WindowList,
  each visible WindowRecord's structure region and the Menu Manager's
  MBSaveLoc stack. It sends a `DESK_SHAPE` packet only when the set
  changes, and the Mac thread sends one as soon as a window moves or
  closes (below). Each packet holds up to 32 rectangles in screen coordinates.
  The server clips every rectangle to the shared buffer and keeps
  the top 20 rows for the bar. Painting, polling and hit testing use the
  same visible areas. Transparent gaps expose the windows underneath.
* **Menus and input.** The focused application draws its menus on the
  left. Linux keeps the clock, expand button and application switcher
  together at the right. The press, drag and release go to the app for
  the whole guest menu gesture.
  QuickDraw handles window drags, resizing, document close boxes and
  save prompts. The app's windows move together in the desktop stacking
  order. Command-Tab switches between launches. Each launch has one
  clipboard connection.
* **Limits.** Windows use rectangular bounds. Unusual window definitions,
  custom popups outside WindowList and long menu bars on small displays
  may be clipped. The virtual screen is capped at 1280 by 1024. The
  integration was tested with System 7.5.3 and SimpleText. For a program
  that needs the whole guest desktop, boot with
  `MACBOX_DESKTOP_FRAMED=1` on the Linux kernel command line.

### The Opening dialog

Opening an application shows a small dialog at once, at the bottom
centre above the Dock's place: the application's icon, "Opening NAME",
what is happening now and a bar. It closes when the application's first
window appears. Opening an application that already shows a window
brings it forward with no dialog.

| Stage | Text | Bar | Who says it | Quadra 610 |
|---|---|---|---|---:|
| the click | Getting ready... | barber pole | the Finder (`DESK_LS_BEGIN`) | — |
| copying from another disk | Copying to the Mac disk (N KB)... | bytes | `desk stage-folder` | 3 to 19 s |
| starting MacBox | Starting the Mac... | barber pole | `desk-app`, `desk-local` | about 3 s |
| first launch: cold boot | Building snapshot (first launch only)... | 4 milestones, creeping | macbox | about 33 s |
| first launch: snapshot | Building snapshot: saving it for quicker launches... | pages | macbox | 9 s |
| restore | Restoring the snapshot... | barber pole | the window's flags | 5 s |
| cold boot (private Mac) | Starting Mac OS..., then Starting NAME... | 4 milestones, creeping | macbox | 14 to 36 s |

The Quadra figures are from earlier logs (SimpleText profile,
`out/quadra/card3`; Finder launches, [app-macs.md](app-macs.md#launch-times-on-the-quadra-610)),
not measured with the dialog.

The milestones are the ROM's driver install (`EMUL_OP_INSTALL_DRIVERS`),
the first process (`CurApName` set: the extensions have loaded), the
startup application in front, and the application running (menu bar and
an idle point). macbox checks them in its 1 Hz interrupt and stops after
the last. Between two milestones the bar creeps towards the next, halfway
in 6 s, and never reaches it. On a first launch the boot fills the first
four fifths of the bar and has a fifth step, the wait for the
application's idle point before the snapshot is written; the snapshot's
pages fill the last fifth. A restored Mac's milestones are ignored.

If the launch fails before the Mac starts, the dialog says why ("Could
not open NAME." and the last line of `desk-import`'s log) and stays until
OK. A Mac that ends early closes it, and `desk-app`'s alert names the
cause. A launch whose launcher has exited with no Mac left closes after
3 s; one with no Mac and no word for 60 s closes too.

The dialog costs nothing between its steps. Only the inside of the bar
is painted again: four times a second for the barber pole, at most
twice a second for a creeping bar and only when a pixel changes. A
message repaints only what changed. Its code is `launch_progress.h`
(state, text, drawing; no server state) and `wm.c`; the host test is
`test_launch_progress.c`, and `tools/desktop/launch-progress-test.py`
opens SimpleText from the Dock in QEMU (first launch, second launch, and
opening it while it runs, from the Dock and from the Finder).

**Protocol.** `DESK_LAUNCH` carries a `struct desk_launch`
([deskproto.h](../desktop/src/deskproto.h)). The Finder sends
`DESK_LS_BEGIN` from its desktop window with a new token, the
launcher's pid and the icon, and starts the launcher with
`DESK_LAUNCH=TOKEN` in its environment. The helpers report with that
token: `desk launch-progress copy|start|ready|end [DONE TOTAL]` and
`desk launch-progress fail [REASON]`. With no `DESK_LAUNCH` (Terminal) it
does nothing. A failure with a reason is answered: whether the dialog
shows it; if not, `desk-import` shows its note as before. A Mac sends its
stages with token 0 and its own window in the header. desk takes these
messages from the session's user and root only, a Mac's only for its own
starting app window, and never from a restricted client.

A Mac's window belongs to the launch of the same name, else to the
oldest announced launch still waiting for its Mac, else it starts a
launch of its own (a Mac started from Terminal). A first launch's
snapshot Mac exits after its snapshot; the launch then waits for the
clone that restores it.

### Window moves and closes

The Mac moves, closes, shows, hides and reorders its windows itself. Its
screen shows the result before the desktop has the new shape: inside
`MoveWindow` or `CloseWindow` the old place is already painted with the
Mac's desktop pattern. A poll in between copied those pixels inside the
old rectangle, so a strip of the System 7 desktop showed in the window
for a moment before it moved or went away. Copland Classic's app had the
same fault and has the same fix.

* **macbox** (`macbox/basilisk/wm_sync_macbox.cpp`) writes a stub for
  `MoveWindow`, `SizeWindow`, `ZoomWindow`, `ShowWindow`, `HideWindow`,
  `SelectWindow`, `BringToFront`, `SendBehind`, `CloseWindow` and
  `DisposeWindow` into the Toolbox trap table, once the Finder has been in
  front; `ShowHide` too where its entry is the routine's own (in System
  7.5.3 it is not, and the log says so). The stub runs an EMUL_OP ($71F8), the
  original call, then another ($71F9). The ROM's `DragWindow` calls
  `MoveWindow` through the trap table and the Finder's close box goes
  through `HideWindow` and `DisposeWindow`, so drags and closes are
  covered (seen in Copland Classic's engine with the same stubs and the
  Quadra ROM; the first calls of each are logged as `window sync:`).
* **The sync page.** An app Mac asks for it with `DESK_SYNC_WANT`; the
  server answers `DESK_SYNC` with a sealed one-page memfd, which it maps
  read-only and macbox read/write (`struct desk_wm_sync`). `busy` is set
  while the Mac is inside one of these calls. When the outermost call
  returns, the Mac thread sends the shape at once (the input thread does
  not sample during the call), writing its serial to `shape` first, and
  then clears `busy`.
* **An empty window list.** A call that empties the target's window list
  is often followed by the next window from a call that is not patched:
  an installer's `DisposeDialog` and then `GetNewDialog`, a splash screen
  that hands over to the main window, `HideWindow` and `ShowWindow` on an
  application's only window. So the empty shape still waits the usual 12
  ticks (60 for an installer) before it is sent, and meanwhile `busy` is
  `DESK_WM_GAP` (2): the desktop keeps the old window's pixels instead of
  showing its desktop, the dock and a focus change for a moment. The
  next window's shape, or the empty one after the wait, ends it.
* **Quitting.** An application that quits with windows open leaves them
  to `ExitToShell`. The Process Manager takes them down and the Mac
  paints its desktop where they were, and none of the calls above
  announces that. The empty shape came only after the 12-tick wait, and
  polls meanwhile showed pieces of the System 7 desktop inside the
  windows' old shape. `ExitToShell` is patched as well. Its stub runs
  one EMUL_OP and jumps to the original, which never returns. When the
  target application is in front and running, macbox sends the shape
  without its windows from the Mac thread before the original runs. The
  windows are still on the screen then. After that the quitting
  application's windows are not sent again, and there is no wait. If the
  socket is full, `busy` is `DESK_WM_GAP` until that shape has gone. The
  target's next idle point, at least 60 ticks later, ends this. The log
  says `calls ExitToShell; its windows leave the desktop now`.
* **The desktop** (`wm_app_hold` in `wm.c`) does not poll an app Mac's
  window while `busy` is set or its last `DESK_SHAPE` has another serial
  than `shape`; it looks again 10 ms later. The shape's own repaint then
  shows the old place as the Copland desktop and the new one from the
  buffer, and polling resumes. After 150 ms (`WM_HOLD_MS`) in one call,
  or 1.5 s (`WM_GAP_MS`) with `DESK_WM_GAP`, the window is polled anyway,
  so a Mac stuck in a window definition still updates. The desktop's log
  says how many polls it held when the window closes.
* **A poll that overlaps a call.** The Mac runs while the desktop copies
  (on a 68k, where both share one processor, it can preempt the desktop
  in the middle of a poll). The desktop reads `busy` and `shape` before a
  poll and again after it; if the Mac entered a call or sent a shape
  meanwhile, the rows just copied may show its desktop inside the old
  shape. They stay until the call's shape comes, which then repaints the
  whole window from the buffer instead of only the rectangles that
  changed. The log counts these polls.

`MACBOX_WM_SYNC=off` leaves the traps alone. Limits: the desktop keeps no
copy of the Mac's pixels, so only polling waits; another repaint of the
window's area during the hold (a menu closing over it) reads the buffer
as it is. A window moved by an application's own code, without these
traps, goes the old way. A patch below the stub that checks its caller's
address sees the stub instead. Each patched call costs two EMUL_OPs (two
illegal-instruction traps on a real 68k), not measured yet. Tested with
the desktop's host tests (`make -C desktop test`) and, for the stubs,
with Copland Classic's engine; not yet in QEMU or on a real Mac. The
`ExitToShell` stub is not tested at all yet. Its known limit: an
application that patches `ExitToShell` after the stub was written runs
its own patch first. If that patch draws or takes windows down before it
calls on, it goes the old way. A quit that closes its windows itself
goes through the calls above.

**Closing.** The Bluebox's window ("Bluebox", from `macbox-start`) has no
close box. The windows of `macbox-run`'s Macs have one, and it asks Mac OS
to shut down (below). Shut Down and Restart in the desktop refuse while any
Mac is running, and name the Macs in their note.

### Several Macs

The desktop uses ordinary Linux time sharing. Lower nice values receive
more CPU time when several tasks are ready to run. The server requests
nice −3 only if the kernel can reset that priority on fork. Physical
motion temporarily raises the server to −8 and the event loop restores
−3 after 100 ms without motion. On kernels that support it, the desktop
requests a 200 µs fair scheduling slice to favor short wakeups. This
doesn't set the timer frequency or reserve CPU time. Finder and other
native programs retain normal priority. For a root-launched
`/usr/bin/macbox` with the usual initial nice value (0 or +5), the server
adjusts only the main emulation thread after first activation.
**Balanced** uses +2 in front and +10 in the background. **Favor foreground**
uses −2 and +15. The [MacBox panel](control-panels.md#cpu-priority) selects
the default, with overrides for individual apps. Automatic favors the
foreground on machines with up to 64 MB of detected memory. Settings are
read on first activation and after Save. When the kernel supplies a
matching MacBox cgroup the server can apply the per-app setting.
It checks the executable and the socket peer, and leaves snapshot
preparation alone. Interactive desktop profiles launch at normal priority
so the input and timer threads can keep up with the pointer. Switching
focus changes the main emulation thread's priority. Existing helpers
keep their own priorities. A thread created later can inherit a boost
already applied to its creator.

Restored standalone app Macs with idle waiting enabled can wake from
their short foreground wait on input. Active sound, networking, serial
ports, the Linux terminal and NuBus passthrough exclude this optimization.
The longer background sleep still requires a matching app profile. See
the [test procedure](phase2.md#pointer-and-cpu-scheduling) for a comparison.

Run `deskstat -s 18` to sample CPU use for about 18 seconds. The first
line reports the actual interval in CPU ticks, including time spent
idle, waiting for I/O and handling interrupts. A row with a dash in
the TID column includes all threads in that process. The MacBox rows
below it show the main thread and helpers separately. Do not add them
to the process total. The NICE column reports a change between sample
endpoints with an arrow. MAJFLT counts major page faults during the sample.
When testing focus changes, collect a separate sample in each state.
Nice values affect competition between runnable tasks. A low-priority
MacBox can still use spare CPU while another app waits for input.

`macbox-run NAME` gives the Mac a desktop window when the desktop runs for
the instance's user: the socket `/run/desk/socket` belongs to that user, in
root's `/run/desk`. It exports `MACBOX_DESKTOP`, `MACBOX_DESKTOP_TITLE=NAME`
and `MACBOX_DESKTOP_CLOSE=shutdown`. macbox connects while it is still root,
as the Bluebox does, and keeps the connection after it becomes the user.
A line `#@desktop no` in the instance file keeps the Mac offscreen. Without
a desktop, or for another user's desktop, the Mac runs offscreen as before.

* **Title.** The window title and the client name (About This Computer) are
  the instance name. Control characters are dropped.
* **Focus and input.** Each Mac is an ordinary `POLL | RAW` window, so the
  rules of section 4 apply between Macs: keys, clicks and pointer moves go
  to the front Mac only; a click in a background Mac only brings it forward;
  the Mac that loses the front gets key-up and button-up for what it had
  down. The server counts the key, button and move events it sends to each
  window (`deskstat -u`).
* **Application menu.** The right end of the bar shows only an icon, as
  in System 7, so 640-pixel screens keep room for application menus. The
  menu checks the front window and lists Macs first, then other windows, each group in
  opening order. Choose a window to bring it forward. Command-Tab steps
  through this list and Command-Shift-Tab goes back. The desktop consumes
  the Tab and hands the clipboard to the Mac brought forward. A host OS
  may reserve these keys. The menu works in that case too.
* **Force Quit.** Press **Option–Command–Escape** (Alt+Cmd+Esc) to open
  Force Quit Applications, even from a full-screen MacBox. The desktop
  selects the front application when possible. Choose a row with the
  arrow keys or mouse. Press Return to review the choice and Return
  again to confirm. Escape goes back one step. Identical titles show
  their process IDs in parentheses.
  Force Quit closes every window of the chosen native process or stops
  the entire selected private MacBox. Unsaved changes are lost. Use
  normal Quit whenever possible. Finder, the Bluebox and snapshot
  preparation jobs are protected. The separate
  [Control–Option–Command–Escape restart shortcut](crash-handling.md)
  still applies to the Bluebox.
* **Native menus.** Native windows follow the [File and Edit baseline](#native-file-and-edit-menus).
  Finder keeps its own menus and a MacBox handles its own Command keys.
  The Apple menu includes native commands and a Control Panels submenu.
  System Profiler lists ADB input devices and their Linux physical paths
  separately from other input devices.
* **Accessibility.** Apple > Control Panels > Accessibility changes Linux
  Finder text to 100%, 150% or 200% for this account. Command-plus and
  Command-minus step through sizes, and Command-0 restores 100%. Labels,
  list rows, folder summaries and path bars adjust immediately. Narrow lists
  hide trailing columns to leave room for names. Zoom the window to see more.
  At 100%, labels use Geneva 9 from the supported Quadra ROM when available.
  The ROM also contains Geneva 12, but lacks matching sizes for 150% and
  200%. Those settings use Finder Sans rendered from Liberation Sans at
  16 and 22 pixels. Each size has its own one-bit glyphs and spacing.
  No outline renderer is needed on the Mac. See
  [font license](../rootfs/usr/share/licenses/finder-sans.txt) and
  [generator](../desktop/tools/mkfinderfont.py).
  The setting is stored in `~/.finder-text-size`.
* **Magnifier.** Point at text on the desktop or in a MacBox and press
  Control-Option-Z. A still view shows the area around the pointer at 2×.
  Press Escape or repeat the shortcut to return. Apps keep running while
  the picture is frozen. This also covers menus and dialogs that use fixed
  fonts. It leaves Mac OS preferences and screen coordinates unchanged.
* **Launching apps.** Open Go > Applications in Finder, press
  Command-Shift-A in Finder or choose a Dock icon. File > Open in Bluebox
  (Option-Command-O) and File > Open in Own MacBox choose where a Mac
  application runs this time, whatever its MacBox Settings say; they are
  also in the Control-click and Dock menus, and Option-double-click opens
  in the Bluebox ([Sharing the Bluebox](control-panels.md#sharing-the-bluebox)). The switcher at the
  right of the menu bar lists running windows. To start a prepared
  [MacBox profile](app-macs.md) from Terminal, run `desk-app APP`.
* **Opening documents.** Finder can open a shared file in another
  Mac through Linux Toolbox ([app-macs.md](app-macs.md), section 6).
* **Close box on a framed Mac.** A click sends `EVENT CLOSE`; macbox (`video_desk.cpp`)
  then, at the next idle point of Mac OS (the SynchIdleTime EMUL_OP, at
  task level, the same safe point as snapshots), points the return PC at a
  small piece of Mac code (`macbox_close_stub` in `asm_support.S`). That
  code sends the Finder's own Shut Down Apple event (`FNDR`/`shut` to
  `MACS`) with `kAENoReply` and returns with every register and the CCR
  unchanged. Each application gets its Quit Application event and can ask
  to save or cancel; then Mac OS powers off, macbox exits with 80, and its
  window goes when the socket closes. If there is no Finder (`procNotFound`,
  a Mac that boots into an application), macbox sends `aevt`/`quit` to the
  front process instead. One request per click, at most one every 2 s; a
  later click asks again (an application may have cancelled).
* **Polling** behind the front window: twice a second while the Mac's
  screen changes, once a second when the last poll found nothing; with more
  than two polled windows behind the front one their intervals are
  stretched so that together they cost no more than two would.
* **The Bluebox** is the Mac window without a close box: "Bluebox" in
  the emblem menu brings that one forward (or starts it), whatever the
  other Macs are called.

### Input hint

From the first key press or mouse movement until 2 s after the last one,
desk keeps the file `/run/desk/input` beside its socket. It makes the
file once per burst of input and removes it once, so a moving pointer
costs no extra system calls (`desktop/src/input_hint.h`). Background
work that the kernel cannot hold back reads the file:

* `deskindex` reads no folders while it is there ([search](search.md)).
* `bluescsi-wifi` reads an idle adapter at its quiet rate, at most once
  a second, as under the quiet hint
  ([networking](networking.md#idle-polling),
  [Quadra speed](quadra-speed.md#quiet-host)). A frame for the Mac or a
  frame sent still makes it read at once.

This is for the 68030 Macs with an NCR 5380 (IIcx, SE/30, Duo). There
every SCSI command, a disk read of the indexer or a Wi-Fi poll, is driven
by the CPU in the kernel's SCSI worker at normal priority. The kernel has
no preemption and no I/O scheduler. `SCHED_IDLE`, nice and the idle I/O
class do not stop that work from delaying the pointer, and the server's
page faults wait behind it. Kernel patch 0217 lets the SCSI worker give
way to the server while it waits for the target. Use
`/sys/module/mac_scsi/parameters/poll_yield` to switch that off for a
comparison.

`DESK_INPUT_HOLD_MS` (0 to 10000, default 2000) sets how long the file
stays after the last event. `/etc/desk/no-input-hint` or
`DESK_NO_INPUT_HINT` turns it off when desk starts. `deskstat -u` shows
the number of bursts.

`deskload [SECONDS]` (default 20) shows who used the CPU over the
interval, kernel threads included. It also shows interrupts a second,
major page faults per thread and, as root, desk's pointer delay. That
delay runs from the kernel's time stamp on the input event to desk
reading the event ("mouse queue": reports, how many waited 17 ms or
more and 50 ms or more, and the longest wait since desk started). Run
it once with the mouse still and once while moving the mouse the whole
time.

### Clipboard

The desktop keeps one clipboard for the session, like Mac OS X's general
pasteboard: what one Mac copies, another Mac or a Linux program can paste.
The rules are in `desktop/src/clip.c` (host test `test_clip.c`), the Mac
side in `rtb_macbox.cpp` (`RtbDeskClip*`) and `video_desk.cpp`.

* **Format.** One `DESK_CLIP` message holds every flavour: a header
  (generation, count), then per flavour a type, a length and the data
  padded to 4 bytes. The types are classic scrap types: `TEXT` (MacRoman,
  CR line ends), `styl` and `PICT`, each at most once; others are refused.
  The whole message is at most 65,532 bytes (`DESK_CLIP_MSG_MAX`; the
  header's length is 16 bits). Count 0 empties the clipboard.
* **Mac -> desktop.** Basilisk's `PutScrap` hook in macbox keeps `TEXT`,
  `styl` and `PICT`. 50 ms after the scrap stops changing, macbox's input
  thread sends them as `CLIP_SET` (`TEXT` first; a flavour that does not fit
  in the 64 KB is left out; text that does not fit at all empties the
  desktop's clipboard, so nobody pastes what was copied before). Many
  applications copy into a private scrap and export it only when they are
  suspended, so when the Mac's window loses the front macbox has the Mac
  agent come forward and go back (`CLIP_SYNC`, docs/remote-toolbox.md); the
  export that follows arrives a moment after the click on the other window.
* **Desktop -> Mac.** At start macbox sends `CLIP_WANT`. When the user
  brings the Mac's window to the front (a click, not the Mac's own
  `SELECT` or a new window) and the clipboard has changed since this Mac
  last had it, the server sends `CLIP` before the activate event. macbox
  puts it into the Mac scrap (`ZeroScrap`, one `PutScrap` per flavour) at
  the next `GetScrap`; with the Mac agent running it queues a `CLIP_SYNC`
  so that the front application is suspended and resumed and imports the
  new scrap. An export of the application's old private scrap during that
  switch is ignored (the desktop's clipboard is newer).
* **Who may set it.** A Mac (a client in a Mac's cgroup, or one with a
  `DESK_WF_RAW` window) only while its window is in front *and* the user
  has pressed a key or a mouse button in it since it came there, or within
  5 s after such a window lost the front if nobody set the clipboard since
  (the late export above). At most 10 sets a second per client; an
  unchanged clipboard keeps its generation, so nobody is sent it twice.
  Refusals get `ERROR` (`EPERM`, `EBUSY`, `EMSGSIZE`, `EPROTONOSUPPORT`,
  `EINVAL`) and are logged (the first five per client, then every 100th).
* **Who may read it.** Linux clients (the desktop's own peers: its user and
  root outside a Mac's box) with `CLIP_GET` at any time. A Mac never: it is
  only sent the clipboard as above, so a Mac in the background does not see
  what the user copies elsewhere.
* **Linux.** `maccopy` and `macpaste` use the desktop's clipboard when the
  desktop runs and neither `MACBOX_TOOLBOX` nor `MACBOX_INSTANCE` is set,
  or with `--desk` (`--mac`: the Mac's own, docs/remote-toolbox.md).
  **Edit > Show Clipboard** opens a window with the clipboard's text (the
  desktop's font is ASCII: other characters show as `?`), updated when the
  clipboard changes. Only clients with clipboard commands show them.
* **A restricted client** (below) sets the clipboard under the Mac's
  rule, and only one `TEXT` flavour (anything else gets
  `EPROTONOSUPPORT`). It reads it with `CLIP_GET` only while its window is
  in front and the user has pressed a key or a mouse button there since
  it came to the front; otherwise it gets `EPERM`. It is not sent the
  clipboard on activation.
* `MACBOX_DESKTOP_CLIPBOARD=off` in macbox's environment keeps a Mac out
  of the shared clipboard.

### Restricted clients

The desktop runs as root and takes every client of the session's user at
its word. A program that reads what strangers send can give most of that
up: `DESK_RESTRICT` (a bare header; `desk_restrict()` in `deskc.c`) holds
for the rest of the connection and cannot be taken back. Expedition sends
it before it opens its window ([expedition.md](expedition.md),
"Confinement"). The rules are in `desktop/src/restrict.h` (host test
`test_clip.c`). After it the connection may:

* open one window in its lifetime, with a frame and a title bar and only
  the flags `ZOOM`, `GROW`, `TERMINAL` and `BROWSER` (the last two say
  which Dock tile the window belongs to). So it has no raw input, no
  polled buffer, no shape (an app Mac's frameless rectangles), no desktop
  or Finder role, no Space of its own, and no second window that comes to
  the front by itself;
* send `DAMAGE`, `TITLE`, `EDIT` and `DESTROY` for that window;
* send `MENU`, the window's own menus, with the same checks as any
  client's (`wm_set_menu`: bounded sizes, the desktop's Command keys taken
  out). A window's menus show only while it is in front and a pick goes
  back to that window alone, so they give a page that took the client
  over nothing it could not already do in its window. Expedition uses
  them for its File menu and its About item
  ([sdk.md](sdk.md#menus)). File > New Window in front of Expedition's
  window is the desktop's own: the client cannot ask for a program to be
  started;
* use the clipboard as above.

Every other message gets `ERROR` with `EPERM` and is logged: `OPEN`,
`SELECT`, `SHAPE`, `PREVIEW`, `PALETTE`, `BOX_SETTINGS`, `BOX_ROUTE`, the
panel, Dock and recent-item messages, the file dialog messages,
`SYNC_WANT`, `DIRECT_STATE`, a second `HELLO`, and any type added later.
The check is made on the message's type before anything else of it is
read.

A restricted client's own code sends none of these, so one that does has
been taken over. After eight refused messages (`DESK_RESTRICT_REFUSALS`;
a window it may not have counts too) the desktop answers the last one,
closes the connection and removes the window, and logs that once. The log
is in `/run`, which is memory, and without this a client could fill it.
The clipboard's refusals do not count: they depend on timing (the window
had just lost the front, too many sets in a second) and can meet a client
that does nothing wrong. Of those the desktop logs the first five and
then the 100th, the 1000th and so on, at most thirteen lines for one
connection.

## 6. Monochrome and reduced palettes

The server reads the physical framebuffer depth at startup. The MacBox
color depth preference still controls the screen presented to a new Mac.
Native clients receive the physical depth separately in `DESK_WELCOME`.

| Framebuffer | Desktop output |
| --- | --- |
| 1 bit | Black and white, either framebuffer polarity |
| 2 bits | 4 grays |
| 4 bits | 16 classic Mac colors or 16 grays |
| 8 bits | 256 colors or 256 grays |
| 16 bits | Thousands of colors on macfb RGB555 hardware |
| 24 or 32 bits | Millions of colors in a 32-bit xRGB framebuffer |

For 4- and 8-bit displays the server uses grayscale when fbdev reports it.
Set `DESK_GRAYSCALE=1` in the server environment to request a gray ramp
on indexed hardware. S05machine sets it for the grey PowerBook panels it
knows, or for any screen with `copland.grays` on the kernel command line
(docs/universal-image.md, "Desktop settings"). A fixed palette must already match the selected
mode. Linux cannot reprogram it without a working CLUT driver.

Packed displays and 8-bit grayscale use an indexed shadow buffer (171 KiB
at 512×342). Only damaged rectangles are converted. The one-bit path keeps
black and white exact and uses screen-aligned ordered dithering for
intermediate shades. Finder uses monochrome ICN#/ics# artwork, black title
stripes, outline folder badges and a checkerboard default on the SE/30.
The Desktop Patterns panel offers both polarities of each pattern.

The SE/30 desktop was exercised in Snow with 8 MB. Run `make -C desktop test`
for host checks of pixel packing, palette endpoints, partial redraws and
resource selection across depths.

## 7. Measurements

### IIcx preparation

The window manager submits the five outline strips and cursor damage during
a drag. In the 300×120 note test, ten moves submit 27,720 pixels, down from
855,720. This counts rectangles sent to the display converter. An 8-bit
color framebuffer already draws directly. Terminal remembers four bytes
per visible cell and redraws only changed cells. Packed 2- and 4-bit
displays convert groups of four and two pixels respectively.

For an 8-bit Mac window using the desktop palette, the server compares
and copies changed 32-bit words in one pass. Each sampled row is visited
once. Two runs against commit 0a8bd1d used a QEMU q800 with 64 MiB,
640×480×8, Finder, and `-icount shift=8,sleep=off`. Each mode ran for
12 guest seconds using `deskbench MODE 12`. The table shows the range of
average guest milliseconds per poll across the two runs.

| Mode | Before | After |
|---|---:|---:|
| idle | 27.5–28.5 | 20.8–21.0 |
| rows | 84.8–87.0 | 37.2–38.1 |
| full | 831.8–907.3 | 167.0–170.5 |

The full-window test remains expensive. The previous build completed
14 polls per run and the new one completed 58. These timings include
scheduling and the initial copy. QEMU instruction counting cannot predict
NuBus wait states or real IIcx performance.

### Earlier prototype measurements

All on QEMU's q800 (68040, 800x600x8), measured with `deskstat` (RSS split
from `/proc/PID/status`, CPU from `/proc/PID/stat`, ticks of 10 ms) and the
server's own polling counters (`deskstat -u`). QEMU without `-icount` runs
far faster than any real 68k Mac, so CPU figures that matter for the LC II
come from `-icount shift=8`: every guest instruction takes 256 ns, 3.9
million instructions per second, roughly a 16 MHz 68030 (it does not model
memory wait states; the LC II's 16-bit RAM bus makes memory-bound loops
slower still). Logs and screenshots: section 13.

**Program size.** `desk` is one static binary of 637 KB text (glibc static;
the desktop's own code is 33 KB: window manager 13 KB, server 10 KB,
graphics 5 KB, clients 3 KB, protocol 2 KB). Its text is shared by every
desktop process.

**Memory (resident, KB).** With the root on the initramfs, program text
counts as shared memory (SHMEM), not as file pages.

| process | RSS | private (anon) | shared (text + window buffers) |
|---|---|---|---|
| `desk`, 3 windows incl. a 512x384 Mac | 908 | 64 | 844 |
| `desk`, 2 windows, no Mac | 680-716 | 64 | 616-652 |
| `deskclock` | 632-652 | 44-64 | 588 |
| `desktext` (Read Me) | 680 | 48 | 632 |
| `macbox`, Mac OS 7.5.3 with 32 MB, in a window | 4572 | 3352 | 1220 |

So the desktop's real cost is the shared text (about 600 KB, once) plus
64 KB for the server, 45-65 KB per client and the window buffers
(stride x (height + 8): clock 21 KB, Read Me 66 KB, a 512x384 Mac 200 KB,
shared between the Mac and the server, not copied). With the clock and
Read Me open, `free` reported 5.7-5.9 MB used of 28.9 MB on a 32 MB q800
(kernel data and the initramfs included).

**CPU, desktop idle** (clock with a second hand, Read Me): at full QEMU speed
the server used 0 ticks and the clock 1 tick in 59 s. At 3.9 MIPS the clock
costs about 2% (one redraw of hands and text and one damage message a
second; the face is drawn once and copied).

**CPU, Mac OS in a window** (full QEMU speed, Finder idle, the Mac in front):
in 60 s the server used 2 ticks (0.03%) and macbox 100 ticks (1.7%; the
Mac's own idle cost). Polling the 512x384 Mac averaged 513 us over 1526
polls, boot-time redraws included.

**Quadra 610 test image, December 2026.** A repeat comparison used
the preceding speaker-test disk and the new Network disk on QEMU q800
with 48 MiB, 640×480×8, a 1024-byte framebuffer stride and
`-icount shift=8,sleep=off`. Each ran `deskbench` for 12 guest seconds
twice per mode, in the order idle, rows, full. The values below are
the mean of the two per-run averages reported in `/run/desk/desk.log`.
These are display polling costs, not total application or boot times.

| Mode | Previous ms per poll | New ms per poll |
|---|---:|---:|
| Unchanged window | 14.87 | 8.76 |
| Changing rows | 31.54 | 15.67 |
| Full redraw | 176.76 | 85.54 |

The native 68k path reads 16 bytes at once and writes the captured group
after the first mismatch. This reduces framebuffer reads during scrolling.
The server trims transparent cursor margins and the on-demand build
omits window animations. The timing includes initial exposure. The
new disk copied 411 rows even in the idle test, versus zero previously.
The real Quadra's memory bus and caches can change these results.

**Polling cost at 3.9 MIPS** (`deskbench`: a 512x384 polled window, 20 s
each, the clock and Read Me open; server CPU from `deskstat`):

| bench window content | polls in 20 s | average per poll | server CPU |
|---|---|---|---|
| unchanged (`idle`) | 95 | 14.4 ms | 5.7% |
| 16 rows change every 100 ms (`rows`) | 97 | 20.4 ms | 7.8% |
| the whole window changes every 100 ms (`full`) | 97 | 63.6 ms | 17.6% |

No input reaches the bench window, so it is polled 5 times a second. The
averages include the first poll, which copies the whole window; server CPU
includes compositing the clock once a second. The clock process used 1.9-2.0%
meanwhile. A Mac being typed into or clicked is polled up to 25 times a
second, so its cost is up to five times the figures above while input lasts.

Comparing every row (the first version) cost 10 ms per poll at full QEMU
speed; sampling one row in eight (section 5) cut the cost of an unchanged
window by 5.8x in the host test (58 to 10 us per poll).

**Dragging** a window costs nothing between pointer moves. A bug in the
first version (polling stayed due during a drag, so the main loop spun with
a zero timeout) used 8.9 s of CPU in a 35 s window; fixed, the same drag cost
3 ticks.

**LC II estimate.** The measurements above used older display paths.
The cost of a window on a physical LC II and the effect of its video bus
still need measurement. See [Phase 2](phase2.md) for the current builds.

## 8. Sessions and the account model

The desktop is per user, like a Mac OS X login session. Round 3 (accounts
merged, docs/accounts.md) does this much:

* `desk` still runs as root and opens `/dev/fb0` and the input devices
  itself. `S49desktop` starts it with `-u USER`, the user `/etc/autologin`
  names (no user, or root: the desktop does not start).
* If USER has no password (the image's `mac` at the first boot, or an
  account made with `passwd -d`), desk first shows the full-screen
  first-password step and starts nothing as USER: no socket, no session
  file, no preloading, Remote Access off, and the console login on tty1
  waits (`/run/desk/first-password`; if desk ends first, autologin asks
  for the password on tty1 before it logs in). Once the password is set, desk execs
  itself with the same arguments and the session starts. Log In and Switch
  User to such an account do the same (docs/accounts.md, "First password,
  and doas").
* The socket is `/run/desk/socket`, 0600 and owned by USER, in root's
  `/run/desk` (0755). The server checks `SO_PEERCRED` and accepts USER, its
  own uid and root, and refuses non-root peers whose cgroup is a Mac's box
  (`/macbox-NAME`, docs/sandbox.md 2.6): Mac code and a Mac's Linux Terminal
  cannot open windows or read the desktop's input.
* Every program the desktop starts (the session file, the menus) runs as
  USER: `spawn()` sets USER's groups (from `/etc/group`), gid and uid, HOME,
  USER, LOGNAME and PATH, changes to the home folder and points stdin,
  stdout and stderr at `/dev/null`.
* A Mac is one more client and runs as USER too: at boot the console login
  runs `doas macbox-start` as before, and with `desktop` on the command line
  macbox-start exports `MACBOX_DESKTOP` (only if the socket exists;
  otherwise the Mac gets the whole screen). macbox connects while it is
  still root and keeps the connection after it becomes USER. Mac OS from the
  menu (`desk-macos`, run as USER) is `doas -n macbox-start`: macbox-start
  accepts the desktop's user (the owner of `/run/desk/socket`) without a
  console login, and does the same disk preparation and RAM limit as at
  boot.
* The log is `/run/desk/desk.log` (tmpfs). `/etc/init.d/shutdown` stops the
  clients and `desk` after macbox and before it remounts `/` read-only, so a
  disk root stays clean also after Shut Down from the desktop's menu.
  During shutdown, a marker in /run/desk keeps the display in graphics
  mode. Wait while the Copland emblem is on screen.
* **Shut Down and Restart.** Special > Shut Down or Restart, the Users
  pages and the first-password step's buttons put up "Please wait while
  Copland shuts down..." (or "restarts...") under the Copland emblem the
  moment they are chosen, before desk runs `poweroff` or `reboot`. Before,
  the screen changed only when init's shutdown script reached desk, after
  the SSH watch, macbox and the print services had stopped: many seconds
  on a 68030 with nothing to show for the click. The screen is white with
  black text and a small barber pole, so it reads on a 512x342 1-bit
  screen; it is a full-screen private panel, so no window, note or page
  paints over it, and input does nothing. The pole moves 4 times a second
  (only its bar is repainted) and stops when init stops desk, which leaves
  the screen as it is. A shutdown started elsewhere (a shell) still gets
  the same screen, without the pole, when init stops desk. If init has not
  stopped desk after 90 seconds, the screen goes and the desktop or the
  page comes back. Mac apps are asked to quit as before
  (`power_screen.h`; drawing tested in `test_render`). If the machine stays
  on after the hardware power-off attempt, the kernel draws “It is now
  safe to turn off your computer.” Only then use the physical switch.
  Serial shutdown diagnostics remain available. The two QEMU cases are
  covered by `tools/desktop/shutdown-test.py`.
* If `desk` crashes it puts the console back into text mode (handler for
  SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT), and S49desktop runs `desk -R`
  after it exits unless system shutdown is underway.

Still to do: a privileged session starter (the future login window) that
opens the devices and starts `desk` itself as the user, handing it the
descriptors, so that no part of the desktop runs as root; the user never
gets the devices themselves, and switching users (or VTs) revokes them.
Logging out would send every window `CLOSE`, then end the session's
processes. Shut Down and Restart in the desktop's menu run as root today
(`desk` execs `poweroff`), which is what Mac OS X's console user may do too.

## 9. Boot

| kernel command line | result |
|---|---|
| (nothing) | Linux console and serial shell, as before |
| `macbox` | the Mac full screen (console login, `macbox-start`), as before |
| `desktop` | the desktop (S49desktop) with a menu-bar clock and Linux Finder; Mac OS from the menu (`desk-macos`) |
| `desktop macbox` | Linux Finder with the Bluebox running in the background |
| `desktop macbox showmac` | show the Bluebox window from startup |

S49desktop waits up to 10 s for the desktop's socket (not while desk asks
for a first password); macbox also retries for 20 s. `/etc/desk/session`
lists the programs the desktop starts, after the first password if the
user has none.

### No monitor

Mac OS looks for a display only when it starts. Started with no monitor
(or with the monitor off, or switched away on a KVM), it keeps a tiny
screen in main RAM, 32x32 at 1 bit on the Quadra 610, and Penguin passes
that on. Patch 0218 makes the kernel refuse such a screen when it lies
inside the kernel, so there is no `/dev/fb0`; one elsewhere in RAM still
reaches Linux.

desk does not exit then. When it finds no monitor (no `/dev/fb0`, or a
screen smaller than 512x342) it runs on a 640x480 8-bit screen in
ordinary memory, pseudocolour like the Quadra's built-in video, and logs
one line in `/run/desk/desk.log`:

    no usable screen (cannot open /dev/fb0: No such file or directory): running on a 640x480 screen in memory; use Remote Access to see it

Everything else runs as usual: the session, the Finder, Macs in windows
and [Remote Access](remote-access.md), which is the only way to see the
desktop (Connect there, with SSH and screen sharing on). Nothing on the
memory screen touches a device: no colour table, no blanking, no change
of depth (Displays says "No monitor"), no direct drawing, and the text
console stays as it is. The screen costs 300 KB of RAM.

A real screen that desk cannot use (an ioctl or the mapping fails, or a
depth or layout it cannot draw on) is not "no monitor": desk exits as
before, and S49desktop hands the monitor, keyboard and mouse to the text
console, where someone can see them.

Plugging a monitor in later shows nothing: restart, so that Mac OS finds
it when it starts and Linux gets its screen. A first start with a user
who has no password cannot go on headless: the first-password step
keeps Remote Access off until it is done, so it needs a monitor.

| setting | effect |
|---|---|
| `DESK_HEADLESS=0` | exit with status 1 with no monitor, as before, and use any screen, however small |
| `DESK_HEADLESS=1` or `desk -f none` | the screen in memory even when there is a frame buffer (for tests) |
| `DESK_HEADLESS_SIZE=WxH` | another size, 512x342 to 2048x2048 |

The boot splash (`desk -B`) does not fall back: it exits 1 and the
desktop paints its own when it starts. `tools/desktop/headless-screen-test.py`
runs desk with no frame buffer in the `apple-linux-build` container (built
for the container's CPU, not m68k) and reads the desktop over RFB.

### Linux Finder

The desktop session starts `deskfinder` under the login account. It owns
the background, desktop icons and folder windows. The session also starts
`deskindex`, which keeps the file index behind Finder search at idle
priority ([search](search.md)). The desktop server
still draws the frames and menu bar. Click the background or a folder to
bring back Finder's File, Edit, View, Label, Go and Special menus. Read Me is
available from the top-left menu. With `desktop macbox`, the original System 7
Finder boots in the background. Its window stays out of the Dock, overview
and application switcher. Choose Bluebox from the Apple menu to reveal it in
the current space. The Bluebox window's close box hides it again, keeping
the same session and disk open. Mac accessories and control panels that
need the Bluebox reveal it too. To end that session, use Special > Shut
Down inside the Bluebox. Linux reveals a hidden Bluebox if it needs to shut
down before a restart or power off.

Use `showmac` with `desktop macbox` to watch startup or troubleshoot a
boot dialog. This keeps the original Bluebox window without a close box.

Double-click **Everything** for Applications, Library, Network, System,
Users and mounted local disks. Open a disk directly from this window
or the desktop. Network opens the server browser. Connected SMB and
AppleShare volumes also appear on the desktop. Applications opens
`~/Mac/Applications` with the prepared MacBox profiles and the native
applications installed in `/usr/share/desk/apps`
([sdk.md](sdk.md#installing-an-application)), which the Dock and the
Apple menu list too, Library opens
`/usr/share`, System opens `/usr` and Users opens `/home`. The user account
folder opens as Home. This is a Finder view. Linux paths and file permissions
stay the same. Files on the desktop live in `~/Desktop`. The desktop and
up to seven folder windows can be open at once.

Finder watches the Linux mount table for block-device mounts, volumes
under `/Volumes`, `/media` and `/mnt`, and network shares. The Linux root
remains accessible through Go to Folder. Finder does not automatically
mount MacBox disks. The first CD and floppy drives also have shortcuts
when Linux reports media. An unmounted CD opens the existing importer,
and an unmounted floppy shows device information. Mounted volumes open
as folders. Selected icons darken within their outline, turning black
on a one-bit display.

| Destination or action | Shortcut |
|---|---|
| Everything, Applications, Home | Command-Shift-C, A or H |
| Desktop, Documents, Downloads | Command-Shift-D, Command-Shift-O, Command-Option-L |
| Go to Folder | Command-Shift-G accepts `/`, absolute paths, `~`, `~/Pictures` and relative paths. Paste with Command-V. |
| Quick Search | Command-Space across the desktop. Type part of a destination, application or file name, choose with Up or Down and press Return. After the destinations and Applications it lists the file index's top hits, applications first ([search](search.md)). |
| Copy Pathname | Command-Option-C copies the selected item or current folder to the MacRoman text clipboard. |
| Open in Terminal | Command-Shift-T starts a shell in the selected directory or the current folder. |
| Icons or list | Command-1 or Command-2 |
| View Options | Command-J changes the open folder's view. Command-Option-P toggles its path bar. Command-Shift-period toggles hidden files. |

Go > Mac Share opens `~/Mac`. Use Go > Classic Mac HD for a mounted
System 7 disk snapshot. The host may intercept Command-Space before QEMU.
Go > Quick Search is available in that case.

Use the top-left menu > Control Panels > Desktop Patterns for twelve
patterns, eight color combinations and a live preview. The picture menu
lists up to 128 choices when you open the panel. Next Picture cycles
through all uncompressed 24-bit BMPs in `~/Pictures` up to 4096 by 4096 pixels.
The desktop scales a picture to fill the screen. Save stores the choice in
`~/.desktop-patterns`. Cancel restores the previous background.

Disk builds include **Blue Ridge** for 640×480 and 800×600 colour displays.
Finder uses it when no preference exists. Select Blue Ridge to return to
the wallpaper or Restore Default for the traditional pattern, then Save.
The wallpaper adds one byte per desktop pixel to Finder's working set
(288 KiB at 640×480). Other display sizes and monochrome configurations
keep their patterns. The original [artwork](branding/blue-ridge.png) was
generated using the Copland emblem and Ken Thomas's public-domain
[Blue Ridge Mountains photograph](https://commons.wikimedia.org/wiki/File:Blue_Ridge_Mountains-27527-1.jpg)
as references. The build uses the two precomputed indexed rasters.
See `desktop/tools/mkwall.c` for the regeneration commands.

Choose **System Profiler** in the top-left menu for a read-only snapshot of
RAM, CPU, SCSI controllers and devices, floppy drives, expansion slots,
displays, networking and input devices. Use the arrow keys or Page Down to
scroll. Reopen to refresh. `system-profiler --text` prints the same report.
PCI requires Linux PCI sysfs support, absent on the current m68k build.
NuBus uses `nubus-report`. A slot reserved for [experimental passthrough](nubus-passthrough.md)
does not by itself establish that a MacBox is using it.

Finder follows the modern Mac OS keyboard. Command-Shift-? (Help >
Keyboard Shortcuts) lists them in a window.

| Action | How |
|---|---|
| Open an item or its enclosing folder | Double-click or Command-O (Command-Down), Command-Up for the parent. A window with a toolbar browses in place. Command-double-click opens a new window. Without a toolbar, or with Open folders in new windows set in Preferences, each folder opens its own window as in System 7. |
| Go back and forward | Command-[ and Command-], or the toolbar arrows. Each window keeps its own history. |
| New window, new folder | Command-N opens a Finder window. Command-Shift-N makes a folder and renames it. Command-Option-N makes a folder and moves the selection into it. |
| Rename, close | Return renames. Command-W closes. Command-Option-W closes every Finder window. |
| Quick Look | Space or Command-Y previews the selection: text, the pictures [Preview](preview.md) reads (PNG, JPEG, GIF, BMP, TIFF, PICT and others), the text of RTF, Word and OpenDocument files, the first page of a PDF, and otherwise a large icon with the item's details. A picture or document is read in a child process and replaces the details when it is ready. Arrow keys step through the folder; Space or Escape closes the preview. |
| Inspect or find | Command-I with no selection inspects the folder. For files, Command-I shows size, modified time, Unix mode and owner. Command-F opens the Search window: results update as you type, from the index `deskindex` keeps of Home, the applications and local volumes. Choose This Mac, Home or the current folder, and filter by kind and date. Return opens a result, Command-R shows it in its folder, Space previews it. See [Finder search](search.md). |
| Recents | Go > Recents (Command-Shift-F) lists the last 30 documents opened from Finder, newest first. |
| Select items | Type the start of a name. Tab and Shift-Tab step alphabetically. Arrow keys move. Shift-click extends a range in list view, Command-click toggles, Command-A selects all, Escape clears. Drag across empty space for a selection rectangle. |
| List view | Command-2. Click a column title to sort by it and click again to reverse. Click a folder's triangle, or press Right and Left (Command-Right, Command-Left), to show and hide what it contains. |
| Window furniture | Command-Option-T shows or hides the toolbar, Command-Option-S the sidebar, Command-/ the status bar. Command-, opens Finder Preferences. Each folder remembers its view, sort order and path bar. |
| Resize | Drag the overlapping squares in the lower-right corner of a folder, Terminal or text window. Drag the scroll thumb in a folder to browse its contents. |
| Spring-loaded folders | Drag over a background Finder window to raise it. Hold over a folder or either Trash icon for about a second. The target highlights, flashes twice and opens. Keep dragging to browse deeper. Release to drop or press Escape to cancel. Temporary windows close when the drag ends, except for the destination. |
| Drag feedback | Dotted outlines of each selected icon and its name follow the pointer (up to six items with names, twelve icons without). A folder window that would receive the drop shows a frame inside its edge. Option shows a + badge (copy), Command-Option an arrow badge (alias). Releasing where nothing can take the items, such as over a Mac window or the menu bar, zooms the outlines back. |
| Move or copy | Drag between folders on the same filesystem to move, drag across filesystems or Option-drag to copy, Command-D to duplicate. Use Command-X to cut or Command-C to copy, then Command-V to paste. Command-Option-V (Edit > Move Item Here) moves copied items instead. Cut leaves each original in place until pasted. Copies over 1 MB or 50 items run in the background in a Copy window with a Stop button. |
| Name conflicts | When an item of the same name exists, Finder asks: Keep Both adds "copy" to the new name, Replace moves the existing item to Trash, Skip leaves it, Stop ends the operation. Apply to all answers for the rest. Pasting or Option-dragging an item beside itself keeps both without asking. |
| Undo | Command-Z undoes the last move, copy, new folder, discard or replace (not a rename): copies and new folders go to Trash, moved and discarded items come back. |
| Arrange icons | Drag to a free spot in icon view. Special > Clean Up resets positions. |
| Make an alias | Drag a Mac application, MacBox profile or installed `.macapp` launcher onto the desktop or into Applications to create an alias. The original stays in place. Command-L makes an alias in the current folder. Command-R shows an alias's original. |
| Use an alias | Double-click the arrow-badged icon to launch its target. Moving the original can break the symbolic link. Sending the alias to Trash leaves the original intact. |
| Discard or restore | Drag to Trash or Command-Delete. In Trash, Command-Delete (File > Put Away) puts the selection back, or drag it to another folder. |
| Erase discarded files | Special > Empty Trash, then confirm, or Command-Shift-Delete. Escape cancels. |
| Other keys | Command-Shift-. shows hidden Unix files, Command-E ejects a removable volume, Command-Option-R refreshes. |

Hold the mouse still for 450 ms, Control-click or right-click to open
a shortcut menu. Drag before the hold expires to move an icon. On an
item, choose Get Info, Copy Pathname, Rename or Sharing. On a folder,
Paste Into Folder works without opening it. On empty space, choose
Get Info for the current folder, New Folder, Paste, Open Terminal Here or Connect to Server. Escape
dismisses the menu.

**File > Sharing** copies the selection to Mac Share (`~/Mac`, the MacBox
Unix volume) or the root of a connected writable SMB share. Use Connect
to Server in the Sharing window to add a destination. Read-only volumes
such as AppleShare are excluded. Originals stay in place. Sharing does
not start a file server or change access permissions on the originals.

View offers large and small icons, lists sorted by name, size, kind, date
or label, and a switch for hidden Unix files. Names sort as Finder does on
modern Mac OS: case is ignored and numbers compare by value, so Track 9
comes before Track 10. Preferences can put folders first.
The toolbar (back, forward, view buttons, the Action menu and a search
field) is on by default on screens at least 600 pixels wide. The sidebar
lists favourite folders and volumes; it is off by default on 68k Macs and
on screens narrower than 800 pixels. Choices are kept in
`~/.finder-prefs`, per-folder views in the `user.finder.view` extended
attribute or `~/.finder-views`. Column view is not available yet. Label uses the
`user.finder.label` extended attribute where supported and otherwise lasts
for the open window. Finder hides Mac resource and metadata directories
and transfers the matching `.rsrc` and `.finf` files with their data.
Desktop drops move local files and copy across volumes. On writable mounted
volumes Finder uses a per-user `.Trash-UID` directory at the mount root.
Open the volume folder inside Trash to put items back or empty that volume.
Empty Trash elsewhere clears local items only. Read-only disks support copying.
An existing destination is replaced only when you choose Replace, which
moves it to Trash first. Folder size in Get Info is the directory entry size.

#### Choosing the application for a document

Select a document and press **Command-I**. Choose **Open with** and
**Save** to change the default for all files of the indicated type.
Choose **Automatic** to clear that choice. Escape or Cancel leaves the
previous choice in effect. The menu includes the native read-only Text
Viewer, [Preview](preview.md) and [Expedition](expedition.md), installed
Mac applications and application aliases in Applications, and the
installed native applications that declare the document's type.
Some classic programs do not accept Open Documents Apple events.

Finder stores choices in the user's `~/.finder-open` directory. A classic
four-byte file type takes precedence over a filename extension. With no
specific type, extensions match regardless of case. For example, `.mov`
and `.qt` share the choice for `MooV`, including extensionless HFS movies.
Files without either a type or an extension have no group to change.
Archives, disk images and applications retain their own launch actions.

* Automatic prefers MoviePlayer or QuickTime Player for movies. Install
  the player or drag its application to Applications to register an alias.
  The QuickTime system extension alone does not install a player. Finder
  reports a missing player and lets you select another one in Get Info.
* Shared text documents (`TEXT`, `.txt`, `.text`) normally use SimpleText.
  Pictures, word processor documents and PDFs that [Preview](preview.md)
  can read open in Preview, whatever their size. Web pages (`.html` and
  `.htm` files with no Mac type) open in [Expedition](expedition.md),
  whatever their size; their kind is HTML document. Expedition is confined
  and reads that file and, in most places, the folder it is in, but no
  hidden file and nothing from the Trash
  ([expedition.md](expedition.md), "Local files"). A Mac `TEXT` file stays
  text whatever its name: a page saved on a classic Mac is usually MacRoman
  with CR line ends, which Expedition does not read, so it opens like other
  `TEXT` files. Other small files open in Text Viewer, which shows the
  first 16 KiB.
  Finder never executes a Linux file as a document handler, except a
  native application that root installed and that declares the document
  ([sdk.md](sdk.md#installing-an-application)). Such an application
  comes after Finder's own choices above and before Text Viewer.
* Mac applications see files in **Mac** directly. A document from outside
  this share is copied with its forks into **Mac > Imports**. An unchanged
  source reopens its imported copy. Edits there stay local. Keep documents
  you edit regularly in **Mac**. Use a private MacBox for a local application
  that needs to receive documents by name.

For a demo, run `tools/appmacs/run-across-test.sh --interactive` with the
System 7 disk and ROM installed. The demo uses temporary overlays and a
RAM-backed home. Save anything important outside the demo before closing it.

#### Classic Mac HD and Apple Menu Items

In the interactive demo, choose **Go > Classic Mac HD** for a read-only
snapshot of the System 7 startup volume. The Mac writes its own overlay.
The Linux view shows the starting contents, so use **Mac** (the Mac's
**Unix** volume) for changes you want to share during the session.

* Drag a file or folder from Classic Mac HD to Mac to copy it. Finder reads
  both forks and writes the resource fork and 32 bytes of Finder information
  in the ExtFS sidecar folders. Command-I shows type, creator, version,
  fork sizes and the resource count. Copying with plain Unix tools can
  discard these sidecars.
* Linux Finder leaves System 7 accessories such as Jigsaw and World Map
  in Mac OS. The native Apple menu no longer imports the Apple Menu Items
  folder or forwards accessory launches to the shared Mac. Classic control
  panels remain labeled as Bluebox actions.
* The supplied Photoshop and SimpleText profiles are launchers for the
  applications on the prepared System 7 disk. Double-clicking an APPL file
  in Mac instead runs that actual copy. Transfer the whole application
  folder to preserve adjacent plug-ins and support files. If you copy only
  Photoshop 3, it asks for the plug-ins folder. Choose None to skip it.

The demo provides a third SCSI disk backed by the immutable console image.
The explicit `finder-hfs` boot option requires a read-only `/dev/sdc` and
mounts it at `/Volumes/Macintosh HD` with nosuid, nodev and noexec. The
session user has read access to that entire disk. Use a trusted image.
The native HFS driver supplies data and catalog IDs. The unprivileged
Finder reads the classic HFS catalog and extents overflow tree to locate
resource forks. This reader supports bare classic HFS volumes up to the
signed 32-bit file offset limit, with 512-byte B-tree nodes. It does not
parse partition maps or HFS+.

Icons come from ICN#/ics# masks, 8-bit and 4-bit color data, custom
folder icons, and BNDL/FREF associations. The reader skips compressed
resources and uses a smaller, monochrome or generic icon when necessary.
It copies the complete fork regardless of the formats it can display.

Finder and the Dock use the System 7 generic application icon (the hand
and pencil, resource −3996) for any MacBox profile, installed launcher or
Mac application that has no artwork of its own. Profiles get their
application's artwork from the disk builder (below). Finder aliases keep
their arrow. Choosing an application to open a document leaves the document
icon unchanged.

The disk builder extracts this icon from the supplied System suitcase
into `/usr/share/desktop/application.rsrc`. The 16- and 32-pixel masks
and color variants are available without mounting a Mac volume at boot.
When the artwork is unavailable Finder draws its own hand and pencil.
Run `python3 tools/desktop/finder-app-icons-test.py out/app-icon/quadra`
to check Finder, the Dock, an alias and a document on the prepared color
image with the three built-in profiles.

A profile's application lives on the frozen app base, which Linux does
not mount outside the `finder-hfs` demo. The disk builder therefore runs
`scripts/profile-icons.py` on APPBASE, which saves the Finder information
and icon family of every application in the base's System Folder. Each
profile whose `disk` is the app base then gets those of its `startupapp`
as `/etc/macbox/apps/.finf/PROFILE` and `.rsrc/PROFILE`, the same
sidecars an installed launcher gets. Finder and the Dock show the
application's own icon from them, for SimpleText, Photoshop, Speedometer
or any other profile. A profile without a startup application, such as
OpenTransport, or whose startup application is not on the base, keeps
the generic icon. Like the Finder itself, the script skips compressed
resources: System 7.5's SimpleText keeps only its small black-and-white
icon uncompressed, so it appears enlarged from 16 pixels. Run
`python3 tools/desktop/profile-icons-test.py` for the host check.

Because such a profile has Finder information, Get Info shows it in the
Mac form: type and creator (APPL / ttxt for SimpleText), version and the
resource size of its sidecar. The first size there is labelled Profile:
it is the size of the profile's text, not of the application. Finder
search (`deskindex`) reads the type from the sidecar, so these profiles
are indexed as Applications, while a profile without sidecars, such as
OpenTransport, is indexed as a Document.

## Native windows and Terminal

The right side of the menu bar shows Linux local time in 24-hour format.
Choose Clock from the top-left menu to open the analog clock. Double-click a
desktop title bar to roll up the window and double-click again to restore
it. Finder folders, Terminal and text viewers have a zoom box at the
right. Click again to return to the saved bounds. Integrated Mac apps
draw their own window controls. Window Overview lists open windows,
excluding integrated applications with no visible windows.

Choose Terminal from the top-left menu for a new shell as the session user
in their Linux home directory. Each window has its own controlling PTY.
The native client (`deskterm`) shares the VT100 core with the [Mac-side
Terminal](linux-terminal.md). It supports ANSI colors, interactive
programs, cursor keys and Control shortcuts. Zoom sends a terminal
size change. Shift-Page Up and Shift-Page Down navigate 256 lines of
primary-screen history. Drag to select and use Edit > Copy or Command-C.
Edit > Paste or Command-V inserts text, replacing control characters
including newlines with spaces. Press Return to submit it. Command-A
selects the visible grid. Command-period sends an interrupt. Closing the
window hangs up the PTY. Exiting the shell closes the window.

### Native File and Edit menus

| Menu | Command | Shortcut | Availability |
|---|---|---|---|
| File | Close Window | Command-W | The front window can close |
| File | Quit | Command-Q | The front native utility can close |
| Edit | Undo | Command-Z | A previous edit is available |
| Edit | Cut | Command-X | Selected text can be removed and copied |
| Edit | Copy | Command-C | Text is selected |
| Edit | Paste | Command-V | The target accepts text and the clipboard contains text |
| Edit | Clear | | Removes selected text without replacing the clipboard |
| Edit | Select All | Command-A | The target supports selection |
| Edit | Show Clipboard | | Opens the session clipboard viewer |

Unavailable items stay in place and appear dimmed. A single-window utility
receives the normal close request for both File commands. Quitting a
control panel closes that panel. It leaves the desktop running.

Read Me and other text viewers support dragging to select, Select All and
Copy. Copy preserves source line breaks across soft wraps. Terminal selects
the visible screen and accepts Paste as input. Control-C still interrupts
the foreground process. The MacBox memory field supports all six editing
actions, including one level of Undo. Select All marks the whole value.
Invalid pastes leave the value intact. Password fields do not advertise
clipboard commands.

Run `python3 tools/desktop/native-menus.py out/phase2-menus/quadra`
against a 640 × 480 HDA with its matching build log and kernel to exercise
these menus in a disposable QEMU overlay.

## 10. What the prototype does

* menu bar with an original emblem menu (About This Computer, Terminal, Clock,
  Read Me, Mac OS), File and Edit for native windows,
  Special (Clean Up Windows, Restart, Shut Down); pull-down menus with
  highlight tracking and a blink on choice;
* desktop pattern, overlapping windows with striped title bars, a close box,
  drop shadows, click-to-front, outline dragging;
* About This Computer: kernel, CPU, memory, and one bar per program with its
  resident size (like About This Macintosh), refreshed every 2 s while it
  is in front and every 6 s behind another window, redrawing only the
  lines whose figures changed (none while the screen is off; for a Mac
  that includes its RAM size, what is swapped out and "Starting"). The
  Bluebox and the app Macs come right after the Desktop, so the bottom of
  the window cuts off other programs first (four Macs fit), with a gray
  line under each: its Mac OS RAM size
  (macbox's `--ramsize`, else the `ramsize` of its `--config` file) and how much of it is swapped out. A Mac's number
  and bar are the macbox process's resident set (VmRSS), what it takes from
  Linux now: the Mac's RAM as far as Mac OS has touched it, the ROM pages,
  macbox itself and the window's pixels (which desk maps too, so they are
  also in the Desktop's row). It is not the RAM size: on a 16 MB IIcx a
  4 MB Bluebox whose pages were partly swapped out holds less than 4 MB,
  and the gray line says how much went to swap. Before the Bluebox opens
  its window (a 68030 boots it for a minute or more, and macbox-supervise
  restarts it after a crash) its row says "Starting", with the memory of
  the Mac's process under `/run/macbox/macbox.pid`: that pid is the outer
  macbox, which renames itself `macbox-ns` once its namespaces are set up,
  and the Mac is the `macbox` under its `macbox-init` (`about_mem.h`,
  `about_bluebox_mac`). Until that process exists the row says "starting"
  with no figure;
* clients: an analog clock (`deskclock`), a text viewer (`desktext`), a
  picture, document and PDF viewer ([Preview](preview.md), `deskpreview`), a
  web browser ([Expedition](expedition.md), `deskweb`), a polling benchmark
  (`deskbench`);
* Mac OS in a window (`desktop macbox`, or the menu), and each Mac of
  `macbox-run` in a window of its own, with a close box that shuts it down;
* an Application menu and Command-Tab for switching between windows;
* MacBox launchers in Finder and the Dock, and `desk-app` in Terminal;
* `deskstat`: memory and CPU per desktop process and macbox;
* a host test of the window manager (`make -C desktop test`): scripted input,
  screenshots, and a check that incremental painting equals a full repaint.

With a locally installed F1ACAD13 Quadra ROM the desktop reads two bitmap
fonts, including Chicago and its Apple and Command glyphs. The Terminal
uses Desk Sans for fixed cells. Desk Sans and the cube emblem are also
the fallback for missing or unrecognized ROMs. When the read-only System 7.5.3
disk is available at startup, Finder reads the compact computer, floppy,
Trash, folder, System Folder, document and shared folder icon families
from the resource fork of `System Folder/System`. The loader chooses
large and small artwork by display depth, with native fallbacks for missing
families. File-specific and custom volume icons take priority. No System
file artwork is stored in the repository. The native folder badges, CD,
network and SCSI device drawings are indexed pixel art.

### Control artwork on the Linux desktop

The desktop reads the four 16×16 vertical scrollbar arrows (up and down,
normal and pressed) from the Quadra ROM's `CDEF 1` resource. It checks
the resource header and bitmap checksum before using them. The checkboxes
and radio buttons use a different approach because `CDEF 0` draws them
with QuickDraw. A small System 7 program calls the Toolbox Control Manager
to draw all eight combinations of type, value and pressed state. It also
draws six scroll bars, which System 7.5 draws in colour on an 8-bit
screen, and the host keeps eleven 16×16 colour parts of them: the arrows
normal, pressed and dimmed, the thumb, and the track when it can scroll,
when there is nothing to scroll and when it is dimmed. Linux reuses the
resulting 8,712-byte file; an older 260-byte file still gives the
checkboxes and radio buttons. It handles input, focus, labels, menus and
list scrolling itself. No MacBox needs to run for these controls to work.
Missing artwork falls back to native drawing.

The controls follow System 7.5 (`controls.c`, `gfx_sb_*` in
`rom_controls.h`):

- Titles of checkboxes, radio buttons and popup menus, popup items and
  list rows are in the system font, Chicago, as the Control and List
  Managers draw them. `UI_SMALL` asks for the small font.
- The scroll bar of a list, a Finder window and the search window has
  16-pixel arrows at both ends and a 16-pixel thumb. Its arrows dim only
  when there is nothing to scroll. On a colour screen it uses the
  captured parts. On a 1-bit screen, or without them, it is the
  black-and-white System 7 bar: the ROM's arrows, a 50% gray track and
  a white thumb. Platinum keeps its flat gray track, a proportional thumb
  with a grip, and dims an arrow at the end already reached.
- On a 1-bit screen a dimmed title is drawn in black and every other
  pixel is cleared (`gfx_gray_out`), as System 7 grays text there. Its
  box stays black. Colour screens use gray ink.

To compare with System 7, a Retro68 program that draws the same controls
with the Toolbox, run in System 7.5.3 under QEMU, is the reference. The
desktop's code can draw them on the host with your ROM and capture by
compiling `gfx.c` with `-DDESK_ROM_PATH=...` and `-DDESK_WIDGETS_PATH=...`.

To generate this optional file locally, first build with `scripts/build.sh`
using your own `images/quadra.rom` and `images/system753.dsk`. Install
Retro68, hfsutils and QEMU for m68k. Set `RETRO68` to the toolchain prefix
if it differs from `$HOME/repo/toolchain/Retro68-build/toolchain`. Then run

```sh
tools/controls/build.sh
SKIP_KERNEL=1 SKIP_MACBOX=1 scripts/build.sh
python3 tools/desktop/controls-test.py
```

The capture uses a temporary System disk copy. The second build includes
`out/rom-check/widgets.bin` in the initramfs at `/usr/share/desktop/widgets.bin`.
Rebuild the disk image to include it on hardware. Regenerate the file when
changing the source System disk or ROM. Keep generated artwork local.

## 11. Not done yet

* **Keyboard shortcuts**: no Command-key equivalents in the desktop's own
  menus; the keyboard map for text clients is US only (Macs get raw codes and
  use their own keyboard layout).
* **Clipboard**: the session clipboard works between Macs and Linux
  programs (section 5); Terminal supports text copy and paste, and
  `PICT` is carried but not shown or converted on the Linux side.
* Free resizing with a grow box and general-purpose scroll bars.
* **Per-user sessions**: the programs run as the session's user, but desk
  itself still runs as root; no fd hand-off yet (section 8).
* **Mac palette in the hardware CLUT** while the Mac is in front (section 5).
* **Reduced palettes** still need hardware tests on 2-bit and 4-bit video cards.
* **Real hardware** still needs testing with the new page tracker.
  The LC II's V8 at 512x384 has room for the desktop but not for a 512x384 Mac
  window plus title bar; there the Mac should take the whole screen (the
  current full-screen mode) or use a smaller window.

## 12. Roadmap

1. More keyboard shortcuts and
   keyboard layouts.
2. Sessions: login window, per-user `desk`, fd hand-off, privilege drop;
   `desk-macos` runs macbox as the user in its sandbox.
3. Support Monitors-driven window sizes alongside the full-screen toggle.
4. Measure PMMU tracking on NuBus video and try a foreground palette option.
5. Clipboard between Macs and Linux clients: done (section 5,
   "Clipboard"); left: Cut/Copy/Paste in desktop text clients, PICT to PNG.
6. Toolbox-look widgets for Linux clients (buttons, scroll bars, text fields,
   standard file dialogs) in the client library. Finder currently draws its own controls.
   Mac applications' plain Open and Save dialogs are already the desktop's
   own (docs/native-file-dialogs.md).

## 13. Tests and evidence

Run `make -C desktop test` for host checks including file transfers and
Trash. After building the kernel and initramfs, run
`python3 tools/desktop/finder-test.py` from the repository root on macOS.
Add `--apps` after preparing the two demo disks to test opening and
reopening shared documents. Screenshots and logs go in `out/finder-test/`.

Run `python3 tools/desktop/finder-hfs-test.py` with the System 7 World
image, hfsutils and Retro68. It checks the Apple menu, compares the
transferred Photoshop resource fork with a separate MacBinary extraction,
and starts Photoshop. Inspect `out/finder-hfs-test/` for the screenshots.

The following measurements and screenshots predate Linux Finder.

* `make -C desktop test` (host, no QEMU): scripted menu, drag, close box,
  palette change, polling; incremental painting is compared with a full
  repaint after each step. 0 failures.
* QEMU, `desktop`: the session's clock and Read Me, the emblem menu open,
  About This Computer over Read Me, Read Me dragged (outline, then moved).
* QEMU, `desktop macbox`: Mac OS 7.5.3 boots to the Finder in a window; its
  Apple menu and About This Macintosh work through the window; the Mac window
  is dragged; the desktop's menu and About window open over it.
* QEMU, `macbox` (no `desktop`): the Mac still boots full screen to the
  Finder and no desktop runs.
* QEMU `-icount shift=8`: `deskbench idle|rows|full`.
* `tools/clipboard/qemu-test.py --disk out/rtb-test.dsk` (QEMU,
  `desktop macbox` and a second Mac started with `macbox-run` in another
  window): copy in Mac 1's Note Pad, click Mac 2, paste (screenshot, and
  `macpaste --mac` on Mac 2); `macpaste --desk`; `maccopy --desk` reaches
  the front Mac at once and Mac 1 after a click on its window; a
  background Mac is not sent it and cannot set it (`maccopy --mac` into
  it: the desktop refuses); 70 KB `maccopy --desk` is refused (exit 65); a
  100 KB Mac copy empties the desktop's clipboard; Edit > Show Clipboard.
  10 of 10 pass.
* `tools/appmacs/run-desktop-test.sh` checks that the SimpleText profile
  is installed and starts it using `desk-app` as the desktop user in QEMU.
  The first launch takes its snapshot offscreen.
  The test drags a document, opens File > New over the desktop, closes one
  document, and quits. It also checks crash isolation, snapshot replacement
  and the error note for a refused launch.
  `make -C desktop test` also checks paging and selection in the
  application switcher.

The scripts drive the pointer with QEMU monitor `mouse_move` and
`mouse_button` (relative moves; a large negative move first pins the
pointer to the top-left corner), using `scripts/qemu-test.py` options
`--append`, `--disk`, `--mon`, `--at` and `--shots` (`--icount` from the
integration branch's version for the benchmark).

### Control Panels

In Linux Finder, Apple menu > Control Panels lists only native settings
for Network, Displays, MacBox, Desktop Patterns, Sound, Users, Accessibility,
Snapshots, [Remote Access](remote-access.md) and [Startup Disk](#startup-disk). Each has its own icon. Network groups
settings by device. Each Ethernet card has a separate tab. See
[Networking](networking.md#network-control-panel) for details.

Use Tab and Shift-Tab to move between controls. A dotted outline marks
the current control. Disabled controls are skipped. Space toggles a
checkbox or presses a button. Arrow keys change a radio selection.
Return presses a focused button or the default button when editing a field.

- **MacBox Settings and Desktop Patterns** have dropdown menus. Click
  and drag to a choice or click once to leave the menu open. With the
  keyboard, press Space to open, arrows to browse, Return to choose
  and Escape to dismiss. Long menus have paging arrows.
- **Snapshots and Network** have scrollable lists. Drag the thumb,
  click the track or arrows, or use the wheel. The keyboard supports
  arrows, Home, End, Page Up and Page Down. In Network, use Ctrl-Page Up
  or Ctrl-Page Down to change adapter. Press Return on a Wi-Fi result
  to focus the password field or Join.
- **Long desktop menus** show arrows at the top and bottom. Click an
  arrow, hold it to turn several pages, or press Page Up or Page Down.
  Escape dismisses the menu.

The shared controls live in `desktop/src/controls.h`. A panel keeps
one `UiState` and supplies the same control IDs and rectangles to
`ui_draw` and `ui_event`. The panel owns its settings, scroll offsets
and text editing. Run `make -C desktop test` for host coverage and
`python3 tools/desktop/controls-test.py` for a 48 MB QEMU test after
building the desktop and initramfs.

Classic panels remain in the mounted System Folder > Control Panels.
Opening MacTCP from Linux Finder routes to Network. To configure
the Bluebox's private network, open MacTCP inside the Bluebox.

### Startup Disk

On a physical Macintosh, log in as a local administrator and open **Apple >
Control Panels > Startup Disk**. The disk labelled **Copland (this Mac)**
contains the running system. **Saved** marks the SCSI target recorded in
PRAM, which may be different. Select a disk, click **Set Startup Disk…**
and confirm with **Save**. Cancel is the default in the confirmation.
Choose **Special > Restart** in Finder when ready. The setting persists
until changed. To come back from Mac OS, select the Copland disk in its
Startup Disk control panel. [MacBox startup](boot-macbox.md) stays independent.

The panel checks hard disks on one built-in Macintosh SCSI bus (IDs 0–6,
LUN 0). It looks for a 512-byte Apple partition map with a Mac SCSI driver
and one recognizable classic HFS startup volume. It checks the blessed
System Folder, System and Finder forks. A valid disk still needs a System
version and driver compatible with the Mac. Raw MacBox volumes, CDs,
multiple bootable partitions on a target and HFS+ are outside this check.
Refresh repeats the checks on devices Linux has already discovered.

On a Duo in a Duo Dock or MiniDock whose SCSI port is a chip in the dock,
Linux registers the dock bus first, so the built-in bus is not `host0`.
The panel finds the built-in bus by its platform name (`mac_scsi.0`)
and does not list disks on the dock bus. PRAM records only a SCSI ID, so
a built-in disk whose ID a dock disk also uses is not listed either.
This was tested only against a fake sysfs tree, not on a docked Duo.

Install the matching kernel with `CONFIG_NVRAM=y` and the desktop image.
Only the active administrator's helper opens `/dev/nvram`. It rechecks the
target and old preference, writes the four-byte startup record at 0x78,
and verifies the entire 256-byte PRAM. If verification fails it attempts
to restore the old record. An invalid PRAM signature prevents writes.
No boot blocks or System Folders are modified by this panel.

For an offline 48 MB QEMU test, provide a Copland image beside its
`build.log`, a second bootable SCSI image and a bare HFS disk. The test
uses disposable overlays and a private PRAM file.

```sh
python3 tools/desktop/startup-disk-test.py path/to/HD30_512.hda other.hda bare.dsk
```

### Displays

In Linux Finder choose **Control Panels > Displays > Match desktop** to
restore the default. New MacBoxes use 8-bit indexed color on a 256-color
desktop, 16-bit RGB555 on a Thousands desktop and 32-bit xRGB on a Millions
desktop. MacBoxes use 8-bit guest pixels on 1-, 2- and 4-bit displays.
The compositor converts them to the screen's palette. RAM size does
not change the depth. Existing boxes keep their original depth.

An explicit system choice applies to new Macs and apps. A private
application's **MacBox Settings** selection takes priority. Choose
**Inherit** there to use the system setting again.
The launcher separates 8-bit indexed, 16-bit
RGB555 and 32-bit xRGB snapshots by depth, memory and component set.
See [MacBox settings](control-panels.md) for per-app overrides.
The server sends the depth in DESK_WELCOME. The Mac requests the corresponding
shared pixel format and checks the snapshot depth and stride before restoring.

The interactive Finder demo boots QEMU at 800×600×24 (DAFB stores one
32-bit word per pixel) and defaults to Millions. QEMU's 1152×870 mode
supports up to 256 colors and defaults to indexed video. Choosing a higher
depth there gives QuickDraw a direct-color screen. Linux maps the result
to the hardware palette. Saved choices persist on a writable Linux disk.

System 7 can select Grays when the window size differs from the display
saved in its System Folder. On a color desktop MacBox checks the main
QuickDraw device when Finder or the target app reaches idle. If needed,
the guest Palette Manager selects Colors at the existing depth before
snapshot preparation finishes. Later changes in Monitors are left alone
for that session. For non-windowed images see `scripts/mac-display-colors.py`.

Run `python3 tools/desktop/macbox-depth-test.py` after building to exercise
selection, snapshot restoration and the visible Mac menu colors. Pass
`--hda out/desktop-color/quadra/HD30_512.hda` to also check a 24 MB guest.
Run `python3 tools/desktop/finder-color-test.py` for direct
color, the Displays panel and separate snapshot caches. Run
`python3 tools/desktop/finder-hfs-test.py` for the indexed HFS workflow.
Both tests require the local System 7 image with Photoshop 3.

### Screen depth

**Displays > Screen** sets the depth of the real screen, not only of new
Macs. It lists the depths the screen can have and says how each one
applies. Only an administrator can change it, like the MacBox depth.

- **At once.** The frame buffer driver changes depth itself
  (FBIOPUT_VSCREENINFO). Today only the RasterOps ColorBoard 264 does,
  between Black & White, 4 Grays, 16 Colors and 256 Colors (kernel
  patch 0222, register from MAME, unverified on the card), and only when
  Mac OS left it at one of these. The desktop finds them by asking the
  driver with FB_ACTIVATE_TEST, so another driver that learns to change
  depth appears here with no change to the desktop.
- **After a restart.** The card's primary init picks its mode from the
  card's slot PRAM before Mac OS and Penguin start. Displays reads the
  card's declaration ROM (`/sys/bus/nubus/devices/slot.N/rom`, kernel
  patch 0221) for the mode sResources (0x80, 0x81, ...) and their depth at
  the screen's size, and the Mac's PRAM (`/dev/nvram`) for the slot's
  record: the board ID, then six bytes of the card's own. It uses the
  byte that holds the mode the screen is in now, and only if exactly one
  does: then it writes the byte the card's own driver last wrote. The
  record is looked for at 0x46 + 8 x (slot - 9) and, if not there, at the
  one place in PRAM that fits. Choosing such a depth writes that byte,
  reads all of PRAM back (and puts the byte back if anything else
  differs), and shows **Restart**. A depth that changes at once is
  written there too, so the next start keeps it, as Monitors does.

Neither route was tested on a real card. On the IIcx's ColorBoard 264 the
PRAM byte is found only if RasterOps keeps the mode as one of the vendor
bytes, and Mac OS may still switch to the depth saved in its System file
(the `scrn` resource Monitors writes) after the card's primary init: then
the screen comes up at that depth, and Monitors in Mac OS is the place to
change it. Built-in video (no slot ROM), a card without a mode byte that
fits, a kernel without patch 0221, or the console palette
(`DESK_CONSOLE_PALETTE`) leave only the current depth, with the note "Set
in Mac OS (Monitors) before Linux starts".

**What a live change does.** The desktop stops direct drawing, keeps its
picture (it draws in its own 8-bit palette numbers at every indexed
depth: on the frame buffer itself at 256 colours, in a shadow below),
switches, loads the palette for the new depth and repaints everything. A
Mac in a window keeps running: below Thousands every Mac has 8-bit pixels
and the desktop converts them, so its depth, its snapshot cache
(`app-desk-8-ramN`) and its snapshots stay the same. A snapshot taken while the
screen showed greys may hold a Mac in Grays; on a colour screen MacBox's
check at the first idle (docs/desktop.md, "Displays") should set Colors
again (from reading video_desk.cpp, not run). The desktop
republishes `/run/desk/depth` for new Macs. Native programs that were
already open keep the artwork they chose for the old depth until they
are opened again. A change to or from Millions needs a restart: its rows
and pixels are another layout.

`desk.log` says what was found (`screen: slot B: mode 0x83 (8 bpp) in
PRAM at 0x58; 5 modes in the ROM`, or why not) and every change.
`make -C desktop test` checks the ROM and PRAM logic (`test_screenmode`,
on synthetic ROMs from `tools/cards/mkdeclrom.py`).
`python3 tools/desktop/screen-depth-test.py` runs the panel in QEMU's
q800 with a synthetic ColorBoard 264 ROM on slot 9 and
`video=macfb:depthtest`: 8 to 4 bpp at once, Millions for the next start,
back to 8, with the PRAM byte checked each time (QEMU's card goes on
showing 8 bits a pixel, so its screen is scrambled between). `fbcolors -d BPP`
(as root, desk stopped) checks a depth change without the desktop.

Later: with the card passed through to a MacBox (docs/nubus-passthrough.md)
Mac OS's own driver and Monitors would set any mode the card has. That
needs the card not to be Linux's screen, so it waits for a second screen.

## Network volumes

Use Go > Connect to Server (Command-K) to open an SMB or AppleShare
volume. Go > Network (Command-Shift-K) lists connected volumes and
lets you disconnect. See [Network volumes](network-shares.md) for
addresses, login options, EtherTalk setup and limitations.

## Dock, Spaces and Window Overview

By default the Dock hides only when a window overlaps it: a window must
cover a third of the Dock's height. Moving the window away, minimizing it
or closing it brings the Dock back.

In [Control Panels > Dock](control-panels.md#dock), choose to hide the
Dock whenever any window is open (a Finder folder included, so windows
can use the bottom of the screen), keep it visible, turn it off, or keep
the default. Save stores the choice for your account. With the any-window
mode, a MacBox with no visible windows leaves the Dock visible on an
empty desktop. With the Dock off, minimize animates to the Application
menu, and the [Opening dialog](#the-opening-dialog) sits at the bottom
of the screen instead of above the Dock.

Move the pointer or drag an item to the bottom edge to reveal the Dock.
With effects on, a hidden Dock slides up over about 150 ms and slides
back down when the pointer leaves; each frame repaints only the Dock's
columns. The launch bounce follows the clock, so a busy machine skips
frames instead of slowing the hop.
Move up away from the Dock to hide it again. A Dock icon's menu,
Command-Option-D or F12 switches between always visible and the last
hiding mode for the current session.

Click Finder to raise a folder in this Space, restore a minimized folder,
or open Everything when none are open. Window Overview, Terminal and
[Expedition](expedition.md) follow Finder, always in that order. Clicking
Terminal or Expedition brings its front window forward, or starts it when
none is open. Every Terminal and Expedition window belongs to its tile,
whatever its title says (Expedition shows the page's).

Drag an application or its Finder alias onto the Dock to pin it. Dropping on Trash
still moves the item to Trash. Finder stores the original application
path in `~/.dock-pins` for this account. The application stays in place,
and deleting a desktop alias leaves the pin intact. If the original
moves, remove the old pin and drag the application in again.

The Dock shows up to 12 launchers. Pinned apps appear first, with
remaining slots filled automatically from Mac > Applications.
The Dock uses the 32×32 application resource and transparency mask.
If the application supplies only small artwork, Finder falls back to it.
Hover enlargement uses a cached, smoothed image on color displays with
at least 8 bits per pixel. Icons shrink as the Dock fills. Hover for names and a larger icon when
space permits. A black triangle marks a running app. When the Dock is
visible during snapshot creation or restore, the newest launching app
bounces until it is ready.

Hold a Dock icon for 450 ms or right-click it for a menu. Drag to a
command and release, or release over the icon and click a command.
Escape or a click outside dismisses the menu. A quick click still
activates the item. Finder offers common folders and open windows.
Window Overview lists Spaces. Terminal and Expedition offer a new window
when running, and list their windows.
Use Show in Finder to select an app in its original folder. For a manually
added launcher, Remove from Dock deletes only the pin.
Empty Trash opens Finder's confirmation dialog. Running windows offer
actions based on their state and whether the client supports closing.

Press Command-M to minimize the front window, or click the small line
button beside a native window's zoom box. A MacBox and its palettes
minimize together. Click a thumbnail to the right of the divider to
restore it on its original Space. Click Trash at the far right to open it,
or drag selected Finder items onto it to move them to Trash.

Press F9 or click Window Overview in the Dock. The menu bar and Dock hide
while windows spread into application groups. The transition eases in
and out and its length comes from the Speed setting (eight frame
periods). Window images draw up to 60 frames a second and take their
position from the clock, so slow frames skip ahead. If the machine falls
behind twice running, the transition draws fewer frames and then
switches to outlines for the rest of that run. The top strip starts with
four Spaces. The larger previews below belong to the current Space and
include minimized windows. Finder folders and Terminal windows each form
a group. Other windows group by their displayed application name. A MacBox
and its palettes move as one unit. Closed and preloading apps stay hidden.

- Click a preview to bring it forward, or cycle through previews with
  Tab and Shift-Tab and press Return. Escape or F9 returns to the desktop.
- Click **+** to add a desktop. The strip shows the new desktop. Click its
  preview to enter. The **×** removes an empty desktop. One ordinary
  desktop always remains. The strip pages four Spaces at a time using
  its arrows or Page Up and Page Down. Empty Spaces require no additional
  screen buffers. The open window and MacBox memory limits still apply.
- Drag a preview onto another ordinary desktop to move it there. Page
  Up and Page Down also work during a drag. Ctrl+1 through Ctrl+9 select
  the first nine Spaces. Add Shift to move the front window between
  ordinary desktops. Ctrl+Left and Ctrl+Right switch to adjacent Spaces.

Use [Control Panels > Mission Control](control-panels.md#mission-control) to
choose the animation, speed and preview cache limit. Transitions use integer
scaling and skip late frames. In Automatic mode on the low-overhead
Quadra image, F9, returning to a window, switching Spaces from the overview
and dragging a preview use black-and-white outlines. Window images appear
once the overview settles. Set DESK_NO_SPACE_OUTLINE alongside DESK_NO_EFFECTS
to switch immediately without outlines.

### MacBox Spaces

To boot a complete System Folder or an existing HFS disk directly into
a Space, see [Boot a whole Mac](boot-macbox.md).

Click the small diagonal arrows next to the close box on a MacBox title
bar. In an integrated app such as Photoshop, use the raised button with
two arrows immediately left of the Application menu icon at the right
end of the menu bar.
Control–Command–F works from either kind of MacBox.

The window outline expands and the Mac gets a Space of its own. The
entire Mac display is visible, including the Mac's menus and palettes.
Smaller Mac screens remain centred at their original resolution. The
low-overhead Quadra image uses three outline steps, with no full-screen
scaling. Set DESK_NO_SPACE_OUTLINE alongside DESK_NO_EFFECTS to disable
this exception.

Press F9 to see the Spaces. Select a desktop to return to Linux or use
Command–Tab to switch applications. The guest continues to run at
[lower priority](control-panels.md#cpu-priority). Selecting its Space
restores the same running guest. Press Control–Command–F again or click
the **×** on its Space in Overview to return it to its original desktop.
If that desktop was removed, another ordinary desktop takes its place.
Quitting the guest removes its Space.

When a Mac booted directly into a Space returns to a window, the host
menu and title bars can hide the bottom 40 rows of its original display.
Click the arrow at the right of the title bar, scroll over the Mac or
press Control–Page Down to reveal the bottom edge. Use Control–Page Up
to restore the Mac menu. Expanding the window shows the entire display.

Linux still provides input, disk volumes, networking, remote access and
Force Quit. A dedicated Space changes scheduling and presentation without
restarting the guest or restoring a snapshot. It remaps the guest's video
memory only for direct drawing (below).
Use `python3 tools/desktop/macbox-space-test.py IMAGE_DIR` to exercise this
on a disposable QEMU overlay of a prepared Quadra image with Photoshop.

#### Direct drawing

A Mac in a dedicated Space can draw straight into the frame buffer. Its
screen must have exactly the frame buffer's format: 8 bits on an 8-bit
PSEUDOCOLOR display with the window buffer at the frame buffer's stride,
or 1 bit on a MONO01 display such as the SE/30's. Once desk has drawn
nothing of its own for a second, it sends macbox the frame buffer
descriptor (`DESK_DIRECT`, [deskproto.h](../desktop/src/deskproto.h)).

1. In the Mac thread, at its next 60 Hz interrupt, macbox maps the frame
   buffer over the Mac's screen with `MAP_FIXED` and copies the picture
   there ([direct_swap.h](../macbox/basilisk/direct_swap.h)).
2. desk stops polling and copying that window.
3. Before desk draws anything itself (F9, a menu, Command-Tab, the
   magnifier, leaving the Space, a palette change, a remote viewer), it
   sends OFF and waits up to 300 ms for macbox to put the window buffer
   back. macbox restores the whole memfd as one mapping, so PMMU page
   tracking keeps working. At a shadow depth it restores the anonymous
   shadow screen instead.

Some frame buffers start part-way into a page; the SE/30's starts at
`0xfe008040`. A 1-bit shadow screen then starts at the same offset in its
own page (`DESK_WINDOW` `fb_page_offset`). An 8-bit frame buffer must be
page-aligned.

The Mac's 8-bit colours are gamma-corrected and never match the desktop
palette, so while the Mac draws directly, desk loads the Mac's own colours
into the CLUT. On revoke it puts its own palette back and repaints the
window through its translation table.

Direct drawing is off by default. Turn it on with `/etc/desk/direct-fb`
or `DESK_DIRECT_FB=1`; `/etc/desk/no-direct-fb` or `DESK_NO_DIRECT_FB=1`
turns it off even then. desk reads them when it starts.

It is opt-in because it gives a sandboxed Mac more than its own window.
desk passes macbox the frame buffer descriptor, and a mapping cannot be
taken back from another process. macbox closes the descriptor and maps
its window again on revoke, but a compromised macbox could keep the
mapping and draw over desk (look-alike dialogs, [sandbox.md](sandbox.md)
section 3) or reload the CLUT through the frame buffer ioctls that the
seccomp filter already allows. desk only logs a Mac that does not give
the screen back within 300 ms. Making it safe by default needs a way to
revoke the mapping, for example a kernel helper that zaps the Mac's PTEs
for the frame buffer. The first three offers and revokes are logged
in `/run/desk/desk.log` (`direct drawing offered ...`, `gave the screen
back in N ms`). macbox logs `direct drawing on`.

Speedometer 4.02 Graphics, visible, in Snow (SE/30 model, 1-bit, 16 MB,
model time; the Bluebox booted into its own Space):

| Build | Graphics | Test length | desk share | CPU |
|---|---:|---:|---:|---:|
| main | 0.014 | 263–270 s | 23.7% | 0.030 |
| this branch, switch off | 0.014 | 260–264 s | 23.6% | 0.031 |
| this branch | **0.025** | **186 s** | 13.4% | 0.032 |

Each figure is n=2 per build. Snow is deterministic, so the two runs of a
build agree. In an integrated window, where direct drawing
never applies, Graphics was 0.008 against main's 0.009, and CPU was
0.025/0.026 (visible) and 0.046 (minimised) against 0.026/0.047. The
check boxes in Speedometer's Performance Rating dialog sometimes needed
more than one click in the Space with direct drawing; the cause is not
known yet.

In QEMU q800 (8-bit DAFB at `0xf9001000`, `-icount shift=8`), a SimpleText
app Mac got the frame buffer in its Space and drew in the right colours.
It gave the screen back for F9 in 204–258 ms of guest time and got it
again afterwards. In one of four runs, the second revoke went past
desk's 300 ms limit. Its window still updated after it went back to the
desktop. On the 68040 the frame buffer mapping is uncached, so the
Quadra's gain is still to be measured.

##### The Bluebox full screen at 1 bit (not working yet)

Round 5 of the 68030 work (December 2026) tried to make direct drawing the
normal way for the Bluebox on a 1-bit screen such as the SE/30's. On
main this never happens: the Bluebox's window is 504×298 (the screen
less the menu bar), Control-Command-F keeps that size, and a Space was
granted only to a Mac with a close box, which the Bluebox lacks. So
desk never offers it the frame buffer.

The branch `desktop/fullscreen-direct` (not merged) adds three changes:

- `/etc/macbox/console-space` (boot word `macspace`) lets the Bluebox
  start full screen in a Space of its own (`/etc/macbox/no-console-space`
  turns it off).
- desk rests while a Mac draws directly: its next look is 5 s away, with no
  1 s ceiling (off: `/etc/desk/no-direct-rest`).
- desk tells a screen-sized Mac that it may draw directly at 1 bit
  (`DESK_WINDOW` `direct_bits`), and macbox sets the screen to 1 bit at the
  first Finder idle point (off: `/etc/macbox/no-direct-depth`). Without
  this, the Bluebox starts at its window's 8 bits, which never matches
  the 1-bit frame buffer, so macbox refuses the offer (format).

Speedometer 4.02 CPU, visible, in Snow (SE/30 model, 16 MB, model time):

| Variant | Score |
|---|---|
| Window (today's default) | 0.224, 0.224, 0.224 |
| Space, Mac at 8 bits, no direct drawing | 0.226, 0.224, 0.225 |
| Space, Mac at 1 bit, direct drawing | no score: the screen froze (5 of 5 runs) |

The Space by itself gains nothing measurable. With direct drawing, macbox
logs `screen depth 1 bpp (shadow screen)`, `direct drawing on (1 bpp, 64
bytes/row, 512x342, shadow screen, 1 times)` and `desktop grays at 1 bpp:
SetDepth result 0`. The screen shows Speedometer's splash and then its
registration notice, both drawn directly. After that the screen and the
pointer never change again, and neither log says why. Either input stops
reaching the Mac or the Mac stops drawing.

Open questions, in order: whether desk's 5 s rest causes the freeze (a run
with `/etc/desk/no-direct-rest` and desk's log kept on disk is prepared but
not yet run); whether input still reaches macbox while it is frozen; and
whether a change made since #87, when 1-bit direct drawing worked in Snow,
breaks it together with `ShadowHold`: the tick-paced interrupt, the quiet
input scan or the wait pace. Until this is fixed, do not combine
`/etc/desk/direct-fb` with the Bluebox set to 1 bit by hand in Monitors:
it is likely to freeze the same way.

#### Sound in a MacBox Space

The active full-screen MacBox in a dedicated Space is the only guest
heard through the [Quadra speaker or QEMU bridge](control-panels.md#sound).
Linux owns the device and applies the Sound panel's volume and mute
settings. At 100% volume it can copy the guest's 22,050 Hz mono samples
directly into the output block. Lower settings use a volume table.
The Sound panel's test tone and microphone permissions still apply.

Opening Overview suspends guest sound. The desktop discards queued audio
when the dedicated guest takes or releases the display, so returning to
Finder resumes the normal mix without replaying old blocks. The mixer
accepts guests on the current desktop and skips hidden, minimized and
shaded windows. Only the focused MacBox can receive microphone input.

## Installing classic applications

Run the interactive demo after building the guest. Repeat `--import FILE`
to stage selected files in Mac > Downloads. Use `--cdrom IMAGE` to attach
a read-only CD. See [Networking](networking.md) for a browser example.

* Double-click ZIP, BinHex, MacBinary or classic StuffIt archives to expand
  beside the source. Pick a fresh name if that folder exists. The native
  decoder accepts up to 64 MiB input and 64 MiB expanded content. It
  restores Finder information and both forks for classic Mac formats.
  ZIP restores AppleDouble forks from __MACOSX entries. Supported StuffIt methods are stored,
  RLE and 13. For newer StuffIt and SITX, use the demo's host import with
  `unar` installed. Support depends on the archive and host decoder.
* For a permanent local copy, copy the entire application folder to **Mac**,
  then drag the application inside it to **Applications**. This creates an
  alias. Pasting an application there also creates an alias. Opening an app
  on a mounted HFS volume or HFS CD adds an alias back to the original.
  Keep that disk mounted to use the alias. Finder preserves an existing
  item of the same name. An executable copied by an older build needs to be
  reopened from its original folder to recover access to its data.
* MacBox stages a dedicated application folder outside **Mac** in a private
  `Mac/Launch.*` folder for the session, including nested data, resource forks
  and Finder information. It leaves the source untouched. Automatic staging
  stops at 64 MiB, 2,048 entries or 16 levels and refuses symbolic links and
  mount crossings. A loose app at a volume root or in a general folder such
  as Downloads or Desktop brings only its own forks. Use a permanent local
  copy for larger folders and for programs that write beside themselves.
* File > MacBox Settings controls RAM, depth, CPU priority and whether an app opens
  in the Bluebox (**Run in**). Installed shortcuts use their private disk. A
  private MacBox starts its application without the Finder. Check **Start
  with the Finder** for an application that needs the Finder (see
  [App Macs](app-macs.md#private-macs-without-the-finder)).
* Opening an installer (a name containing Install or Setup, or a .sea
  file) first asks where it installs. **Own MacBox**, the default (Return),
  runs it as below; on a 68030 with more than 24 MB the default is
  **Bluebox** instead ([Sharing the
  Bluebox](control-panels.md#sharing-the-bluebox)). **Bluebox** runs it in the Bluebox, onto the Bluebox's
  disk, as on a real Mac: its extensions and control panels load for
  every application in the Bluebox, and an installer that asks to restart
  restarts the Bluebox and quits the applications in it. Copland watches
  the Bluebox's catalog while it installs and adds a launcher to
  Go > Applications for each new application. These launchers always open
  in the Bluebox; Open in Own MacBox and MacBox Settings say so. The
  watch ends a minute after the last new application appears, when the
  Bluebox restarts, or after 30 minutes. Remove such an application the
  classic way, inside the Bluebox. CD-ROMs and disk images still install
  in a MacBox of their own, and so does every installer on a machine
  without a Bluebox (12 MB or less).
* Installers in their own MacBox open as integrated windows on a private
  System 7 disk. The hidden Bluebox starts alongside Finder on systems with at
  least 25 MiB visible to Linux. On a Mac with 64 MB or more (56 MiB
  visible) and enough free memory and space in /run, desktop login also
  prepares a temporary, per-user snapshot for small installers (1 MiB
  application partition plus System overhead). The snapshot holds the
  Linux Toolbox agent waiting to start the installer, without the Finder
  ([App Macs](app-macs.md#private-macs-without-the-finder)). Only fresh installs with matching memory and depth
  can reuse it. They copy changed disk sectors into their own overlay
  before resuming so installed applications survive cache removal.
  Existing installation disks use their own boot state. For CD-ROM,
  .iso, .toast, .img and .dsk, open the medium and run its installer there.
  Images must be compatible with the Mac's disk or CD driver. File-backed
  images have an 800 MiB cap and require free space for a temporary copy.
* Use the default System 7 destination. Every two seconds Copland checks
  for new APPL files outside the System Folder and adds launchers to
  Go > Applications. Existing entries are preserved. Quit the installer
  normally. After shutdown Finder selects the first new application.
  The launcher is a small .macapp file. After the private disk closes,
  Copland reads its HFS catalog under a shared lock and saves Finder info
  and a compact resource fork in .finf and .rsrc beside the launcher.
  Finder and the Dock can then display the application icon offline.
  Application code and support files stay together on the private disk.
* Each source path identifies a private writable System disk overlay.
  Shortcuts refer to that installation. Moving a source changes its identity.
  Deleting a shortcut leaves the installation on disk. The shared Unix
  folder is writable across these Macs. Only run software you trust.
  The interactive QEMU demo keeps state through Mac restarts **within the
  same Linux session**. Quitting QEMU discards the demo installations.

Run `python3 tools/desktop/test-archives.py` from the repository root for
host archive checks and `make -C desktop test` for window management tests.
`HOME=<scratch dir> python3 tools/desktop/bluebox-test.py` checks in QEMU
that the Bluebox's window is called Bluebox, that `desk box-route` takes
`bluebox` and `private` for one request, that SimpleText opens in its own
MacBox or in the Bluebox as asked, and that an installer run in the Bluebox
is opened by its Finder while desk-local watches its catalog. Its last
step rewrites `/run/copland/macbox.env` to describe a 68030 with more than
24 MB (QEMU's q800 is a 68040) and checks the default of [Sharing the
Bluebox](control-panels.md#sharing-the-bluebox): an application in Mac
with nothing saved routes to the Bluebox (`main`), while `desk box-route
KEY saved`, the word desk-local sends for a staged copy of an application
from outside Mac, and the SimpleText profile route to their own MacBox
(`private`); a saved `0 0 0` keeps the application in its own MacBox, and
with the 13 to 24 MB tier it keeps its own MacBox too. `saved` means the
saved setting only, without this Mac's default. The test restores the file
afterwards. hfsutils
needs a writable `HOME`; run `tools/appmacs/run-across-test.sh` first for
its disks.

### HyperCard on System 7 World

The HyperCard 1.2.5 copy in Applications > Hypercard freezes in the
“Where is Home?” dialog on the tested System 7.5.3 MacBox. Supplying the
Home stack next to the executable lets it draw the first card, but it
still stops responding. A sample during the freeze showed the Quadra ROM
memory manager coalescing free blocks at ROM offset 0xe1b4. The cause of
the invalid heap state is unresolved. Changing the Mac RAM to 8 MB or
using indexed color did not restore interaction.

With your own HyperCard 2.4.1 CD, run the Finder demo with
`--interactive --cdrom /path/to/HyperCard241.iso`. Open CD-ROM, then the
HyperCard volume in the installer Mac. Choose Software Installers >
HyperCard Installer > Installer. Easy Install onto System 7 World includes
the 68k application and Home stack. Quit the installer and wait for
HyperCard.macapp in Linux Applications. Shut down the installer Mac,
then open that shortcut. Keep the installed folder together.

To check input, click Stack Kit on the Home stack, press Command-O, click
Desktop and click Cancel. The file list should change to the volumes and
then the dialog should close. This worked in the 800×600 direct-color demo.


### Classic HFS on external SCSI volumes

The hardware desktop mounts classic HFS partitions through read-only loop
devices when available. Local administrators can read the raw mounted loop
device, including unused sectors in that partition. After drawing the desktop, Finder starts one background reader for the
mounted read-only HFS loops, working through them one at a time. Each
completed catalog is sorted by file ID for binary lookups. The demo
snapshot and command-line tools still index synchronously.

Directories can open while the catalog is pending. Finder shows
`Indexing...`, then applies Finder flags, sizes and types and fills in
resource icons four items at a time while idle. File opens and copies
should be retried after indexing finishes. Copies from a classic HFS
loop with an unreadable catalog fail to avoid dropping resource forks.
Directory enumeration and individual resource reads still use synchronous
I/O.
List sizes include both forks. Get Info shows the data and resource sizes
separately. Copying an item exports its Finder info and resource fork to
hidden `.finf` and `.rsrc` sidecars. Keep the sidecars with the data file.
The classic catalog reader handles up to eight volumes, each with up to
32,768 files and 32-bit signed byte offsets. HFS+ and ISO volumes use
the normal Linux mount view. If no loop device is available, a classic
disk can still mount with only data forks visible.
