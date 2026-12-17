# Known issues

## A boot volume marked "not unmounted cleanly" crashes macbox

Mac OS clears the HFS "unmounted cleanly" bit (drAtrb bit 8) while a volume is
mounted and sets it again on a proper Shut Down. macbox is usually killed with
the machine, so the bit stays clear. Booting such a volume crashes macbox early
in the ROM, before the Happy Mac:

    macbox: SIGSEGV at pc 0200dc0c (Mac code), fault address 0xffffff00
      a6 fffffec4  a7 0100fb58   code at pc: 202e 003c 6010 200e

Reproduced with `shutdownwarn` on the kernel command line (S50macbox leaves the
disk alone) on a copy of system753.dsk with the bit cleared; the same build
boots the unmodified image. On a real Mac the File Manager would run its
consistency check (MountCheck) on such a volume.

Workaround in rootfs/etc/init.d/S50macbox: mark the volume clean (hfsclean)
before macbox starts. This hides an unclean shutdown from Mac OS.

## "This computer may not have been shut down properly"

Not a bug in macbox: General Controls keeps an invisible "Shutdown Check" file
in the startup volume's root while Mac OS runs and deletes it on Shut Down.
S50macbox deletes it before macbox starts. The persistent alternative is the
General Controls "Warn me if computer was shut down improperly" checkbox,
stored as bit 0x40 of the 'Smrt' 0 resource in
System Folder:Preferences:General Controls Prefs; scripts/mac-shutdown-warning.py
DISK --off clears it in a raw disk image (use it on images we build).

## Accounts (docs/accounts.md)

- **The Mac can change the kernel command line (hda boot).** On the BlueSCSI
  .hda (docs/disk-boot.md) Penguin reads its prefs, including the kernel
  command line, from the Mac boot volume, which is also the disk macbox gives
  the Mac. Mac code runs as the console user, but it can write that file, and
  `init=/bin/sh` on the next boot is root. Fix: keep the booter's settings
  where the box cannot write (the "Linux Boot" volume, or a read-only copy),
  or give macbox a different Mac volume from the one the machine boots.
- **Root mounts the Mac's disk.** macbox-start (root) marks the user's HFS
  volume clean and mounts it to delete "Shutdown Check". The volume is written
  by the Mac, that is by the user, and the kernel's HFS driver is not hardened
  against crafted volumes. Doing the check without a mount, in
  hfsclean (user space), would remove this.
- **"login: bad salt" when someone tries to log in as root.** BusyBox login
  cannot hash with root's locked "!" entry and exits; getty starts a new
  prompt. The login is refused, but the message is not "Login incorrect" and
  there is no delay after the failure.
- **doas does not work in the Linux Terminal app** (no new privileges for
  macbox and its children). That is on purpose: see docs/accounts.md.
