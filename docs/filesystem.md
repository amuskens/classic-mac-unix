# Filesystem: layout, case-insensitivity, ext4

Decided 2026-12-17; **planned, not implemented yet**. This work starts after
the user-accounts work (default user `mac`, root locked, macbox dropping
root) is merged, because it moves the home folders.

## Goals

- A Mac OS X-style top level that a Mac user recognises.
- No trouble from names that differ only in case, for Mac software or for
  people.
- A root filesystem that comes back quickly and safely after a power cut or
  crash.

## Top level

| folder | contents |
|---|---|
| `/Applications` | Linux apps for the native desktop; app stubs for the remote Toolbox |
| `/Library` | system-wide settings (macbox prefs), logs, later fonts |
| `/System` | the OS's own files: the Mac ROM, the read-only System 7.5.3 base disk (snapshots and per-user Macs start from it), the kernel |
| `/Users` | one folder per account (`/Users/mac`, …) and `/Users/Shared` |
| `/Volumes` | mounted disks: HFS partitions, BlueSCSI images, CDs |

The Unix folders (`/bin`, `/dev`, `/etc`, `/lib`, `/proc`, `/sbin`, `/sys`,
`/tmp`, `/usr`, `/var`, …) stay where they are: Linux programs need them.
`/home` stays as a symbolic link to `/Users`, so Unix programs and scripts
that expect `/home` keep working.

## Hidden Unix folders

OS X does the same: the folders are there, the Finder doesn't list them, and
`ls /` in a shell shows everything.

- A text file `/.hidden` lists the names to hide, one per line, as OS X 10.3
  did.
- **Mac Finder:** macbox's shared-volume code (`third_party/basilisk/src/extfs.cpp`)
  already skips dotfiles in its three directory-reading loops. It will also
  skip names listed in `/.hidden`.
- **Native desktop:** its file browser honours the same list.
- **Shell:** unchanged; `ls /` shows everything.
- **"Show Unix files":** a switch that turns hiding off. First as a macbox
  prefs setting, later a checkbox in the planned "Linux" control panel and a
  keyboard shortcut in the native desktop.

### What the Mac's Unix volume shows

Today the Mac's "Unix" volume is only the shared folder `/home/mac`, because
macbox runs as root and a volume rooted at `/` would let the Mac change any
Linux file. Once macbox runs as the logged-in user, the Mac can change only
what that user can, so the volume can show the whole disk: you open it and see
Applications, Library, System and Users, much as Classic saw the OS X disk.
Files the user can't read show up but can't be opened.

## Case-insensitive folders

Mac OS treats names as case-insensitive and Mac programs rely on it: a
program may ask for `readme` when the file is `ReadMe`, which fails on a
case-sensitive folder. Linux supports case-insensitive folders since kernel
5.2 (ext4) and 6.13 (tmpfs); we use 6.18. They behave like HFS: names keep
the capitals as typed, but `ReadMe` and `README` are the same file.

| where | case |
|---|---|
| `/Users`, `/Applications`, `/Library` (and everything inside) | **insensitive** |
| `/bin`, `/etc`, `/usr`, `/var` and the other Unix folders | **sensitive** |
| HFS disks in `/Volumes` | insensitive already (the Linux HFS driver compares names like Mac OS) |

The Unix folders stay case-sensitive on purpose. Some Unix software relies on
names that differ only in case (terminfo has `a/` and `A/`; Perl and Python
have module names that clash by case). Apple hit the same problem, which is
why terminfo on OS X uses hex folder names. Those folders are hidden from Mac
users anyway.

How it is set up:

- Case-insensitivity is a per-folder setting (`chattr +F`) that can be set
  only on an empty folder; new subfolders inherit it. The disk image builder
  creates `/Users`, `/Applications` and `/Library` that way, on a filesystem
  made with the `casefold` feature (`mkfs.ext4 -O casefold`), and the
  account tool creates each new home folder that way.
- The RAM-disk build (QEMU `-kernel`/initramfs) mounts case-insensitive tmpfs
  folders there (`mount -t tmpfs -o casefold …`).
- Name comparison uses Unicode case folding on UTF-8 names. **macbox does
  not convert names today:** `host_encoding_to_macroman()` and
  `macroman_to_host_encoding()` in `third_party/basilisk/src/Unix/extfs_unix.cpp`
  return the name unchanged. A Mac file called `Café` is therefore stored on
  Linux in Mac Roman bytes, which are not valid UTF-8. ext4 compares such
  names byte for byte, without case folding, and Linux tools show them
  garbled. Converting between Mac Roman and UTF-8 in those two functions is
  part of this work (item 5 below). After that, the rules are close to, but
  not exactly the same as, HFS's own table; the rare differences involve
  non-English letters.

If the kernel cost ever had to go (for the LC II, say), a cheaper fallback
exists: macbox's shared-volume code retries a failed lookup ignoring case.
That fixes Mac programs finding files, but does not stop Linux programs from
creating `ReadMe` next to `README`.

## ext4 with journaling for the Linux root

The Linux root partition (today ext2, from `scripts/make-hda.sh`) becomes
ext4 with a journal, mounted by the ext4 driver; the separate ext2 driver is
dropped (ext4 reads ext2 disks too). Two reasons:

- **Case-insensitive folders** need it on disk (above).
- **Journaling.** After a power cut or crash, Linux replays the journal in
  about a second at the next boot. An ext2 root instead needs a full check
  (`e2fsck`), which can take minutes on a 25 MHz Mac with an old SCSI disk.
  The round-2 integration had to add exactly that check, because the ext2
  root kept coming up dirty.

### Cost, measured

Measured 2026-12-17 by building the 6.18.68 kernel config of
`worktree-wf_22952f70-2b5-2` (ext2 root) with `EXT4_FS` and `UNICODE` added
(`m68k-linux-gnu-size`, text + data + bss):

| part | size |
|---|---|
| ext4 driver | 326 KB |
| journal (jbd2) | 36 KB |
| Unicode case-folding tables | 67 KB |
| **whole kernel** | **3.25 MB → 3.68 MB (+417 KB)** |
| dropping the ext2 driver | −36 KB |
| **net** | **about +380 KB** |

About 4 % of an LC II's 10 MB; small on the SE/30, II series and Quadras
(see [hardware-support.md](hardware-support.md)). The RAM-disk build needs
only the 67 KB of Unicode tables for case-insensitive tmpfs.

**Alternative considered:** `/Users` on HFS+ (as OS X did). It is
case-insensitive by design and its driver is already built in, so it costs
nothing extra. Rejected because Linux's HFS+ driver is less robust, has no
journaling on Linux, and there is no small checking tool for it.

## Work items

1. Kernel: `CONFIG_EXT4_FS=y`, `CONFIG_UNICODE=y`, ext4 used for ext2,
   `CONFIG_EXT2_FS` off. e2fsprogs with casefold support in the build.
2. `make-hda.sh`: ext4 with journal and `casefold`; create the top-level
   folders with `+F`; `/home` → `/Users` link; `/.hidden`.
3. RAM-disk build: case-insensitive tmpfs for the same folders.
4. Accounts: homes in `/Users/<name>`, created case-insensitive.
5. macbox extfs: convert names between Mac Roman and UTF-8; honour
   `/.hidden` and the "show all" setting; root the Unix volume at `/` once
   macbox runs as the user.
6. Move macbox's files: prefs to `/Library/Preferences/macbox`, the ROM and
   base disk to `/System/Library/macbox` (names to be settled).
7. Tests: a Mac file named `Café` appears as UTF-8 `Café` in `ls`; the Mac
   Finder shows only the five folders; "show all" shows
   everything; a Mac program opens `readme` for `ReadMe`; Linux can't create
   `README` next to `ReadMe` in `/Users`; a power cut during writes recovers
   by journal replay without a full check.
