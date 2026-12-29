# Linux Finder, Dock, Control Panels and Mission Control: feature spec

Status: **approved 2026-12-21** (macOS shortcuts, one PR, Space is Quick Look). Scope is the native desktop (`desktop/src`):
the Linux Finder client, the `desk` server's Dock and Mission Control, and the
native Control Panels. Nothing here changes macbox or the guest Mac OS.

Targets and budget are unchanged from [desktop.md](desktop.md#1-constraints):
LC II (68030/16 MHz, no FPU, 8-bit, no back buffer) must stay usable; the
Quadra 610 is the reference for "smooth". Every animation must have an
instant/low-overhead fallback that `wm_effects == 0` selects, and idle must
still cost nothing.

Priority: **P1** ships in this PR, **P2** ships in this PR if time allows
(otherwise a follow-up PR), **P3** is listed for completeness and not planned.

---

## 1. What exists today (baseline)

| Area | Present |
|---|---|
| Finder | Icon/small icon/list views sorted by name, size, kind, date, label; spring-loaded folders; move/copy/Option-copy; cut/copy/paste; aliases; Trash with Put Away; Get Info; Find (selects a match in this folder); labels; path bar; hidden-file switch; context menus; Go menu shortcuts (Cmd-Shift-H/A/D/O/C/K/G/T/.) |
| File drag | A single 32×32 dotted square at the pointer, whatever the selection. Drops only onto Finder windows, the Dock and Trash. |
| Dock | Pins, autohide modes, hover enlargement, launch bounce (20 table steps at 65 ms, repainting the union rect and the launching window every step). Show/hide is instant. |
| Control Panels | Fixed, unsorted list in `show_panels()` (`wm.c`): Network, Displays, MacBox, Desktop Patterns, Sound, Users, Accessibility, Snapshots, Remote Access, Startup Disk, Mission Control, Dock. |
| Mission Control | 8 fixed steps with quadratic ease-out, step-driven (a slow frame slows the whole animation), 16/26/50 ms frame periods, bounding boxes on the Quadra profile. |

## 2. File dragging (P1)

1. **Real drag image.** Replace the 32×32 square with a picture of what is
   being dragged:
   * ≤4-bit or `wm_effects == 0`: dotted outlines of each selected icon and
     its name, offset as they sit in the window (System 7 behaviour).
   * 8-bit with effects: the icons' masks drawn 50% stippled (checkerboard)
     over the screen, saved-under like the cursor. No alpha blending, so it
     costs one masked copy per frame.
   * Cap at 12 outlines; beyond that draw the first 12 and a count badge.
2. **Drop-target feedback.** The window under the pointer gets a 2-pixel
   inset highlight frame (Mac OS 8 style); a folder or application icon
   under the pointer inverts; the Dock tile and Trash highlight as today.
3. **Copy/alias cursor badges.** Option shows a "+" badge (copy),
   Command-Option an alias arrow; crossing a filesystem shows "+"
   automatically. A drop that will be refused (read-only target, dropping a
   folder into itself) shows the "no" badge and the drag snaps back.
4. **Drop onto applications.** Dropping files on an application icon (in a
   window, on the desktop or on a Dock tile) opens them with it, using the
   existing odoc routing. Ineligible apps don't highlight.
5. **Drop into a MacBox window.** Dropping Finder items on a Mac window copies
   them to Mac Share (`~/Mac`) and asks that Mac's Finder to reveal them.
   (Reuses File > Sharing's copy path.) P2.
6. **Auto-scroll.** Holding a drag within 12 px of a window's edge scrolls it.
7. **Snap-back.** A cancelled drag (Escape, refused drop) animates the
   outlines back to their origin in 4 frames (skipped without effects).
8. **Drag to a Space.** Dragging items into a Mission Control Space thumbnail
   is out of scope (P3).

## 3. Finder: modern Mac OS behaviour and shortcuts

### 3.1 Selection and navigation (P1)
* **Marquee (rubber-band) selection** in icon and list views, Shift/Command to
  extend; drawn as a dotted XOR rectangle.
* **Command-click** toggles one item; **Shift-click** in list view selects a range.
* **Type-to-select**: typing a name prefix selects the first match (resets
  after 1 s), as on System 7 and macOS. Tab / Shift-Tab move alphabetically.
* **Back/Forward history** per window: Command-[ and Command-], plus
  Command-Down to open and Command-Up for parent (existing).
* **Option-double-click / Command-Option-O** opens and closes the parent window.
  On a Mac application they open it in the Bluebox instead (File > Open in
  Bluebox; see [Sharing the Bluebox](control-panels.md#sharing-the-bluebox)).

### 3.2 Keyboard shortcuts (P1)
Adopt macOS bindings. Changes from today are marked ★.

| Shortcut | Action |
|---|---|
| Cmd-N ★ | New Finder window (was New Folder) |
| Cmd-Shift-N ★ | New Folder |
| Cmd-Option-N ★ | New Folder with Selection |
| Cmd-1 / 2 / 3 ★ | Icon / List / Column view (3 is new, see 3.4) |
| Cmd-J | View Options |
| Cmd-Shift-. ★ | Show/hide hidden files |
| Space / Cmd-Y ★ | Quick Look (was Put Away; Put Away becomes Cmd-Delete inside Trash, as on macOS) |
| Cmd-Delete | Move to Trash (Put Away when in Trash) |
| Cmd-Shift-Delete ★ | Empty Trash (confirm); with Option, no confirm |
| Cmd-Z ★ | Undo last move, rename, trash, new folder or duplicate |
| Cmd-Option-V ★ | Move here (paste after Copy moves instead of copies) |
| Cmd-E ★ | Eject selected volume |
| Cmd-R ★ | Show original (alias); Refresh moves to Cmd-Option-R |
| Cmd-Shift-F ★ | Recents (recently opened files) — P2 |
| Cmd-Option-S ★ | Show/hide sidebar (see 3.3) |
| Cmd-Option-P | Path bar (existing) |
| Cmd-/ ★ | Status bar (item count, free space) |
| Return | Rename (existing) |
| Cmd-Shift-G | Go to Folder (existing) |
| Cmd-, ★ | Finder Preferences |
| Cmd-Shift-? ★ | Help: a native window listing all shortcuts |

All new Finder commands get menu items with their key equivalents, so menus
remain the discoverable reference.

### 3.3 Window furniture
* **Toolbar** (P1): Back, Forward, View switcher, Action (gear) menu, Search
  field. Hidden by Cmd-Option-T; off by default under 512×384.
* **Sidebar** (P2): Favorites (Applications, Desktop, Documents, Downloads,
  Home, Mac Share), Locations (volumes, Network), Tags (labels). Dragging a
  folder in adds it to Favorites (`~/.finder-sidebar`).
* **Status bar** (P1): "N items, X MB available"; selection count when selecting.

### 3.4 Views
* **Column view** (P2): Miller columns, 140 px each, horizontal scroll; the
  last column previews the selected file (icon, size, dates).
* **List view disclosure triangles** (P1): expand folders inline (System 7.5
  had this); Option-click expands recursively (depth limit 8).
* **Sort by clicking column headers** (P1), click again to reverse.
* **Calculate folder sizes** option (P2, off by default; computed in the
  idle metadata pass, cancellable).
* **Per-folder view memory** (P1): view mode, sort, icon size and window
  frame are saved per folder in a `user.finder.view` xattr, falling back to
  `~/.finder-views`.

### 3.5 Files
* **Quick Look** (P1): Space shows a floating preview of text (first 64 KB),
  PICT/PPM/GIF images (scaled, dithered to the palette) and otherwise a
  large icon with Get Info data. Arrow keys move through the selection.
* **Undo** (P1): one-level undo journal for move, rename, trash, duplicate,
  new folder, alias. Copies are undone by trashing the copy.
* **Conflict dialog** (P1): when the destination exists, ask
  Replace / Keep Both / Skip / Stop, with "Apply to all". Today the
  operation silently refuses.
* **Progress window** (P1): copies/moves over 1 MB or 50 items run in a
  child process with a progress bar and Stop button; Finder stays responsive.
* **Search** (P2, built): Cmd-F opens a Search window that finds by name
  as you type, from an index kept by `deskindex` (Home, applications, local
  volumes; inotify, idle priority). Scope bar (This Mac, Home, the current
  folder), Kind and Date filters, Name/Kind/Date Modified/Where columns,
  thousands of results, Command-R to reveal, Space for Quick Look. Without
  an index a background child reads the folders. See [search.md](search.md).
* **Get Info** (P2): multi-item Info window; editable name, label, comments
  (`user.finder.comment`), and owner/permission popups for admins.
* **Recents** (P2): last 30 opened documents and apps (`~/.recent-items`),
  also shown as **Apple menu > Recent Items** (System 7.5 Apple Menu Options).
* **Tabs** (P3), **Tags beyond 7 labels** (P3), **Smart folders** (P3).

## 4. Control Panels

### 4.1 Ordering (P1)
The native Control Panels submenu is sorted case-insensitively by name at
build time of the menu, merged with the guest-provided panel names when the
Mac is running, so the list reads like a System Folder's Control Panels.
Conditional panels (Desktop Patterns, Accessibility) keep their conditions.
A unit test asserts sorted order.

### 4.2 New panels toward a System 7.5 set
Each panel is a small native window in the existing panel style, saves
per user under `~/.config/desk/` (or the existing per-user files), applies
immediately where possible, and has **Defaults** and **Save**.

| Panel | System 7.5 analogue | Settings | Pri |
|---|---|---|---|
| **Appearance** | Color, WindowShade, Views (+ Mac OS 8 Appearance) | Highlight colour (the 7.5 list + Other via colour picker), window accent colour (Gray, Blue, Green, Lavender, Gold, ...), Platinum vs System 7 window style, menu/system font size (9/10/12), Finder icon font and size, scroll arrows together/apart, "Collapse window on title-bar double-click" (WindowShade), smooth fonts toggle where supported | P1 |
| **General Controls** | General Controls | Insertion point blink rate, menu blink count (0–3), show desktop when Finder is in background, warn when System/Applications folder is modified, documents default folder | P1 |
| **Date & Time** | Date & Time | Date/time (admins: sets the Linux clock), time zone, 12/24 h, menu bar clock on/off, show seconds/day | P1 |
| **Keyboard** | Keyboard | Key repeat rate and delay (evdev `EVIOCSREP`), keyboard layout (loads a keymap) | P1 |
| **Mouse** | Mouse | Tracking speed (pointer acceleration curve in the server), double-click speed (used by Finder and native clients via WELCOME) | P1 |
| **Labels** | Labels | Names and colours of the 7 Finder labels | P1 |
| **Views** | Views | Finder default font, icon arrangement (none / always snap to grid / straight grid), list view columns (size, kind, label, date, comments, version), calculate folder sizes, show disk info in header | P1 |
| **Sound** | Sound | Existing; add alert sound choice (a few built-in beeps) | P2 |
| **Energy Saver** | (PowerBook / 7.5.x) | Screen dim/blank after N minutes (desktop blanks the frame buffer; MacBox polling paused), system sleep where supported | P2 |
| **Memory** | Memory | Read-only view of RAM, swap and disk cache from `/proc/meminfo`, with a swap on/off and size setting for admins | P2 |
| **Numbers / Text** (as **Region**) | Numbers, Text, Date & Time formats | Decimal/thousands separators, sort order language, date format | P2 |
| **Sharing** | Sharing Setup, File Sharing Monitor | Computer name, file sharing (SMB/AFP) on/off, connected users list | P2 |
| **Apple Menu Options** | Apple Menu Options | Submenus on/off, number of recent documents/apps/servers | P2 |
| **Launcher** | Launcher | P3 (the Dock covers it) |
| **Extensions Manager** | Extensions Manager | P3 (Linux services panel) |
| **Map** | Map | P3 |

Already present and kept: Accessibility (Easy Access / CloseView), Desktop
Patterns, Displays (Monitors), Dock, MacBox, Mission Control, Network,
Remote Access, Snapshots, Sound, Startup Disk, Users (Users & Groups).

Appearance settings are read by the server (frames, menus, highlight) and by
Finder; they arrive in clients through a new `DESK_EV_APPEARANCE` event so
open windows repaint without restarting. Colours come from the existing
palette (nearest entry); 1-bit screens ignore colours.

## 5. Dock animation (P1)

1. **Time-based bounce.** Drive the launch bounce from elapsed time
   (`now - start`) instead of a 20-entry step table advanced once per tick,
   so a late frame skips ahead rather than stretching the animation. Keep a
   precomputed integer height curve (64 entries, ease-out up, gravity down).
2. **Draw only the tile.** Save the pixels under the bouncing icon once per
   frame band and redraw only the icon's old ∪ new rect. Stop repainting
   `launch->rects[0]` every frame: repaint the launch window only on its
   own state change.
3. **Slide in/out.** Autohide reveals and hides the Dock by sliding it over
   ~150 ms (6 frames) using the cached Dock image blitted at an offset,
   rather than re-laying it out per frame. Instant without effects.
4. **Magnification without relayout.** Cache the tile layout and the scaled
   images for the current hover tile and its two neighbours; moving across
   the Dock repaints only the tiles whose size changed.
5. **Minimize/restore.** Animate the window to its Dock thumbnail as a
   shrinking outline (6 frames, ease-in), the same outline machinery as
   window-open zooms. Optional "Scale" vs "None" in the Dock panel.
6. **Measure.** Add `deskstat` counters for Dock frames drawn, pixels
   written and frames dropped; record before/after numbers for QEMU Quadra
   in the PR.

## 6. Mission Control animation (P1)

1. **Time-based easing.** Replace `step/OV_STEPS` with progress
   `p = clamp((now - t0) / duration)`; duration from Speed (Fast 150 ms,
   Normal 250 ms, Slow 400 ms). Late frames skip ahead; the animation always
   finishes on time.
2. **Ease-in-out** (cubic smoothstep in 16.16 fixed point) instead of the
   quadratic ease-out, for both entering and leaving; Space expansion uses the
   same curve.
3. **Damage only what moved.** Each frame repaints the union of each
   preview's previous and current rect rather than the whole screen, and the
   background (desktop pattern, dimmed) is drawn once at entry and restored
   from the pattern per damaged rect.
4. **Pre-scaled intermediates.** With a preview cache, keep the thumbnail at
   its final size plus one half-way size and pick the nearest; draw transient
   sizes with nearest-neighbour sampling from the cached image rather than
   from the full window buffer.
5. **Adaptive fallback.** If two consecutive frames exceed 2× the frame
   period, switch this run to bounding boxes (as the Quadra profile does
   statically), so slow machines never stutter in window-image mode.
6. **Hover and selection** animate the highlight frame (2 frames) and Space
   thumbnails slide when one is added/removed.
7. Measure with `deskstat` (frames, dropped frames, ms per frame) in QEMU
   Quadra before/after.

## 7. Further gaps found (beyond the request)

Listed so you can pick; none are assumed approved.

* **Window management:** live window dragging on Quadra-class machines
  (opt-in, Appearance panel), zoom box toggling between user/standard
  state for native windows, Option-click close box closes all Finder
  windows, Command-drag a background window without raising it, Option-click
  another app hides the current one (System 7 "Hide Others"), window
  shade (title-bar double-click) for native windows.
* **Application menu** (System 7's top-right menu): Hide Finder, Hide Others,
  Show All, list of running apps, plus Command-Tab switching if it is
  not already covered by the native switcher.
* **Desktop:** volumes and Trash icons on the desktop with Put Away/Eject,
  desktop icon snap-to-grid, "Clean Up by Name".
* **Alerts:** a system beep with a menu-bar flash on 1-bit machines
  (System 7 visual alert), Notification-style transient notes.
* **Help:** Balloon Help–style tooltips for toolbar and Dock (Help menu
  toggle).
* **Find File** (System 7.5): a separate Find window with criteria
  (name, size, kind, date modified) — combines with 3.5 Search, which now
  has kind and date filters; size is still to do.
* **Burnable/ejectable media:** Eject for floppies and CD-ROMs from the
  Finder (Cmd-E), Special > Eject Disk.
* **Stationery pads** and **Locked** checkbox in Get Info (map to the
  immutable/read-only bit).
* **Keyboard navigation in dialogs and panels:** Tab between controls,
  Return/Escape default and cancel buttons, Command-period cancels.
* **Accessibility:** Sticky Keys and Mouse Keys (Easy Access), larger
  cursor.

## 8. Delivery plan

One PR against `main`: `desktop/finder-7.5`. Work is split in commits by area,
each with tests in `desktop/src/test_*.c` and screenshots via the existing
`desktop/obj/shots` harness:

1. Control Panels sort (+ test).
2. Mission Control time-based easing, damage limits, adaptive fallback.
3. Dock time-based bounce, tile-only repaint, slide, minimize outline.
4. File drag image, target feedback, badges, drop on apps, auto-scroll, snap-back.
5. Finder selection (marquee, type-to-select, Cmd-click), history, shortcuts remap, toolbar, status bar.
6. Finder undo, conflict dialog, progress window, Quick Look, list disclosure, header sort, per-folder views.
7. Appearance panel + `DESK_EV_APPEARANCE`; General Controls, Date & Time, Keyboard, Mouse, Labels, Views.
8. P2 items as time allows; docs (`desktop.md`, `control-panels.md`) updated in each commit.

Verification: `make -C desktop test`, the QEMU Quadra desktop boot with
screenshot comparisons, and `deskstat` before/after numbers in the PR body.
Real-hardware checks on the Quadra 610 / LC II are left to you.

## 9. Decisions (2026-12-21)

1. macOS shortcuts: Cmd-N new window, Cmd-Shift-N new folder, Space and
   Cmd-Y Quick Look, Put Away is Cmd-Delete inside Trash.
2. One PR.
3. The sidebar is optional and **off by default on 68k**.
4. **Window drag outline follows System 7.5**: a plain dotted frame of the
   window's outer bounds only, without the separate title-bar rectangle.
5. **Menu bar clutter:** the top-right application switcher shrinks to the
   front application's small icon (the System 7 Application menu); its
   name and the running list appear in the menu. The fullscreen/maximize
   button stays in the menu bar and gets a clearer, framed icon.
