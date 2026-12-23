# Native Open and Save dialogs for Mac applications

When a classic Mac application in a desktop window asks for an Open or Save
dialog, the desktop shows its own dialog over the Mac's window instead of
the Mac's. It looks like System 7's Standard File on purpose. The user picks
a file in the Mac's shared folder (`~/Mac`), and the application gets the
same reply it would have got from the Mac's dialog. The dialog also offers
the home folder and other mounted volumes; choosing a file there gives the
Mac that place, after one question
([volume-grants.md](volume-grants.md)).

This page covers what is built (plain calls, and customised dialogs of
listed applications by proxy) and the plan for the rest: every volume
(step 2) and installers (step 4).

## Step 1 (built): plain Standard File calls

68k Macs run System 6 to 8.1. Navigation Services needs Mac OS 8.5 and a
PowerPC, so on these machines nearly every application opens and saves
through one trap, `_Pack3` (`$A9EA`), the Standard File Package. macbox
patches that trap and sends four of its calls to the desktop:

| selector | call | when |
|---|---|---|
| 6 | `StandardGetFile` | no file filter, at most 4 types (or all) |
| 5 | `StandardPutFile` | always |
| 2 | `SFGetFile` | no file filter, no dialog hook, at most 4 types |
| 1 | `SFPutFile` | no dialog hook |

All other calls run the Mac's own Standard File: `CustomGetFile`,
`CustomPutFile`, `SFPGetFile` and `SFPPutFile`, and any call that passes
application code (a filter or a hook), except for the applications
listed under "Customised dialogs, by proxy". A call also falls back to the Mac's
dialog whenever the desktop refuses: the Mac window is not in front, it is
full screen, there is no shared folder, another dialog is open, or the
desktop has gone away. The console Mac is hidden after boot until it is
opened from the desktop (`showmac` on the kernel command line shows it), so
until then its applications get their own dialogs.

### How a call goes

```
application ──_Pack3──▶ trampoline (system heap)
                        EMUL_OP_SF_BEGIN ──▶ sf_macbox.cpp: plain call? ──DESK_FILE_ASK──▶ desk
                        loop: WaitNextEvent(no events, 6 ticks)                             │ checks the peer,
                              EMUL_OP_SF_POLL ◀── input thread ◀──DESK_FILE_ANSWER─────────┘ finds the share,
                        reply filled in, arguments popped, return                             shows filedialog.c
```

* **macbox** (`macbox/basilisk/sf_macbox.cpp`) installs the trampoline at
  the first idle point after the Finder is up. It writes the Toolbox trap
  table entry itself (`$0E00 + 4 × $1EA`) after checking that it still
  holds `GetToolTrapAddress`'s value, as `audio_macbox.cpp` does. A
  `SetToolTrapAddress` made from an idle point counts as the current
  application's own patch, and the Process Manager swaps it out on the next
  context switch. Every 5 seconds macbox checks that the patch is still in
  place and logs if something replaced it. The first EMUL_OP reads the call from the stack and sends
  `DESK_FILE_ASK`: the kind, up to four types, the prompt and the default
  name, the application's name (for the title), and the start folder.
  The start folder is Standard File's own (`SFSaveDisk`, `CurDirStore`)
  when it is in the shared folder and is not just the folder the
  application was started from (see "Where a dialog starts").
* While the dialog is up, the trampoline calls `WaitNextEvent` with an
  empty event mask, so other applications keep running as they do under
  the Mac's own modal dialog. Nothing is popped from the stack until the
  answer is in, so any refusal can still jump to the original `_Pack3`.
* **The desktop** (`desktop/src/filedialog.c`) shows a server window over
  the Mac's window, laid out as System 7's own dialog is (see "How the
  dialog looks"). The Mac window gets no mouse or key input meanwhile: a
  click on it brings the dialog to the front.
* **The answer** is a path relative to the shared folder. ExtFS finds the
  Mac's file for it through its own item table (`ExtFSFileForHostPath` in
  `extfs.cpp`), so the reply carries the same folder ID and name that the
  Mac's own catalog calls give. macbox fills in the reply:
  * `StandardFileReply` gets `sfGood`, `sfReplacing`, `sfType`, the
    `FSSpec` and `sfFlags`.
  * `SFReply` gets `good`, `fType`, a working directory (`_OpenWD`,
    procID `'ERIK'` as Standard File uses) and `fName`.

  It then sets `SFSaveDisk` and `CurDirStore`, so the next dialog starts in
  the same folder. Cancel gives `sfGood` false.

### Where a dialog starts, and its history

The desktop remembers each application's last choice: the folder, and the
file opened or saved there. A dialog starts in the first of these that can
be opened:

1. The folder the Mac names, Standard File's own (`SFSaveDisk`,
   `CurDirStore`). That is where the last dialog of this session ended,
   the Mac's own dialogs included, or a folder the application set itself
   (many set a document's folder before Save As). macbox names none when
   it is the folder the application's own file is in (`_GetFCBInfo` on
   `CurApRefNum`): a newly started application has that one, and the user
   did not choose it.
2. The folder of this application's last choice, from the history.
3. The top of the shared folder, `~/Mac`: the part of the user's home
   folder that the Mac can reach.

When an Open dialog starts in the folder of the last choice, that file is
selected, so Return opens it again. Save keeps the name the application
gives.

The history is `~/.desk-file-history` (0600), a text file with one line for
each Mac and application, the newest first:

```
SHARED FOLDER <tab> APPLICATION <tab> FOLDER <tab> NAME
```

FOLDER is relative to the shared folder (empty for the top). The key is
the shared folder and the application's name as `CurApName` gives it, so
two Macs with different shared folders keep separate histories. The file
holds at most 16 lines and 4096 bytes; the oldest lines go first. A choice
whose folder or name has a tab or another control character is not
recorded. The file is written when a dialog answers with a file, and only
if the choice differs from the last one. Deleting it forgets everything;
the desktop reads it once per session.

### What the dialog shows

* Folders, and plain files whose Mac type matches the request. The type
  comes from `.finf/NAME`, else from ExtFS's extension table. That table
  now lives in `macbox/extfs_types.h` and both sides use it, so the dialog
  filters exactly as the Mac would.
* No dotfiles (ExtFS hides them too), symbolic links, devices or pipes.
* Some names are shown dimmed and cannot be chosen: names over 31 bytes
  (ExtFS cuts them, so the Mac could not find the file by name) and names
  with `:`. A folder with a long name can still be entered, because the
  Mac finds folders by ID.
* Save dims every file, as System 7 does, and accepts names of 1 to 31
  characters without `:` or `/`.

### Trust

The Mac's code runs in macbox's address space, so the request is treated as
untrusted (`docs/sandbox.md`):

* Only a real macbox may ask: the socket peer's executable must be
  `/usr/bin/macbox` and it must have connected as root (`mac_peer`). The
  window must be that client's, raw and in front.
* The folder the dialog may show is never taken from the request. The
  desktop reads it from `/run/macbox/UID/INSTANCE/toolbox.share`, which
  root wrote before any Mac code ran, and finds INSTANCE from the peer's
  cgroup (`0::/macbox-INSTANCE`). The record must be root's regular file
  and not writable by others. A macbox started outside `macbox-start`'s
  sandbox has no such cgroup and no record, so it keeps the Mac's dialogs.
* Folders are read by a short-lived child that first becomes the session's
  user (groups, gid, uid). It opens the shared folder and then each name
  below it with `O_NOFOLLOW`. Root never follows a user's path.
* The start folder in the request must be a clean relative path (no `..`,
  no empty names, at most 32 levels). A bad one, or one that cannot be
  opened, starts at the shared folder.
* At most one dialog per Mac and four in all. Each Mac waits for its own.
* The history is the user's file, so nothing in it is believed either. A
  child with the user's credentials reads and writes it in the home
  folder (`user_file`), without following a link. Its folder must be a
  clean relative path and is opened below the shared folder like any
  other; its name only selects a row the dialog lists anyway. The Mac
  never sees the history: it only decides what the desktop draws. The
  application's name in the key comes from the Mac, so one application
  can start where another in the same Mac left off by taking its name,
  which shows it nothing the dialog would not show it anyway.

### Turning it off

* `MACBOX_NATIVE_FILES=off` in macbox's environment turns it off for that
  Mac.
* `/etc/macbox/mac-file-dialogs` keeps the Mac's dialogs for the
  applications it lists. It is root's file, with one application name per
  line, as `CurApName` gives it. The Linux Toolbox agent is always on the
  list, because `macfile` asks for the Mac's dialog.

Each call that keeps the Mac's dialog says why in `/var/log/macbox.log`
(`native file dialogs: … the Mac's own dialog: REASON`). When the desktop
refuses, its own reason is in `/run/desk/desk.log` (`native file dialog for
… refused: REASON`).

### Limits of step 1

* The shared folder, and the places the user grants
  ([volume-grants.md](volume-grants.md)). Through the native dialog, a Mac
  application cannot open or save a file on the Mac's own HFS disks. Until
  step 4 lists those disks, an application that must work there belongs on
  the `mac-file-dialogs` list.
* No New Folder button, no Desktop button, no Eject.
* Names are shown as bytes: ExtFS does not convert names between UTF-8 and
  Mac Roman yet (`docs/filesystem.md`, item 5). Both sides will need the
  same change when it does.
* The QuickTime "Show Preview" and every other dialog that an application
  extends go through the custom calls, so they keep the Mac's dialog
  unless the application is listed (see "Customised dialogs, by proxy").

## Step 2 (planned): every volume, through AppleShare

The home folder and volumes Linux has mounted no longer wait for this:
they are mounted into the Mac on a grant
([volume-grants.md](volume-grants.md)). AppleShare remains the plan for
showing them as volumes of their own on the Mac's desktop.

The shared folder is all the Mac can reach today, because its sandbox
cannot be widened while it runs (Landlock only narrows). AppleTalk support
(`docs/printing-spec.md` §3.5, the `macbox/appletalk-print` branch) gives
each Mac a private EtherTalk link to Linux with `atalkd`. Adding netatalk
2.x's `afpd` on that link, running as the session's user, would let the
Mac mount the user's home, `/Volumes` and other shares as AppleShare
volumes. `afpd` would check Linux permissions outside the Mac's sandbox.

* The Linux Toolbox agent mounts them at startup (`PBVolumeMount` with an
  AFP mount record). It logs in with a token macbox hands over, or `afpd`
  trusts the session's own link address. No guest access.
* The native dialog then offers those roots too. macbox finds the Mac's
  file on an AFP volume by full path (`FSMakeFSSpec`), with netatalk's own
  long-name mangling looked up in `afpd`, not copied.
* Speed: every read goes through AppleShare, DDP, the emulated Ethernet
  and `afpd` on the same 25 MHz 68030. Keep ExtFS for `~/Mac` and measure
  AFP on the IIcx and LC II before moving anything else to it.

## Customised dialogs, by proxy

`CustomGetFile` and `CustomPutFile` name a `DLOG` of the application's
own. Its first items are Standard File's (wherever the application put
them); the rest are the application's: a format menu, checkboxes. The
application's dialog hook gives them their meaning, and often their
contents too: Photoshop's Format menu is empty in the resource fork, and
the hook fills it from the plug-ins when the dialog opens. So the
resources alone are not enough, and macbox does both:

1. **At the call**, macbox reads the `DLOG`, its `DITL` and the `CNTL`s
   through the Resource Manager (`build_layout` in `sf_proxy.cpp`): the
   size of the box, where each of Standard File's items is, and what the
   application's items are. It sends this to the desktop
   (`DESK_FILE_LAYOUT`) before the request. Nothing of the application's
   has run yet, so if the desktop refuses, the Mac's own dialog starts
   clean.
2. **When the desktop's dialog is open** (`DESK_FILE_HIT`, item 0),
   macbox makes the real dialog from the same `DLOG`, hidden, gives it
   Standard File's refCon (`'stdf'`), and calls the hook as Standard File
   does: the first call, then a null event. It then reads the state of
   the application's items from the live dialog (values, titles, dimmed
   or hidden, a pop-up's menu items and which are disabled) and sends
   the layout again.
3. **When the user uses one of those items**, the desktop says which
   (`DESK_FILE_HIT`). For a pop-up, macbox sets the control's value.
   The name typed so far goes into the dialog's text item. Then the hook
   gets the item hit, and the state is read and sent again. A checkbox
   changes on the screen when the hook has changed it.
4. **While the dialog is open**, the hook gets a null event about five
   times a second, and the layout is sent again if something changed.
   In an Open dialog the desktop also reports which file is selected
   (`DESK_FILE_HIT`, item 7), and macbox keeps it in the reply record
   with `sfGood` false, as Standard File does. Photoshop needs both: it
   shows its Format menu some null events after "Show All Files" is
   clicked, and sets it by the selected file.
5. **Save or Open** fills in the reply and calls the hook with item 1.
   If the hook answers anything else, the desktop's dialog opens again.
   In an Open dialog the hook gets one more null event before item 1,
   since a double click selects and opens at once. Then comes the last
   call, and the hidden dialog is disposed of. Cancel is item 2 and the
   last call.

The desktop draws the dialog at the application's size, with Standard
File's items at the application's rectangles (`fdlg_layout` in
`filedialog.c`). Eject, Desktop and New Folder are there only if the
application kept those buttons. The application's items are drawn with
the shared controls: checkboxes, radio buttons, pop-up menus with their
title, static text, and a picture one or two pixels high as a line.

What goes this way, and what does not:

* Only applications on a list by creator, because the hook's code is
  trusted to behave without a visible dialog. Built in: `8BIM`, Adobe
  Photoshop (3.0.4 tried). More go in `/etc/macbox/native-custom-dialogs`
  (root's file, four characters at the start of each line).
* A dialog keeps the Mac's own Standard File if it has an enabled item
  the application draws itself (Photoshop's Open with thumbnails), a
  text field of its own, a button without a title (the hook names it: a
  "Select folder" button, as in Photoshop's plug-ins folder dialog), or a
  control of another kind.
* The application's extra push buttons with a title are left out
  (Photoshop's Find and Find Again). Their hook opens another dialog of
  the Mac's, which would come up under the desktop's.
* Not run: the modal-dialog filter, the activate procedure and the file
  filter. In an Open dialog every file is listed, so "Show All Files"
  does not change the list. (Photoshop's Format menu does follow it.)
* A selected file in a place that this Mac has not been given is not
  reported before the user allows the place, since the Mac cannot see it.
  A format chosen by hand for such a file may be set back by the hook
  when it opens.
* The box keeps the size of the `DLOG`. A hook that hides a row of items
  (Photoshop without image previews) leaves that part empty; the Mac's
  dialog would be made shorter.
* Text is converted from MacRoman to ASCII for the desktop; other
  characters show as a question mark. (The conversion is the host's: see
  the next section.)
* Plain calls with a hook or a file filter (`SFPutFile` with a hook) from
  a listed application still go to the desktop without the hook being
  run.
* If the desktop goes away after the hook has run, the call ends as
  cancelled; the Mac's dialog is not started then, since the hook would
  be set up a second time.

The owner's direction (2026-12-22) was to build the dialogs from the
application's resource fork. That is step 1. The live dialog of steps 2
to 5 is there because the resources do not hold what the hook adds.

## A file picker on another system (Swift)

The customised dialogs are split so that a picker that is not the Linux
desktop's can show them, for example one written in Swift in front of an
emulated Mac:

| Part | File | Depends on |
| --- | --- | --- |
| The layout as data, its checks, and functions to read it | `macbox/sf_layout.h` | the C library only |
| Reading the resources, the hidden dialog, the hook | `macbox/basilisk/sf_proxy.cpp`, `.h` | Mac memory and traps (`cpu_emulation.h`) |
| Which calls go to the picker, the reply, the answer's path | `sf_macbox.cpp` | macbox and the desktop's messages |
| The picker | `desktop/src/filedialog.c` | the desktop |

Another host builds the first two unchanged and writes the last two:

* It gives `SfProxyInit` three functions: send a layout to the picker,
  convert MacRoman text (to UTF-8, say) and write a log line.
* It calls the proxy on the Mac's thread only, from its own `_Pack3`
  EMUL_OPs. What the user does in the picker waits in a queue until then.
* The picker calls `sfl_clean` on every layout before it reads it, since
  a layout comes from the Mac. `sfl_ok` is for a picker that uses
  Standard File's arrangement. One that shows a system panel needs only
  the application's items (an accessory view), and can place them itself.
* The picker reports that it is open (item 0), then each item used, by
  number, with the menu item chosen and the name typed so far.
* While the picker is open the host calls `SfProxyIdle` a few times a
  second. For an Open dialog it first puts the selected file into the
  reply record.

`tools/sfprobe/layout.swift` turns a layout into Swift values and tests
that, with damaged layouts as well: `make -C desktop test-swift` (macOS).

These files are GPL version 2 or later. A front end under another licence
does not include them. It runs the Mac in a program of its own and gets
the layout in messages of its own format.

## Not built yet for customised dialogs

* File filters, run in the Mac over each folder's listing before the
  desktop shows it.
* Items the application draws itself (previews), drawn off screen and
  sent as pixels.
* Extra buttons whose hook opens another dialog.
* `SFPGetFile` and `SFPPutFile` (System 6 dialogs with a `DITL` of the
  old layout).
* Hooks that reach into Standard File's private state (its list handle)
  cannot work this way. An application found to do so stays off the
  list.

## Step 4 (planned): installers

Installers need more than steps 1 to 3:

* **They choose with custom calls.** VISE, StuffIt InstallerMaker and
  Apple's Installer 4.x choose a destination folder through `CustomGetFile`
  or `SFPGetFile`, with a "Select Folder" button made by a dialog hook.
  Apple's Installer chooses the disk with its own "Switch Disk" button,
  without Standard File at all. A native folder picker for them is a
  proxy with a folder-selection mode.
* **They install onto the Mac's own disk.** Their destination is the System
  Folder on the Mac's HFS volume, not the shared folder. So the native
  dialog must also list the Mac's own volumes. Linux must not read a
  volume the Mac has mounted, so that listing comes from macbox through the
  Mac's File Manager (`PBGetCatInfo` by index). The desktop shows it as
  untrusted names, and the answer is a volume and folder ID, not a Linux
  path.
* The disk-choice and "Switch Disk" parts of Apple's Installer would need
  their own patch (it is not Standard File) and are out of scope until a
  test shows they matter.

## How the dialog looks

The dialog is meant to pass for System 7's. Its size and the rectangles of
its items are those of Standard File's `DLOG`/`DITL` -6042 (Open, 344 by
166) and -6043 (Save, 344 by 188), as Inside Macintosh: Files lists them:

* A modal dialog box: the double border, no title bar, no close box, and
  it does not move. It sits over the Mac's window where the Mac would
  centre it. The window manager treats a `WK_FILE` window this way.
* The folder menu is centred over the list and as wide as its name. It
  runs from this folder up to the volume and ends with **Desktop**.
* The list has 16-pixel rows with small icons, a scroll bar that stays
  when everything fits, and a black bar for the selection.
* On the right are the volume's name, **Eject** (always dimmed: nothing
  here can be ejected), **Desktop**, **New** with a folder (Save only),
  the grey line, **Cancel** and the default button.
* The shared folder is called **Unix**, the name of its volume on the
  Mac's desktop. The Desktop level lists Unix and the other places
  ([volume-grants.md](volume-grants.md)).
* Questions are alert boxes over the dialog: "Replace existing "NAME"?"
  with **Cancel** as the default button, as on the Mac, the Allow
  question (**Don't Allow** is its default button, and no key allows:
  [volume-grants.md](volume-grants.md), "The question"), the new
  folder's name, and anything that went wrong.
* Keys: Return, Esc and Command-period as before, Tab between the list
  and the name, Command-D for the Desktop, Command-Up for the folder
  above, Command-N for a new folder.

New Folder makes the folder in a child process that has become the user,
below the folder shown, without following a link.

What differs from the Mac's dialog: the icons are drawn by the desktop
(no application or document icons from the desktop database), aliases and
stationery are not shown as such, and Eject never does anything. Text is
in the desktop's system font, which is the ROM's Chicago on a Mac.

## Tests

* `make -C desktop test` runs `test_filedialog` on the host (macOS or
  Linux). It checks what the dialogs list and dim, the `.finf` and
  extension types, refused links and pipes, the start folder (including a
  link and `../..`), type-select and double clicks, Save with Replace, a
  folder of the same name, New Folder, the Desktop level, bad default names, the close event, malformed
  requests and a listing child that cannot become the user. For the
  history it checks the start folder and the selected file, that the
  Mac's own start folder comes first, separate histories per application
  and per Mac, what is written and when, the 16-line limit, and history
  files that name a missing folder, a link, a path out of the shared
  folder or nothing sensible. It writes `filedialog-open`, `-save`,
  `-replace`, `-newfolder`, `-desktop`, `-allow` and `-history` screenshots
  to the shots folder.
* `tools/desktop/file-dialog-test.py` is the end-to-end test in QEMU. It
  needs `scripts/build.sh` and `tools/sfprobe/build.sh` first. SF Probe
  (`tools/sfprobe`) runs from Startup Items and makes six calls:
  `StandardGetFile`, `StandardPutFile`, `SFGetFile` (cancelled),
  `SFPutFile`, `StandardGetFile` with `'TEXT'`, and `CustomGetFile` (the
  Mac's own dialog). The test answers from the keyboard and checks each
  reply and the files the application wrote. The fifth call is answered
  with Return alone, which opens the file saved by the fourth because the
  history selects it, and the test reads `~/.desk-file-history` at the
  end. It boots with `showmac`, so
  the console Mac's window is in front. Last, with `SFPR` put on the
  list of proxied applications, the probe calls `CustomPutFile` with a
  `DLOG` of its own (a pop-up menu, a checkbox, a label and a button) and
  a dialog hook that adds a menu item, disables another and toggles the
  checkbox. The test uses the checkbox and the menu in the desktop's
  dialog and checks what the hook saw: one first and one last call,
  Standard File's refCon, both item hits, the menu item it added as the
  control's value, and the name. A `CustomGetFile` follows, whose hook
  shows a menu late and sets it by the selected file; the test checks
  that the hook saw the file before Open.
