# Updating the system over BlueSCSI Wi-Fi

Design, 2026-12-21. **Nothing here is implemented or tested.** It answers one
need: a test Mac with an internal BlueSCSI v2 (for example inside a
PowerBook Duo, where taking out the SD card means opening the machine)
should get a new build over the Wi-Fi it already has.

Scope: the **host side only**. Linux on the Mac fetches the update and
installs it. The BlueSCSI keeps its stock firmware (the checkout at
`~/repo/bluescsi`, 14cf3498, the one [networking.md](networking.md) names).
Everything below comes from reading this repository, the firmware source and
the recorded Quadra 610 sessions under `out/`. Where something was not
measured or not tried on a real Mac, it says so.

## Summary

- **Two units of update.** The common one is the *system set*: the kernel
  plus the Linux root tree, about 9 MB compressed. The rare one is a *whole
  image*.
- **Recommended mechanism: two images on two SCSI IDs ("slots").** Linux
  runs from one slot and writes the other one as an ordinary SCSI disk. The
  running system is not touched. The existing [Startup Disk](desktop.md#startup-disk)
  code then points the ROM at the other SCSI ID. The old slot stays complete
  and is the fallback.
- **No firmware feature is needed for this.** Both image files are already
  open in the firmware, so what Linux writes to the other SCSI ID lands in
  its file at once. The firmware's Toolbox file commands are only useful for
  putting a new image *file* on the card, and such a file takes effect only
  after the BlueSCSI loses power.
- **Fallback is automatic only after a restart.** These Macs have no boot
  watchdog. A new build that panics can restart itself, and a new build that
  comes up without network can restart itself after a deadline. A kernel
  that hangs needs a person to press the power key. Nobody needs to open
  the machine for any of these.
- **A Mac that does not boot at all cannot be helped by this route.** Then
  the SD card has to come out.
- **First step, one day:** push a kernel to the Quadra 610 in place, and
  measure the Wi-Fi throughput, which nobody has recorded yet.

## What is on the disk

One `.hda` file on the SD card is one SCSI disk. Its name gives the SCSI
ID: `HD30_512.hda` is ID 3 with 512-byte blocks. Layout of the current
Quadra image (1,158,676,480 bytes; the IIcx image is 823,132,160 bytes with
a 320 MB root):

| partition | type, name | size | holds |
|---|---|---|---|
| 1 | `Apple_partition_map` | 63 blocks | the map |
| 2 | `Apple_Driver43` | 32 blocks | Apple SCSI driver |
| 3 | `Apple_HFS` "MacOS" | 224 MB | System 7.5.3 the real Mac boots, `Penguin Prefs` (kernel command line, aliases to the kernel), `Startup Items:Boot Linux` |
| 4 | `Apple_HFS` "Linux Boot" | 16 MB | `Penguin`, `vmlinux` (stripped ELF), `initrd.gz` (rescue ramdisk, not used by the default boot) |
| 5 | `Apple_UNIX_SVR2` `Copland-<hex>` | 640 MB | ext2 root, mounted read-write while Linux runs |
| 6 | `Linux_macbox` "Mac" | 224 MB | MacBox's own System 7.5.3 volume |

Facts that decide the design:

- **The partitions are packed.** There is no spare partition and no second
  slot inside an image (`scripts/hda-assemble.py`).
- **The root is the disk, not RAM.** Programs run from partition 5, so it
  cannot be overwritten as a block image while the system runs. It is ext2
  with no journal; after a power cut `/init` runs `e2fsck -p` on it.
- **The kernel file is free while Linux runs.** Penguin loaded it into RAM.
  The kernel has read-write HFS, and [disk-boot.md](disk-boot.md) already
  says "Linux may mount sda4 to install a new kernel". No script does it
  today.
- **Linux Boot is nearly full.** On the Quadra image it has 4.5 MiB free
  against a 5,048,700-byte kernel. A second kernel fits only if the
  6.5 MB `initrd.gz` goes or `BOOT_MB` is raised. The IIcx image has
  6.1 MB free against 3,881,468 bytes.
- **Penguin finds the kernel through an alias** in `Penguin Prefs` on
  partition 3. The alias stores the volume name and creation date, the
  file's name, file number and creation date. Whether Penguin still finds a
  kernel that was deleted and created again is not tested. Overwriting the
  existing file keeps its file number.
- **The command line names the root by a per-build label**
  (`root=PARTLABEL=Copland-<hex>`). A copy is in `/etc/boot-cmdline`, and
  rcS turns off autologin and the Mac when the two differ
  ([accounts.md](accounts.md), "Boot volume"). Two copies of one build
  share a label and must not be attached together.
- **User data is on the root too:** `/home/mac`, snapshots under
  `/var/lib/macbox`, the SSH host key and authorized key in `/etc/remote`,
  saved Wi-Fi passwords in `/etc/bluescsi-wifi`, `/etc/passwd` and
  `/etc/shadow`. The planned `/Users` layout ([filesystem.md](filesystem.md))
  does not exist yet.

## The unit of update

**System set (the common case).** `scripts/build.sh` produces a kernel and
an initramfs. On a disk image the initramfs is not loaded: `make-hda.sh`
unpacks it into the ext2 root. So "kernel + initramfs" on a real Mac means
*the kernel file on Linux Boot plus the files of the root tree*. A
kernel-only push is the same thing with one component.

The root tree is **not** the raw initramfs. `make-hda.sh` changes it while
it builds the root, and an update that unpacked the raw initramfs over a
running root would undo those changes:

- `/etc/rootshell` would come back (the disk build removes it);
- the `quadra-remote` group would vanish from `/etc/group`, and Dropbear
  (`-G quadra-remote`) would then refuse every login;
- `/etc/macbox/prefs` would lose its `disk` line, and the `APPSET`,
  `MAC_ON_DEMAND`, `RAMSIZE` and Photoshop edits would be lost;
- `/sbin/e2fsck`, `/etc/fstab`, Dropbear and the desktop artwork are not in
  the initramfs at all.

So the root component has to come from the same step of `make-hda.sh` that
builds the root today, run with the same options as the target Mac's image,
and written out as a tree instead of an ext2 image. The update treats the
root's files in three classes:

| class | examples | on update |
|---|---|---|
| system | `/init`, `/bin`, `/sbin`, `/usr`, most of `/etc` | replaced; files the old build had and the new one lacks are removed |
| slot identity | `/etc/boot-cmdline` | never touched by a system set: it must match the Penguin prefs and root label of that image |
| machine state | `/etc/remote`, `/etc/bluescsi-wifi`, `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/macbox/.basilisk_ii_xpram`, `/var/lib/macbox-settings`, `/home`, snapshots | kept |

A build that adds a system account or group then needs a rule for merging
it into the kept files. None is designed here.

Not in a system set: the Mac boot volume (partition 3), `Penguin Prefs` and
so the kernel command line, the MacBox volume (partition 6) and the Mac base
disks `appbase.dsk` and `otbase.dsk` (235 MB apparent each, sparse). A
change to any of those is a whole-image update.

Snapshots are bound to the macbox binary's build ID
([snapshots.md](snapshots.md)). A system set that changes `macbox` makes the
Mac rebuild them, so the first launch after an update takes a full Mac boot.

The 68030 and Quadra builds differ. The manifest names the CPU profile and
the Mac refuses a set built for the other one.

**Whole image (rare).** A complete new `.hda`: new Mac boot volume, new
command line, new base disks, a new partition layout. It cannot be written
over the running image. It can be written over *another* image.

## What Linux on the Mac has to work with

- **Fetch:** BusyBox `wget` (HTTP, and HTTPS without certificate checks),
  `nc`, `tftp`. No `curl`, `scp`, `rsync` or SSH client.
- **Check:** BusyBox `sha256sum` and the other digest tools. **No signature
  tool of any kind.**
- **Unpack and write:** `tar`, `gunzip`, `unxz`, `cpio`, `dd`, `mke2fs`,
  `e2fsck`, `hfsclean`, the kernel's HFS and ext2.
- **Remote access:** Dropbear, server only, and only on images built with
  `REMOTE_KEY` ([remote-access.md](remote-access.md)). The key holder gets
  a shell as `mac`. Root needs `doas` and `mac`'s password; a `mac` with no
  password yet is refused. Files have already been pushed to the physical
  Quadra this way (`ssh ... 'cat > file'`, then `sha256sum -c`).
- **A precedent for download-and-verify:** `copland-app` fetches by plain
  HTTP and checks against a SHA-256 list that shipped in the image.
- **Boot target:** the Startup Disk panel's root helper
  (`desk startup-targets`) writes the ROM's startup SCSI ID into PRAM, four
  bytes at 0x78, with structural checks of the target disk, a read-back of
  all 256 bytes and a rollback on mismatch. It picks a SCSI ID, not a
  partition and not an SD-card file. It is tested in QEMU only.
- **The README's TLS proxy does not exist.** BusyBox TLS proves nothing
  about the server, so HTTPS adds no authenticity here.

## What the stock firmware offers

| firmware fact | consequence for this route |
|---|---|
| An image file backs a SCSI ID and stays open from firmware start | Linux can rewrite any attached image through its SCSI ID, as a block device. This is the main path |
| Images are scanned only when the firmware starts, the SD card is re-seated, or USB mass storage exits. A SCSI bus reset does not re-scan, and no SCSI command restarts the firmware | A new or renamed image file appears only after the BlueSCSI loses power. A Mac restart may not cut that power |
| Toolbox send-file (0xD3, 0xD4, 0xD5) works on every target, and `SET_WORKING_DIR` (0xD9, 0x02) can point it at the card root | Linux could put a new file on the card with `SG_IO`. The kernel option is already on; nothing in the repo sends these commands yet |
| Send is append-only: the offset field is ignored, a retried chunk is appended twice, at most 127 × 512 = 65,024 bytes per command, one transfer at a time | No resume. Any error means starting the file again |
| No rename, delete, checksum or free-space command. Names are at most 32 characters. An existing name is silently emptied and overwritten | Verify by reading back with `GET_FILE` (files under 4 GiB) and hashing on the Mac. Old files can never be removed remotely |
| Nothing stops a send from truncating the file that backs a live SCSI ID | Never send to a name that is in use. A new image needs a new name |
| `bluescsi.ini` `[SCSI<id>] IMG0=` picks a file at the next start, and the ini can be rewritten by Toolbox, but not atomically | A power cut during the rewrite leaves a short ini: defaults, and possibly no Wi-Fi. Avoid |
| START STOP UNIT with LoEj switches a fixed disk to its next image at run time | Unexamined under a mounted root. Not used |
| Any `X.ori` in the card root is copied over `X` at every firmware start, and is never deleted | It would undo every update at each power-up. Not used |
| Wi-Fi is a raw Ethernet bridge with a 20-frame ring that silently drops when the Mac does not poll. Credentials come from `bluescsi.ini`, or from a SCSI join that the firmware does not save | TCP hides the drops. Machines that take updates should have their Wi-Fi credentials in `bluescsi.ini` |

`SET_WORKING_DIR` dates from 15 March 2026 firmware. `GET_CAPABILITIES`
(0xD9, 0x01), byte 1 bit 0x04, tells whether a board has it.

## Limits

- **No boot watchdog.** `CONFIG_WATCHDOG` is off and the hardware has none.
  `CONFIG_PANIC_TIMEOUT` is 0, so a panic halts until someone restarts,
  unless `panic=N` is on the command line.
- **Restart from Linux is recorded only in QEMU** (the d1 to d2 run in
  disk-boot.md). The Quadra 610 takes the kernel's ROM-reset path, whose
  own comment is "works on some"; the IIcx takes a 68030 routine and the
  LC II asks Egret. It has to be checked on each real Mac.
- **RAM.** The physical Quadra 610 has 48,800 kB, no swap, 33 to 38 MB
  available at idle. `/tmp` is a tmpfs with the default limit of half of
  RAM, about 24 MB. No RAM figures exist for a physical IIcx or LC II.
- **Throughput is not recorded.** See "Transfer times".
- **One SCSI bus carries everything.** Disk writes, Wi-Fi frames and the
  Wi-Fi poll all go through the same BlueSCSI, which handles one command at
  a time. The Quadra log has one `mac_esp: PDMA timeout` with aborted
  DaynaPORT commands (`out/quadra-steal/dmesg-oops.txt`); its cause is
  unknown.

## Candidate mechanisms

**A. In place, on the running image.** Stage the set on the root, check it,
overwrite `vmlinux` on Linux Boot (keeping the old kernel as a second file),
replace the root's system files, restart. Needs nothing on the card and no
new layout. The old root files are gone after the install, a power cut in
the middle leaves a mixture, and a bad build leaves nothing to fall back to
except the old kernel, picked by hand in Penguin.

**B. Two images on two SCSI IDs.** The card holds two Copland images from
two separate builds, for example `HD30_512.hda` and `HD50_512.hda`. Linux
runs from one and sees the other as a second disk (`/dev/sdX`). It writes
the other disk's Linux Boot and root partitions (system set) or the whole
disk (whole image), reads back and checks, then sets the startup SCSI ID
with the existing PRAM code and restarts. The previous slot is untouched,
including its Mac OS volume and launcher.

**C. One image with A/B parts.** Two kernel files on Linux Boot and two
root partitions, switched by rewriting the alias and the command line in
`Penguin Prefs`. Needs a new image layout (`rootfs/init` hard-codes
partitions 3, 5 and 6), a one-time re-image, and a non-atomic write to the
Mac boot volume, which is marked dirty after every boot. The Mac OS volume,
the launcher and Penguin stay single points of failure. Falling back by
hand means typing a 16-digit label into Penguin.

**D. Send a new image file through Toolbox.** Upload under a new name to
the card root, read back, hash. The file takes effect only at the next
firmware start, and which file wins for an ID then depends on directory
order or on an ini rewrite. Old files cannot be deleted. The whole image
(0.8 to 1.2 GB) goes through `SG_IO` in 65,024-byte pieces with no resume.

**E. Toolbox upload plus a run-time switch** (START STOP UNIT, LoEj). The
only way to change a slot's backing file without a power cycle. The switch
does not survive a firmware restart, and its behaviour under Linux is
unexamined.

**F. Rewrite the running image from a RAM root.** Copy BusyBox to a tmpfs,
`pivot_root`, unmount the disk and write it. No fallback of any kind: a
failure at any point leaves no bootable system.

**G. Kiosk `.ori` restore.** Rejected: it restores at every power-up.

**H. kexec for a one-shot kernel trial.** Would start a new kernel without
writing the boot volume, and any restart would return to the installed one.
`CONFIG_KEXEC` is off, there is no kexec tool in the image, and passing the
Mac's boot information on is unexamined. Possibly a later convenience; not
a way to install.

## Comparison

| | unit | needs beforehand | running system touched | power cut during write | bad build | takes effect | verdict |
|---|---|---|---|---|---|---|---|
| A in place | system set | nothing | yes | may not boot | old kernel by hand; old root is gone | next restart | first step; single-image machines |
| B two SCSI IDs | system set, whole image | second image on the card, two free IDs | no | harmless | other slot intact; switch by PRAM | next restart | **recommended** |
| C A/B parts in one image | system set | new layout, re-image | boot volume only | prefs may be torn | old parts, chosen in Penguin | next restart | not chosen |
| D Toolbox new file | whole image | free card space | no | harmless | old file still there, but needs an ini rewrite | after BlueSCSI power cycle | only to add a slot file |
| E Toolbox + LoEj switch | whole image | as D | depends on the ID | unknown | unknown | at once, until power-up | not planned |
| F RAM root | whole image | enough RAM | destroyed | no boot | none | next restart | rejected |
| G `.ori` | whole image | | | | | every power-up | rejected |
| H kexec | kernel | kernel option, tool | no | harmless | restart | at once, once | later, unexamined |

## Recommended design

### Slots

A slot is a SCSI ID that carries a complete Copland image. The card holds
two. They must come from **two separate `make-hda.sh` runs**, so that their
root labels and "Linux Boot <hex>" volume names differ; a copy of one file
under a second name is the "clones share a partition label" case that
disk-boot.md forbids. `rootfs/init` already finds its own boot and MacBox
partitions from the mounted root, whatever letter the disk gets.

Needed before two slots can sit on one bus:

- **The IIcx build drops the unique volume suffix** (`make-iicx.sh` sets
  `BOOTLINUX`, and `make-hda.sh` then names the volume plain "Linux
  Boot"). Two such images together would confuse Penguin's alias. The
  suffix has to stay on.
- **`S48volumes` mounts the other disk's HFS volumes** read-only under
  `/Volumes/SCSI` at boot. It should skip a disk that carries a `Copland-`
  root partition, or the updater has to unmount them first.
- **A slot file cannot grow.** The firmware takes the disk size from the
  file. Slot files should be padded to a common size so that a later,
  larger image still fits. `hda-assemble.py` ends the disk at the last
  partition today.
- **Each slot has its own state.** `/home/mac`, snapshots and the MacBox
  volume are per slot. The updater copies the small machine-state files
  (the list above, without `/home` and snapshots) from the running root to
  the other root before a switch. Without `/etc/remote` the SSH host key
  would change; without `/etc/bluescsi-wifi` a Mac whose credentials are
  not in `bluescsi.ini` would come up with no Wi-Fi. A shared data disk is
  an open question.

### Bundle and manifest

The build machine packs a bundle: the kernel (gzipped for transfer; the file
on Linux Boot stays an uncompressed ELF, because whether Penguin 19 loads a
gzipped kernel is not known), the root tree as a compressed tar, and a
manifest. The manifest lists the build ID, the CPU profile, each
component's size and SHA-256, and the SHA-256 of every file in the root
tree. The whole bundle is identified by the SHA-256 of its manifest.

### Applying a system set to the other slot

A root helper on the Mac (working name `copland-update`) does this, detached
from the SSH session so that a dropped connection does not stop it, with a
status file the push command polls:

1. Take the bundle from a staging folder on the **root filesystem**, never
   `/tmp`. Check the manifest digest it was told to expect, then every
   component.
2. Check the other slot: a Copland image, not mounted, a different root
   label, the same CPU profile.
3. Record "slot N: writing" on the running root.
4. Kernel: `hfsclean` if needed, mount the other slot's Linux Boot,
   overwrite `vmlinux` in place, unmount.
5. Root: `e2fsck -p`, mount the other slot's root, replace the system
   files, remove what the old manifest had and the new one lacks, copy the
   machine state across, write the build ID, unmount.
6. Drop the page cache and read both back from the disk. Compare with the
   manifest.
7. Record "slot N: ready".

The download and the write happen one after the other, so the bulk
transfer and the disk write do not compete for the SCSI bus.

### Switching and falling back

Step by step, each stage usable on its own:

1. **Manual.** The updater sets the startup ID with the Startup Disk code
   and restarts. If the new slot is bad, a person at the Mac goes back:
   hold Shift while Mac OS starts, or cancel Penguin's 3-second countdown,
   then choose the other disk in Mac OS's Startup Disk control panel and
   restart. The clean `system.dsk` has an empty Control Panels folder, so
   the panel has to be put on the boot volume first.
2. **Trial boot.** Before the restart the updater leaves a trial marker on
   the new slot. The new slot's rcS, on seeing it, first writes PRAM back
   to the old slot, then waits for `copland-update commit`. The push
   command sends the commit once it can log in over SSH. If no commit comes
   within a deadline (say ten minutes), the Mac restarts and the ROM boots
   the old slot. `panic=30` on the command line makes a panic restart too.
   Commit writes PRAM to the new slot and removes the marker.
3. **Trial boot from the launcher.** Stage 2 does nothing for a kernel that
   never reaches rcS, because PRAM still names the new slot. Moving the
   PRAM write-back into the `Boot Linux` launcher, which runs under Mac OS
   before Penguin and is this repository's own code, closes that. Then any
   restart of a failed trial returns to the old slot. This uses the Mac's
   Start Manager and is not in the repository in any form today.

What is and is not automatic, with stage 3 in place:

| failure of the new slot | what happens |
|---|---|
| userland comes up without network or SSH | deadline passes, restart, old slot |
| kernel panics | restart after 30 s (if restart works on that Mac), old slot |
| kernel or `/init` hangs without a panic | **nothing**, until a person presses the power or restart key; then old slot |
| ROM cannot boot the slot (damaged map or driver) | the ROM is expected to look for another startup device; not tested here |
| Mac OS on the new slot does not reach the launcher (only a whole-image update changes that volume) | PRAM still names the new slot; a person must zap PRAM or the card comes out |

### Whole image

The same slots carry it. The compressed image is fetched to the staging
folder, checked, then decompressed straight onto the other slot's disk from
block 0. Linux re-reads the partition map, the page cache is dropped, the
disk is read back and compared with the SHA-256 of the raw image, and the
machine state is copied into the new root. Then switch as above. The
updater refuses an image whose root label equals the running slot's, or one
that is larger than the slot file.

A new slot file (a third image, or the first second one on a machine whose
card cannot come out) is the only job for the Toolbox commands: send to the
card root under a name that is not in use, read back and hash, then cut
power to the BlueSCSI so the firmware scans it. This path is long and has
no resume; it comes last in the order of work.

### In place, for a single image

Mechanism A is the same helper pointed at its own slot. It is the first
thing to build because it needs no second image, and it is what a
single-image machine keeps. Differences:

- The old kernel is copied to a second file on Linux Boot before `vmlinux`
  is overwritten. On today's Quadra image that needs the rescue
  `initrd.gz` removed, or new images built with `BOOT_MB=32`.
- The root's files are replaced one by one (write beside, then rename). The
  staged tree stays until the install is recorded complete, so a boot that
  finds "installing" can run it again.
- There is no previous root to return to.

## Integrity and authenticity

**Integrity.** SHA-256 at three points: the bundle after download, each
component before it is written, and what was written, read back from the
disk after the page cache is dropped. `sha256sum` speed on a real 68k Mac is
not measured. The only figure is from QEMU, not a Mac: BusyBox `md5sum` of
224 MB took 303 s.

**Authenticity, first.** The SSH session is the trusted channel. Dropbear
accepts only the test key, and the build machine checks the Mac's host key.
The push command passes the manifest's SHA-256 as an argument over SSH; the
helper installs nothing that does not hash to it. The bulk data can then
travel by plain HTTP (`wget` from a server the push command starts on the
build machine) without weakening this, as `copland-app` does with its
shipped list. HTTPS adds nothing, since BusyBox does not check
certificates.

**Authenticity, later.** For updates the Mac fetches on its own, without
SSH, the manifest needs a signature, and the image has no tool to verify
one. That is new code. Two candidates: a small Ed25519 verifier in the
signify or usign style with its own key, or verification of OpenSSH's
signature format, so that `ssh-keygen -Y sign` on the build machine signs
with the Ed25519 key the test disks already carry. Until one exists, pull
updates are not offered.

**Root.** Two ways to give the helper root:

- `ssh -t` and `doas`, which asks for `mac`'s password once per push. Works
  on today's images once `mac` has a password.
- A `nopass` rule for the helper alone, as `desk startup-targets` has. With
  no signature check this lets any process running as an administrator
  install a system, so it belongs only on private test disks, built in
  explicitly as Dropbear is.

## Power loss, step by step

Two slots (B):

| power lost during | written at that moment | after the next power-on |
|---|---|---|
| download | staging file on the running root | old slot boots; `e2fsck -p` runs; the partial file is discarded or, over HTTP, continued |
| kernel or root write | the other slot only | old slot boots; the other slot is marked "writing" and is written again from the start |
| read-back | nothing | old slot boots; verify again |
| PRAM write | normally one byte (the first three of the four stay `ff ff ff`) | old or new slot; the helper's read-back never ran, so the updater checks PRAM at boot |
| trial boot, before commit | nothing essential | stage 2 or 3: old slot. Stage 1: new slot again |
| commit | PRAM, then the marker | new slot; a marker left behind only asks for the commit again |

In place (A):

| power lost during | after the next power-on |
|---|---|
| download, staging, check | unchanged system |
| copy of the old kernel | unchanged system; Mac OS may check the Linux Boot volume |
| overwrite of `vmlinux` | **Linux does not start.** At the Mac: open Penguin, choose the saved old kernel. If the HFS volume itself is damaged, the card comes out |
| root file replacement | a mixture of old and new files. If it boots, the install is run again from the staged tree. If not, the card comes out |

The second table is the reason for the first.

## RAM, /tmp and disk space

- Nothing is staged in `/tmp`. A system set (9 MB) would fit in the
  Quadra's 24 MB tmpfs but would take that RAM from the Mac, and it would
  not fit on a small machine at all.
- Staging is a root-owned folder on the ext2 root. The Quadra's root had
  567 MB free. A system set needs about 25 MB there for the bundle and the
  unpacked tree (12.3 MB), a whole Quadra image 55 MB compressed.
- Everything streams: `gzip` and `tar` need little memory, and a whole
  image goes from the staged file through `gunzip` to the block device
  without an unpacked copy.
- Linux Boot needs room for one more kernel (see "In place").
- The LC II (10 MB, 2.2 MB free with the root on disk) is not ruled out by
  this, and not tested.

## Transfer times

**No throughput over BlueSCSI Wi-Fi has been recorded**, in either
direction, on any Mac. The only real-hardware network figure is a 235 ms
average ping to the Quadra. The 180 to 220 KB/s in networking.md is MacTCP
through slirp inside QEMU and says nothing about Wi-Fi. The table is
arithmetic for three assumed rates, not a measurement:

| payload | size | at 50 KB/s | at 100 KB/s | at 200 KB/s |
|---|---|---|---|---|
| Quadra kernel, gzipped | 2.4 MB | 49 s | 24 s | 12 s |
| system set, 68030 | 8.2 MB | 2.7 min | 1.4 min | 41 s |
| system set, Quadra | 9.0 MB | 3.0 min | 1.5 min | 45 s |
| IIcx image, gzipped | 28.0 MB | 9.3 min | 4.7 min | 2.3 min |
| Quadra image, gzipped | 55.2 MB | 18.4 min | 9.2 min | 4.6 min |

What bounds the rate: the Wi-Fi driver polls the BlueSCSI with one SCSI
READ per poll, which returns about two frames; it sends one frame per SCSI
WRITE; and SSH encryption costs CPU on a 68030. None of these has a
measured figure.

Writing is separate and also unmeasured. A system set writes about 17 MB.
A whole Quadra image writes 1,159 MB and reads it back: at an assumed
1 MB/s that is 19 minutes each way, at 0.5 MB/s 39 minutes. Writing only
the partitions that changed is the obvious saving; it waits for a measured
need.

## Developer workflow

One command on the build machine, working name `scripts/push-update.sh`:

```
scripts/push-update.sh mac@HOST            # system set from out/
scripts/push-update.sh --kernel mac@HOST   # kernel only
scripts/push-update.sh --image out/HD50_512.hda mac@HOST
```

What it does:

1. Reads the Mac's build ID, CPU profile, running slot and free space over
   SSH. Refuses a mismatch.
2. Builds the root tree with the options recorded for that Mac, packs the
   bundle, writes the manifest.
3. Sends the bundle: through the SSH session (`ssh ... 'cat > file'`, as
   was done by hand on the Quadra), or, once measured to be faster, by
   starting an HTTP server and having the Mac fetch with `wget -c`, which
   can continue a broken download.
4. Starts the helper with the manifest digest, shows its status until the
   write and read-back are done.
5. Switches the slot and restarts the Mac, waits for it to answer on SSH
   again, checks the build ID, sends the commit.
6. Reports which build runs and which slot is the fallback.

Boot the build in QEMU before pushing it. For the Quadra,
`scripts/qemu-rom-boot.py` runs the same ROM, Mac OS, Penguin and Linux
chain, and most bad builds can be caught there. Whether the command
insists on it is a choice to make when it is written.

## When the Mac does not boot

This route runs on Linux on the Mac. **If Linux does not come up with its
network, nothing can be pushed.** What remains, in order:

1. Restart the Mac. With trial boot, an uncommitted slot gives way to the
   old one.
2. At the keyboard, start Mac OS without Linux (Shift, or Cancel in
   Penguin), and choose the other slot in Startup Disk. In place: choose
   the saved old kernel in Penguin.
3. Zap the PRAM so the ROM picks a startup disk itself. This also resets
   32-bit addressing and the monitor depth, which the boot needs, so it is
   a last resort.
4. Take out the SD card.

Step 4 is the only one left when Mac OS on both slots fails, when the card's
Wi-Fi settings are wrong, or when the BlueSCSI itself does not start.

## Order of work

1. **Kernel push in place, with measurements** (the first milestone,
   below).
2. **Root tree as a build output.** Split the root step of `make-hda.sh`
   so that it can write the tree and its file list; record the build
   options and a build ID in the image.
3. **System set in place.** The helper, the manifest, staging, the three
   file classes, detached run and status, `push-update.sh`.
4. **Two slots, manual switch.** The IIcx volume name, `S48volumes`,
   padded slot files, apply to the other slot, machine-state copy, PRAM
   switch through the Startup Disk code. Check the PRAM write on each real
   Mac first.
5. **Trial boot.** Marker, write-back in rcS, commit and deadline,
   `panic=30`; then the write-back in the launcher.
6. **Whole image to the other slot.**
7. **Toolbox client**, to add a slot file without removing the card.
8. **Signed manifests**, then updates the Mac fetches itself.

### First milestone (one day)

Put a new kernel on the physical Quadra 610 without touching the card, and
write down the numbers every later step depends on.

- On the build machine: gzip `vmlinux.stripped`, compute its SHA-256, send
  both and a short shell script to `/home/mac` over the existing SSH
  access.
- On the Mac, with `doas`: check the hash; note whether `hfsclean -n`
  reports Linux Boot as dirty; mount it; save the old kernel; overwrite
  `vmlinux` in place; unmount; read back and compare; restart.
- First in QEMU with the real ROM, on a copy of the same image, to learn
  whether Penguin starts the overwritten file and whether it minds a
  missing `initrd.gz`. Then on the Quadra.
- Record under `out/` and copy into this page: download rate through SSH
  and through plain HTTP; `sha256sum` time for the kernel; HFS write and
  read-back time; whether `reboot` restarts the real Quadra; whether Wi-Fi
  is back without a power cycle; `uname -v` before and after.

Done when the Quadra runs a kernel that was never on the card while the
card was in a reader.

## Risks

- **The PRAM write has never run on a real Mac.** The record format
  (`ff ff ff`, then 0xdf minus the ID) is described in the code as the
  Quadra ROM's default. The IIcx and LC II may differ.
- **Restart from Linux is unproven on hardware.** Trial boot depends on it.
- **Linux's HFS write path is little used.** Writing the other slot limits
  the damage to that slot; in place it is the boot volume.
- **Penguin's alias** after an in-place overwrite, and the dirty flag of
  Linux Boot after a Penguin boot, are both untested.
- **Sustained SCSI traffic.** The recorded PDMA timeout hit exactly the two
  DaynaPORT commands the Wi-Fi driver uses. A long download followed by a
  long write is the heaviest load this bus has seen.
- **Whole-image times may be long.** At an assumed 0.5 MB/s a Quadra image
  takes about 80 minutes to write and read back. Nobody has measured the
  rate.
- **State splits between slots.** A user's files stay on the slot they were
  made on until a shared data disk exists.
- **Two images on one bus.** Mac OS mounts four HFS volumes with repeated
  names; only the Quadra build's unique suffix has been designed for that.
- **Security.** No signatures; a `nopass` helper is root for any
  administrator process; HTTP pull is safe only with the digest from SSH.
- **Wi-Fi settings are outside the update.** Lost credentials cut the Mac
  off, and rewriting `bluescsi.ini` remotely is not atomic.
- **The PowerBook Duo is not a supported machine yet.**
  [hardware-support.md](hardware-support.md) says the 68030 PowerBooks were
  not looked at, and `CONFIG_ADB_PMU` is off. PRAM access and restart there
  are unknown.

## Open questions for the owner

1. Which SCSI IDs can the two slots have on each test Mac? The Quadra
   showed four disks and two network targets, which leaves little room.
2. Is separate user state per slot acceptable on the test machines for
   now, or should a shared data disk (the planned `/Users`) come first?
3. Root for the helper: a password prompt on every push, or a `nopass`
   rule on test disks only?
4. Signatures: reuse the Ed25519 SSH test key, or a separate update key?
   Is a pull update from the desktop wanted at all?
5. Does the internal BlueSCSI lose power on Restart, on Shut Down, or only
   at the wall, on each machine? It decides when a Toolbox-sent file
   appears.
6. Which firmware version is on each board (does it have
   `SET_WORKING_DIR`)?
7. Should `BOOT_MB` become 32 so two kernels and the rescue `initrd.gz`
   fit, or should the unused `initrd.gz` go?
8. May the default command line gain `panic=30`?
9. Does the owner's System 7.5.3 install have the Startup Disk control
   panel to put on the boot volume?
10. Can the Mac reach the build machine directly on the Wi-Fi network, for
    the HTTP fetch?
11. Which Duo, and is supporting it (PMU, PRAM, restart) part of this
    work?

## Not planned: receiving files in the firmware

A receiver inside the BlueSCSI firmware could take an image over Wi-Fi
while the Mac is switched on but will not boot, which is the one case this
design cannot cover. The stock firmware cannot do that: it has no IP stack of its
own and only passes raw Ethernet frames between the radio and the SCSI bus.
Adding one means a firmware fork to build and maintain. The owner has
decided against custom firmware for now, so this is out of scope.
