# Giving a Mac the home folder and other volumes

A Mac in a MacBox reaches its shared folder (`~/Mac`, its "Unix" volume)
and nothing else of the user's. This page covers how the user gives a
running Mac more: the folders of the home folder, a CD, another disk. The
grant takes effect at once, without restarting the Mac, costs nothing per
file on a 68030, and is enforced by the kernel outside the Mac.

What is built: the mechanism, the record, and granting from the desktop's
Open and Save dialogs ([native-file-dialogs.md](native-file-dialogs.md)).
What is not built yet is listed under "Limits and next steps".

## What the user sees

* The **Desktop** button of the desktop's Open and Save dialog (or the
  last line of its folder menu, or Command-D) lists the places a file can
  be in: **Unix** (the shared folder), **Home**, and each volume Linux has
  mounted under `/Volumes`, `/media` or `/mnt`.
* The user can look around in any of them. Choosing a file in a place the
  Mac does not have yet brings one question, drawn by the desktop:
  "Allow Photoshop to use "Home"?" with **Don't Allow** and **Allow**.
* After Allow the application gets its file, and the place is on the Mac's
  Unix volume as `Volumes:Home` (or `Volumes:NAME` for a disk), for the
  Mac's own dialogs and its Finder too.
* The grant is remembered. That Mac has the place again whenever it
  starts, and is not asked again.
* Applications with their own Open and Save dialogs (Photoshop), and the
  Mac's Finder, get the same question another way. Every place the Mac
  does not have is a folder in `Unix:Volumes` all the same. The first time
  anything on the Mac opens one, the desktop asks. After Allow the folder
  shows what is in the place, without a restart and without leaving the
  Mac's dialog.

## How it works

Landlock, the Mac's file sandbox, is fixed when macbox starts and can only
be narrowed after that ([sandbox.md](sandbox.md), 2.2). So a grant does not
change the sandbox. It changes what is mounted under a folder the sandbox
already allows:

```
~/Mac                      the shared folder: the Mac's Landlock rule
└─ Volumes                 in the Mac's mount namespace: an empty tmpfs, root's, 0755
   ├─ Home                 a folder in that tmpfs (root's)
   │  ├─ Documents         ← ~/Documents, mounted by the desktop
   │  └─ Pictures          ← ~/Pictures
   └─ Data                 ← /Volumes/SCSI/Data, read-only if it is
```

1. **macbox, at start** (`setup_volumes` in `sandbox_macbox.cpp`), while
   still root and in its own mount namespace: it makes `Volumes` in the
   shared folder (the user's, empty) and mounts a 64 KB tmpfs of root's on
   it. Outside the Mac's namespace `~/Mac/Volumes` stays an empty folder.
2. **The desktop, at a grant** (`grants.c`): a short-lived child of desk
   (root) clones the mount of the place (`open_tree`), without set-user-ID
   programs, device files or programs to run, read-only for a read-only
   volume. It then joins the Mac's mount namespace (`setns`) and attaches
   the clone under `Volumes` (`move_mount`).
3. **The kernel**: a Landlock rule covers the folder it was made for and
   everything below it, mounts included. The Mac's rule for its shared
   folder therefore covers the new mount as soon as it is there. ExtFS
   opens the files itself, as it does in `~/Mac`.
4. **Taking it back** is an unmount from outside (`grants_unmount`).
   Files the Mac has open stay open until it closes them.

The Mac cannot do any of this itself. It has no privileges, Landlock
refuses mounting, the system-call filter refuses `mount` and `umount`, and
the tmpfs is root's, so the Mac cannot make names in `Volumes` either.

`macbox/mountgrant-probe.c` checks the kernel side of this on its own: a
process inside a Landlock domain and a private mount namespace gets a
folder mounted from outside, read-write and read-only, loses it again, and
cannot mount or unmount anything itself. It passed on the m68k 6.18 kernel
in QEMU (11 checks).

### The home folder is never mounted whole

Granting "Home" mounts each visible folder of the home under
`Volumes/Home`, not the home itself:

* Dot files and dot folders (`~/.ssh`, `~/.profile`, `~/.desk-file-history`)
  are not there at all, also not for code that has broken out of the
  emulator.
* The top of `Volumes/Home` is root's tmpfs, so the Mac cannot make a
  `~/.profile` or any other new name at the top of the home.
* The shared folder itself (`~/Mac`) is left out: it is the volume already.
* Files lying loose at the top of the home are not there, and a folder
  whose name the Mac cannot show (over 31 bytes, with `:`) is skipped.
* A folder made in the home later is added the next time a file is chosen
  in Home, or when the Mac next starts.

A link in a granted folder that points out of it leads nowhere for the
Mac: the target is not under any allowed folder.

### A place the Mac does not have yet

When a Mac connects, and again each time it asks for a dialog (a disk may
have come since), the desktop makes a folder in the Mac's `Volumes` for
each place it has not been given: root's, mode 0700 (`grants_offer`). The
Mac sees a folder there and cannot list it.

ExtFS notices. When the Mac asks for an item by index in a folder
directly in `Volumes` and Linux says `EACCES`, macbox asks the desktop
(`DESK_FILE_ASK` with kind `DESK_FILE_PLACE`, `SfPlaceAsk` in
`sf_macbox.cpp`) and waits for the answer inside that File Manager call.
The desktop shows the question over the Mac's window, mounts the place if
the user allows it, and answers. ExtFS then opens the folder again.

* The Mac stands still while the question is up (at most two minutes,
  then the answer is no). It is inside a File Manager call, where nothing
  else of the Mac's can run. The question is the desktop's own window, so
  the user can answer it.
* Counting a folder's items, which the Finder does for every folder it
  shows, does not ask. Only listing does.
* **Don't Allow** holds until the Mac next starts, so that a refusal is
  not asked again by every program that looks. The desktop's own dialog
  can still grant the place.
* A request while the Mac's window is not in front, or while another
  dialog is over it, is refused without a question and may be made again.
* The request names only the folder. The desktop looks the name up in
  its own list of places, so a Mac cannot ask for anything that list does
  not hold, and the text of the question is the desktop's.

### The record

`/var/lib/macbox-settings/UID-grants` (root's, 0600), one line per grant:

```
KEY <tab> PLACE
```

| KEY | the Mac |
|---|---|
| `main` | the console Mac |
| `p-PROFILE` | an application in its own Mac (`macbox-app`): every launch of that profile |
| `i-ID` | a private MacBox |
| NAME | a `macbox-run` instance |

PLACE is `home` or the volume's mount point. The key comes from the
kernel's cgroup for the socket's peer, never from anything the Mac says.
When a verified Mac's window connects, the desktop mounts the places its
key has (`mount_granted_places` in `server.c`).

### Who is asked, and for what

* The question is the desktop's own window. The Mac gets no input while it
  is up and cannot answer it.
* A grant is for a Mac, because the sandbox is around a macbox process.
  An application in its own Mac is asked by its profile's name. The
  console Mac runs every application in one process, so its question
  names "Mac OS" and the grant covers all of them.
* Browsing a place in the dialog needs no grant: the desktop lists
  folders as the user, as it does in the shared folder. Only the answer
  to the application does.

## Limits and next steps

* **No control panel yet.** There is no window that lists the grants and
  takes one back. Until there is: delete the line from the record; the
  Mac loses the place when it next starts (`grants_unmount` is there for
  the panel, and unmounts at once).
* **Folders, not volumes.** ExtFS shows one volume, so a granted place is
  a folder on the Unix volume. Separate volume icons on the Mac's desktop
  need more than one ExtFS volume.
* **Customised dialogs keep the Mac's look**, but for the applications
  on the tried list (Photoshop; see native-file-dialogs.md). In the
  Mac's dialog a place is reached through `Unix:Volumes`, and the
  question comes when it is opened.
* **A move into or out of a place is a copy.** A place is another Linux
  mount inside the one Mac volume. When the Mac moves a file across it
  (Photoshop saves to `Temporary Items` and moves the result), ExtFS
  copies the file and removes the original. A folder is not moved across
  (the Mac gets an error), and a large file takes as long as a copy.
* **Any program on the Mac can bring the question**, not only a dialog
  the user opened: the Finder when a folder window of `Volumes` is opened
  in list view with a place expanded, or a search. The question names
  the Mac, not the program.
* **Only what Linux has mounted.** A disk that belongs to a Mac as its own
  HFS disk is not shared this way. HFS volumes that Linux mounts
  (`/Volumes/SCSI/...`) are read-only and show data forks only.
* **A new volume while a dialog is open** is listed the next time a dialog
  opens. At most 8 places are offered.
* **A Mac started outside its sandbox** (`sandbox off`, or without the
  namespace layer) has no tmpfs on `Volumes` and is granted nothing: the
  desktop checks for root's tmpfs in the Mac's namespace before it mounts.
* **Speed is not measured.** There is no code on the path of a file
  operation, only one more mount for the kernel to cross, so none is
  expected; a real 68030 has not been timed.

## Tests

* `make -C desktop test`: `test_grants` (keys, the record, a record others
  could write) and `test_filedialog` (what Home shows, the question, the
  question by itself when the Mac looks into a place, Don't
  Allow, a place that cannot be mounted, the Mac's path in the answer and
  the history, Save at the top of Home and on a read-only disk, malformed
  places).
* `mountgrant-probe` on the target, as root: the kernel behaviour.
* `tools/desktop/file-dialog-test.py` in QEMU: SF Probe opens
  `~/Documents/Paper.txt` through the dialog after Allow, reads it, saves a
  file beside it; the test checks the Mac's `Volumes` folder from inside
  its namespace (the home's folders, no dot folder, no loose file), that
  nothing was mounted before Allow, that `~/Mac/Volumes` is empty outside,
  root's record, and that the Mac has the place again after it restarts.
  For a place the Mac does not have, it checks the closed folder, then
  has SF Probe list a disk mounted after the Mac started
  (`PBGetCatInfo` by index in `Volumes:Stick`): the question comes, and
  after Allow that same call returns the first file. It passed (33
  checks) on the q800 with System 7.5.3.
* By hand in QEMU: Photoshop 3.0.4 in an app Mac, in its own Open dialog,
  Desktop, Unix, Volumes, Home: the question, Allow, then
  `~/Pictures/Hills.jpg` opened.
