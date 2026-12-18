# App Macs: one application per Mac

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
  with a menu bar), two samples in a row with both lists NIL end macbox as
  a Mac Shut Down: exit status 80 (`MACBOX_EXIT_SHUTDOWN`), which
  macbox-app reports as "SimpleText quit".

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
- Each launch is its own sandbox instance (`app<UID>-APP-N`), up to 8
  launches of the same application at once. A number is claimed with an
  atomic `mkdir` in root's `/run/macbox`; one launch at a time takes the
  snapshot of a variant (a noclobber lock file); pids are checked against
  `MACBOX_RUN` in the process environment before root signals them.
- First launch: cold boot with `--snapshot-save --snapshot-when app:2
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
  `MACBOX_DESKTOP_CLOSE=shutdown`, so the Mac gets a window titled with
  the application's name whose close box shuts it down. macbox refuses
  snapshots in a desktop window, so these launches cold-boot on their delta
  every time (not tested in QEMU for this change).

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
- Desktop windows: no snapshot, so every launch cold-boots (about 8 s in
  QEMU). Snapshots in desktop windows are needed first.
- A crash of an app Mac goes through macbox's usual crash handling and ends
  only that launch (macbox-app reports its exit status). This was not
  tested in QEMU for this change.
- The application must be in the System Folder of the base disk, with a
  name of at most 15 characters.
- One application per profile. Opening documents from the Finder Mac in
  the right app Mac ("open document" routing) is not built.
