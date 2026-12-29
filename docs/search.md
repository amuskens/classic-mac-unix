# Finder search

Command-F opens a search window that finds files by name as you type,
across Home, the MacBox applications and mounted local Mac volumes. A
small per-user indexer, `deskindex`, keeps a file index current, and the
Finder queries it. Quick Search (Command-Space) uses the same index for
its top hits. When there is no index yet, or for a folder the index does
not cover, the Finder reads the folders directly instead.

The design follows the rest of the desktop: idle costs nothing, the work
runs at the lowest priority, and memory stays modest on an SE/30 with
8 MB.

## Using it

* **Command-F** in any Finder window, or the toolbar's search field, opens
  the Search window. A second Command-F brings it to the front and moves
  its third scope to the window it came from.
* Type a name. Results update about a quarter of a second after you stop
  typing (0.4 s after the first letter, which costs the most). There is no
  Return to press and no limit on the number of results.
* **Scope bar:** *This Mac* (everything indexed), *Home*, or the folder the
  search started from.
* **Kind** menu: Applications, Folders, Documents (every file that is not
  an application), Pictures, Text, Archives, Movies, Music, PDF.
* **Date** menu: Today, Last 7 Days, Last 30 Days.
* The list has Name, Kind, Date Modified and Where columns. Click a title
  to sort by it, again to reverse. Until you do, results are in order of
  relevance.
* Up and Down move through the results while you keep typing. Tab moves
  between the field and the list. Return, Command-O, Command-Down or a
  double-click opens the selected item: folders in a Finder window, files
  as Finder opens them. **Command-R** shows it selected in its enclosing
  folder. **Space** (with the list focused) or Command-Y shows it in Quick
  Look, whose arrow keys then step through the results. Command-Option-C
  copies its path. Escape clears the field, then closes the window.
* The status bar says how many items were found, and "indexing..." while
  the first index is still being built. On the right it shows the path of
  the selected item.

Quick Search (Command-Space or Go > Quick Search) lists the Go
destinations, then Applications, then the index's top hits with
applications first. Its second line names the kind and enclosing folder
of an index hit.

## Matching and ranking

Matching ignores case. A query matches when every word of it starts a
word in the name, in any order, in the modern Mac way: `rep` finds
"Annual Report" and "MyReport", `ann rep` finds "Annual Report". A word
starts after a space or punctuation, at a change from lower to upper case
("MacPaint") and between letters and digits ("Track10"). Words of three or
more characters also match inside a word (`port` finds "Report"), ranked
below word matches; shorter words do not, so one or two letters do not
list half the disk.

Results are ordered by:

1. how the name matched: the exact name (also without its extension:
   `report` is the exact name of "Report.txt"), then names that start with
   the query, then word prefixes, then substrings;
2. in Quick Search, applications before other items (among word matches);
3. recency: modified today, in the last week, in the last month, older;
4. name, in Finder's order (Track 9 before Track 10).

## The indexer

`deskindex` is a client name of the single `desk` binary, like
`deskfinder`. `/etc/desk/session` starts it after Finder, as the session's
user, with stdin and stdout on `/dev/null`. One runs per user: it holds a
lock on `~/.cache/finder/indexer.pid`, which also holds its process ID.

**Priority.** It runs under `SCHED_IDLE` (falling back to nice 19) and in
the idle I/O class (`ioprio_set`), so it only gets the CPU and the disk
when nothing else wants them, including a MacBox.

That is not enough on a 68030 Mac with an NCR 5380 (IIcx, SE/30, Duo).
The kernel has no preemption and no I/O scheduler, so the idle I/O class
does nothing. Each read is driven by the CPU in the SCSI worker
(`kworker/...-ncr5380_0`), which runs at normal priority and busy-waits
for the BlueSCSI to answer. The desktop's own page faults wait behind
those reads. So while desk shows its [input hint](desktop.md#input-hint),
`/run/desk/input`, the indexer reads no folders. It looks for the file
before each folder and every 250 ms while it waits. Events from inotify
are still collected and are read once the hint has gone, 2 s after the
last key or mouse movement. Someone who keeps the mouse moving holds the
crawl back for as long as that lasts.

**What it indexes.** Home, `/etc/macbox/apps` (the application profiles),
and local volumes mounted under `/Volumes`, `/media` or `/mnt`. It never
indexes `/proc`, `/sys`, `/dev`, network shares (CIFS, SMB, NFS, FUSE,
AFP), or names that start with a dot: that leaves out `.Trash`,
`~/.search`, `~/.cache` and the `.finf`/`.rsrc` sidecar folders. Hidden
Unix files are not searchable; the per-folder "show hidden files" switch
has no global equivalent to follow. It also skips names with control
characters (the Mac's "Icon\r") and the Mac volume bookkeeping files
(Desktop DB, Desktop DF, Temporary Items and the like). It does not cross
into a server mounted inside Home.

**What it records** for each item: name, enclosing folder, kind, size,
modification time, the Mac file type where it is cheap, and whether the
Mac Finder marks the file invisible. The type comes from the `.finf`
sidecar beside a Unix file (read only in folders that have one) or the
`hfs.type` attribute on Linux's HFS. Kinds come from the type, then the
extension. An alias of an application (as in Applications) counts as an
application. Invisible files are left out of results.

**First run.** It reads the folders breadth first, so Home's top levels
are searchable first. It writes an incomplete index after 3 seconds and
then every 20 seconds while it reads, so search works early and says
"indexing...".

**Staying current.** It puts an inotify watch on each folder it reads.
Changes in a folder mark it; after 1.5 s without further changes (at most
6 s after the first) it reads the marked folders again, reads any new
folder inside them, and writes the index at most every 5 seconds. A
search therefore sees a change within a few seconds. An event queue
overflow makes it check every folder's time.

**Restarting.** It reads its last index back and checks each folder's
modification time against the recorded one. Only folders whose time
changed (or changed within the second the index was written) are read
again. A changed file inside an unchanged folder keeps its old size and
date until the folder changes or the file is touched while the indexer
runs.

**The watch limit.** Each inotify watch keeps an inode in kernel memory,
so the indexer allows one watch per 16 KB of RAM (512 on an 8 MB SE/30,
4096 on a 64 MB Quadra), and never more than the kernel's
`max_user_watches` less 64 for other programs. If it runs out, or the
kernel refuses a watch, the remaining folders stay unwatched and the index
says so. When the search window opens, Finder sends the indexer SIGUSR1
and it checks the times of those folders only.

**Idle.** With nothing changing it sleeps in `poll()` with no timeout on
the inotify descriptor, a signalfd and `/proc/self/mounts` (POLLPRI, for
volumes coming and going). It has no timer.

**Memory.** The indexer keeps the tree in arrays: 36 bytes per item, 4
more for the name order (below), plus its name, so about 55 bytes per
file (2.7 MB for 50,000 files, 0.6 MB for 10,000). It stops adding items at one per 256 bytes of RAM (at least
20,000, at most a million).

## The index file

`~/.cache/finder/index`, written to a temporary file and renamed, so a
reader always sees a whole index. It is native-endian and only read on
the machine that wrote it ([findindex.h](../desktop/src/findindex.h)):

    FidxHeader | FidxMask[count] | FidxEntry[count] | names

* the header: magic, version, flags (complete; some folders unwatched;
  ranked),
  count, the size of the names, when it was written, and how many roots;
* one mask pair per item (8 bytes), see below;
* one entry per item (28 bytes): enclosing folder, name offset and length,
  size, modification time, name rank, Mac type, kind and flags;
* the names, not terminated. Root names are absolute paths.

Items come parent first (breadth first from the roots), so one pass in
file order can mark everything below a scope folder. That makes 36 bytes
plus the name per item: about 55 bytes, 2.7 MB for 50,000 files. Finder
maps the file read-only, so its pages are clean page cache that the kernel
can drop under memory pressure, and checks every offset before using it.

The masks let a query skip most names without reading them. Each
character falls in one of 32 classes (the 26 letters, three groups of
digits, the full stop, other ASCII, other bytes). `chars` has a bit for
every class in the name, `words` for the classes that start a word. A
query needs every class of its letters in `chars`, and for words shorter
than three letters (which match only at word starts) their first letter
in `words`. Most items fail this test with two word comparisons.

**Name ranks.** In a complete index every entry carries its position in
the Finder's name order (case-insensitive, numbers by value, as folder
windows sort). Sorting results by relevance, name or kind then needs no
name comparisons: Finder radix-sorts a 32-bit key (the major key in the
top byte, the rank below it) in four passes over the results. Comparing
names with `qsort` cost 80 ms for 20,000 results in QEMU and would take
seconds on a 68030. The indexer keeps the order between writes: the first
complete write sorts every name once; later writes sort only new names
and merge them in, or sort everything again when more than a quarter of
the items are new. Partial indexes written during the first crawl carry
no ranks, and Finder falls back to comparing names for them.

## The Finder side

Finder watches `~/.cache/finder` with inotify; the descriptor is one of
the extra descriptors its event loop waits on (`desk_extra_fd` in
`deskc.h`). A new index only marks the map stale. Finder maps the new file
when a search next runs, and an open search window with a query runs it
again, so results stay live. The map that a window still shows stays
mapped until the new results replace it. If the file is deleted, Finder
keeps searching the copy it has mapped until a new index appears.

A query runs in slices of 3,000 items between events, so typing stays
responsive on a slow Mac; a new keystroke abandons the slice and starts
again. When the new query extends the last one (another letter, another
word) and every earlier word had three or more letters, it looks only at
the last results. Results are 8 bytes each (an item number and its rank);
rows are drawn from the map, and only the visible rows build paths.

**Without an index** (the indexer has not written one yet, or the scope
folder is outside it), a child process at nice 10 walks the scope folder
(This Mac walks Home), at most 200,000 entries and 16 levels deep, with
the same matching, and sends each match to Finder through a pipe. Finder
shows them as they arrive. The status bar says the folders were read
directly. The old Find made an alias per match in `~/.search/QUERY` and
stopped at 200; it is gone.

## Measurements

Host (Apple M-series, `make -C desktop test`, a synthetic index of 50,000
items with names like "Annual Report 123.txt"): the file is 2.7 MB
(55 bytes per item); a query over all items takes 0.02 to 0.4 ms and
sorting 5,000 results by rank 0.04 ms (1.3 ms comparing names).

QEMU q800 (68040 emulation, 256 MB, `tools/desktop/finder-search-test.py
20000`, with other QEMU guests running on the same host):

| | |
|---|---|
| indexing 20,001 new files in 1,000 folders | 12 s from the first change to a complete index |
| index for 21,115 items | 1.1 MB |
| full crawl from nothing (files in page cache) | about 1 s, 85 ticks of CPU |
| restart with one changed folder | 1 s, 21 ticks |
| idle indexer | 0 ticks over the idle check, state S |
| indexer memory with 21,000 items | 2.6 MB RSS, 1.5 MB anonymous |
| "rep" over 21,115 items, 20,000 hits | search 6 ms, sort 11 ms |
| same synthetic 50,000 items as the host test | search 1 to 10 ms, sort by rank 0 to 4 ms; comparing names: 129 ms for 5,411 hits |

QEMU's timing is not a measurement of a real 68k Mac: it runs the
guest's instructions much faster than a 25 MHz 68040, and its disk is
the host's. Not yet measured on a real Mac. On an SE/30 or IIcx expect a
full query over 50,000 items to take a large fraction of a second; the
slices keep the Finder responsive meanwhile.

## Limits and next steps

* Names only. No content search, no Spotlight-style metadata beyond kind
  and date.
* Dragging a result out of the search window into a folder is not
  supported yet: move or copy needs the Finder's conflict dialog, which
  belongs to a folder window. Use Command-R and drag from the folder.
* The search window has one selection.
* Hidden (dot) files are never indexed.
* A change inside a large folder re-reads the whole folder (each file's
  status), not just the file that changed.
* Results from a live walk are kept as full paths (about 60 bytes each).
