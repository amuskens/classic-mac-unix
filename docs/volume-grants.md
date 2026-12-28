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
  Allow takes a click on its button. No key allows: Return, Enter and
  Escape are Don't Allow, and the question takes no answer in its first
  second ("The question" below).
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

When a Mac connects, and again when it asks for an Open or Save dialog
(a disk may have come since; not more often than once in 10 seconds), the
desktop makes a folder in the Mac's `Volumes` for each place it has not been
given: root's, mode 0700 (`grants_offer`). The Mac sees a folder there
and cannot list it.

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
  can still grant the place. The desktop keeps the refusal itself, for
  that Mac's connection (`PlaceAsks` in `grants.c`, `plat_file_deny`):
  macbox has a list of what it asked about too, but in memory that Mac
  code can write, so that list only saves requests. A later request for
  a refused place is answered no at once, without a question. A question
  that went away unanswered (macbox gives up after two minutes) is not a
  refusal.
* A request while the Mac's window is not in front, or while another
  dialog is over it, is refused without a question and may be made again.
* At most 4 requests a minute from one Mac are looked at
  (`PLACE_ASK_N`, `PLACE_ASK_MS`); the rest are refused without a
  question and may be made again later. Requests refused for the two
  reasons above do not count.
* A Mac can make requests that are refused as fast as its socket takes
  them, and the desktop's log is a file in memory (`/run/desk/desk.log`).
  So the log gets a line for the 1st, 2nd, 4th, 8th... of them from one
  Mac, with the count, and not one for each (`place_log_due`): for a
  place the user refused, for requests over the rate, and for any
  request for a dialog that is refused.
* The request names only the folder. The desktop looks the name up in
  its own list of places, so a Mac cannot ask for anything that list does
  not hold, and the text of the question is the desktop's.
* Nothing is mounted for a request that is refused, and nothing for the
  question but the place itself after Allow. Places that are new are
  offered when an Open or Save dialog was opened for the Mac, at most
  once in 10 seconds for each Mac (`PLACE_OFFER_MS`): offering takes a
  child process of root's for each place, and the desktop waits for it.

### The question

Any program on a Mac can bring the question, at a moment of its choosing,
while the user is typing or clicking in that Mac: by listing a place, or
by asking for an Open dialog that starts in one. A key or a click meant
for the Mac must not answer it (`fdlg_event` in `filedialog.c`):

* **No key allows.** Don't Allow is the default button: Return and Enter
  press it, Escape and Command-period refuse too. Space, Tab and every
  other key do nothing, on whichever button a click left the focus.
* **Allow is a click**: the mouse button pressed and let go on Allow,
  both while the question is up.
* **Nothing counts until the question has been on the screen for a
  second** (`FDLG_ARM_MS`), neither a key nor a click. The second ends at
  the time of the event. Where the input device stamps its events with
  the kernel's clock (`EVIOCSCLOCKID`, the usual case), that is the time
  the key went down, so a key pressed before the question came does not
  count however late the desktop reads it. A press in that second is
  dropped, so letting go after it does nothing.
* The second starts when the question can be seen, not when the Mac
  asked: when its window has zoomed open (about 0.2 s after the request,
  with the desktop's effects on).
* **The second starts again whenever the question comes back to the
  screen.** A click in the Mac's window, beside the question, puts that
  window in front, and the question, which is smaller, is then hidden
  behind it. A key or a click that goes to the Mac's window while the
  question is up is not passed on to the Mac and does not answer: it
  brings the question to the front. Without a new second, the click
  after that would land on a question the user has not looked at, where
  the Mac had drawn something to click on. The same holds after the
  overview of all windows, after a private panel (the login panel, Force
  Quit) and after the screen was dark, where the first click only wakes
  it. A press on Allow that was held meanwhile is forgotten.
  The window manager says since when a window has been in front with its
  picture on the screen (`wm_shown_since` in `wm.c`); it looks before
  each input event and each tick.

This holds for the question in the desktop's own Open and Save dialog as
well. There Don't Allow goes back to the dialog, and is not kept: the
user went to that place and may choose again.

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
* The name in the question is not the Mac's to choose (`grants_who`).
  It comes from the record key, which is the kernel's word:

  | KEY | the question says |
  |---|---|
  | `p-PROFILE` | Allow PROFILE to use ... |
  | `main` | Allow Mac OS to use ... |
  | NAME (`macbox-run`) | Allow the Mac "NAME" to use ... |
  | `i-ID` | Allow the Mac "TITLE" to use ... |

  A private MacBox's key says nothing to the user, so it alone is named
  by its window title, which is the installed application's file name:
  marked as a Mac's name, at most 20 printable ASCII characters, without
  quotation marks. The desktop takes a client's name from its first
  `DESK_HELLO` only, before its first window, and drops control
  characters from it.
* Nothing in the question runs off the edge of the box, where the user
  could not tell what is missing (`fdlg_question`). The question is on
  one line if it fits in the 260 pixels there are. Otherwise the place
  has the second line: `Allow the Mac "Finder" to use` /
  `"Backup Disk 2026"?`. A name of the Mac's too long even for that
  first line is left out ("Allow this Mac to use"). A place's name too
  long for the second line (31 wide letters) ends in three dots, before
  the closing mark and the question mark.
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
  on the proxy list (Photoshop; see native-file-dialogs.md). In the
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
  the Mac, not the program. It cannot be answered yes from the keyboard,
  for that reason; a user without a mouse cannot allow a place.
* **The first second shows nothing.** Allow is not dimmed while the
  question does not yet take an answer; a click in that time does
  nothing and must be made again. That is also so each time the question
  comes back to the screen.
* **The Mac's window can still be put in front of the question**, by a
  click in it; the next click or key in the Mac brings the question
  back. A dialog is not kept above its owner's window by the window
  manager.
* **A user who keeps clicking on one spot for more than a second**
  allows a place if the Mac drew its target where Allow comes to be:
  the clicks of the first second do nothing, the question is in view for
  that second, and the next click is on Allow. The question asks no more
  than a click on Allow after a second in view.
* **A private MacBox is still named by its application's file name**,
  which whoever made the application chose. It is marked as a Mac's name
  and cannot be changed while the Mac runs, but a program called
  "Finder" is asked about as the Mac "Finder".
* **Requests for Open and Save dialogs are not rate-limited.** A Mac in
  front can ask for a dialog and take the request back, over and over.
  Each one costs the desktop a child process (the user's, to list the
  folder), a window and a line in the log. Root's mount work is limited
  as said above.
* **An input device without the kernel's clock** has its events stamped
  when the desktop reads them. A key pressed before the question came,
  and read more than a second after, would then count: as Don't Allow at
  most, since no key allows.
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
  could write, how the question names each kind of Mac, a refusal that
  is kept, the rate of requests and of mount work) and `test_filedialog`
  (what Home shows, the question, the
  question by itself when the Mac looks into a place, Don't
  Allow, a place that cannot be mounted, the Mac's path in the answer and
  the history, Save at the top of Home and on a read-only disk, malformed
  places; for the question: no key allows, Return refuses, nothing
  counts in the first second or from before it, also when it is read
  five seconds late, a press that came too early, the platform is told
  of the user's refusal and of nothing else, the question's words for
  names of every length). With the mouse through the window manager
  (`wm_button`, and a `plat_event` like the server's): a click in the
  Mac's window hides the question, the next brings it back and the one
  after it does not allow; the second counts from when the window has
  zoomed open; no answer just after a private panel, a dark screen or
  the overview. `test_grants` also has the thinning of the log. What
  `server.c` does with these (the order in `file_ask`, one `DESK_HELLO`,
  which lines are thinned) is not reached by a host test.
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
  checks) on the q800 with System 7.5.3, when Return still allowed. The
  script now clicks Allow and first checks that Return does not allow;
  that version has not been run yet.
* By hand in QEMU: Photoshop 3.0.4 in an app Mac, in its own Open dialog,
  Desktop, Unix, Volumes, Home: the question, Allow, then
  `~/Pictures/Hills.jpg` opened.
