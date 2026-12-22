# Native Open and Save dialogs for Mac applications

When a classic Mac application in a desktop window asks for an Open or Save
dialog, the desktop shows its own dialog over the Mac's window instead of
the Mac's. It looks like System 7's Standard File on purpose. The user picks
a file in the Mac's shared folder (`~/Mac`), and the application gets the
same reply it would have got from the Mac's dialog. The dialog also offers
the home folder and other mounted volumes; choosing a file there gives the
Mac that place, after one question
([volume-grants.md](volume-grants.md)).

This page covers what is built (step 1) and the plan for the rest: every
volume (step 2), dialogs that applications customise (step 3) and
installers (step 4).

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
application code (a filter or a hook). A call also falls back to the Mac's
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
  extends go through the custom calls, so they keep the Mac's dialog.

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

## Customised dialogs of applications that were tried

`CustomGetFile` and `CustomPutFile`, and plain calls with a file filter
or a dialog hook, keep the Mac's dialog, because the application's code
runs in it. For an application on a short list they go to the desktop's
dialog all the same, and that code is **not run**:

* The list is by creator. Built in: `8BIM`, Adobe Photoshop (3.0.4
  tried). More go in `/etc/macbox/native-custom-dialogs` (root's file,
  four characters at the start of each line). macbox finds the running
  application's creator from the file `CurApRefNum` has open.
* What is lost is whatever the application added to the dialog. In
  Photoshop's Open that is Find, Show All Files and the format line: the
  desktop lists every file, and Photoshop works out the format when it
  opens one. In Save As it is the **Format menu**: the file is saved in
  the format Photoshop proposes (Photoshop 3.0 for a new document).
  Save a Copy and the other formats need step 3.
* An application whose hook does more than that (a "Select Folder"
  button in an installer) must stay off the list.

## Step 3 (planned): customised dialogs, by proxy

The direction the owner set (2026-12-22): macbox reads the application's
resource fork and builds its custom dialogs from the `DLOG` and `DITL`
resources ahead of time, so the desktop can show the application's own
items (Photoshop's Format menu) in its dialog. The list of tried
applications above is the stopgap until then.

The custom calls name a `DLOG`/`DITL` in the application. The first items
are Standard File's own; the rest are the application's (a format menu, a
"Save a copy" box, an Options button). The desktop can draw those items
natively. Their behaviour lives in the application's hooks, which expect a
real Mac dialog. So:

* macbox creates the real dialog from the DLOG, hidden, and runs the
  application's hooks against it exactly as Standard File would
  (`sfHookFirstCall`, `sfHookNullEvent`, item hits, `sfHookRebuildList`).
* A click on a native item becomes an item hit for the hook. After each
  hook call, macbox reads back every item's value, text, visibility and
  enabled state, and the native dialog follows.
* File filters run on the Mac side over each folder's listing before the
  desktop shows it.
* User items the application draws itself (previews) are drawn off screen
  and sent as pixels, or the call falls back.
* Hooks that reach into Standard File's private state (its list handle, its
  item numbers) fall back. There is no telling in advance, so a per-
  application list (by creator) grows as applications are tested.

Default Folder and Super Boomerang extended Standard File the same way and
kept applications' hooks working. The controls vocabulary should be shared
with Remote Toolbox phase 2 (`docs/remote-toolbox.md`).

## Step 4 (planned): installers

Installers need more than steps 1 to 3:

* **They choose with custom calls.** VISE, StuffIt InstallerMaker and
  Apple's Installer 4.x choose a destination folder through `CustomGetFile`
  or `SFPGetFile`, with a "Select Folder" button made by a dialog hook.
  Apple's Installer chooses the disk with its own "Switch Disk" button,
  without Standard File at all. A native folder picker for them is a
  step 3 proxy with a folder-selection mode.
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
  question, the new folder's name, and anything that went wrong.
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
  the console Mac's window is in front.
