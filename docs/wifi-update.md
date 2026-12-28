# Updating the system over BlueSCSI Wi-Fi

Design, 2026-12-21. **Nothing here is implemented or tested.** It answers one
need: a test Mac with an internal BlueSCSI v2 (for example inside a
PowerBook Duo, where taking out the SD card means opening the machine)
should get a new build over the Wi-Fi it already has.

Scope: the **host side only**. Linux on the Mac fetches the update and
installs it. The BlueSCSI keeps its stock firmware (the checkout at
`~/repo/bluescsi`, 14cf3498, the one [networking.md](networking.md) names).
Everything below comes from reading this repository, the firmware source and
the recorded Quadra 610 sessions under `out/`, and from the two-disk QEMU
runs in "Two Copland disks on one bus". Where something was not measured or
not tried on a real Mac, it says so.

## Summary

- **Two units of update.** The common one is the *system set*: the kernel
  plus the Linux root tree, about 9 MB compressed. The rare one is a *whole
  image*.
- **Recommended mechanism: two images on two SCSI IDs ("slots").** Linux
  runs from one slot and writes the other one as an ordinary SCSI disk. It
  writes nothing of the slot it runs from. The PRAM logic of the existing
  [Startup Disk](desktop.md#startup-disk) panel then points the ROM at the
  other SCSI ID. The old slot stays bootable and is the fallback.
- **The slots do not isolate themselves.** Mac OS on the booted slot mounts
  the other slot's HFS volumes and writes to them at every boot, and a
  half-written slot stops the good one at an "initialize this disk?"
  dialog. Both were seen in QEMU. So a slot that is being written, or that
  failed its trial, is first **hidden**: the driver count in its block 0 is
  set to zero, and the ROM and Mac OS then leave the disk alone. It is shown
  again as the last step, after it is written and checked.
- **PRAM is not the only record.** A flat PRAM battery or a PRAM zap makes
  the ROM pick a disk itself. Which slot is the committed one is therefore
  also written on the disks, and Linux puts PRAM right from that.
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
  measure the Wi-Fi throughput and the hashing and unpacking speed. None
  of them is recorded for a real Mac.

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
root's files in these classes:

| class | examples | on update |
|---|---|---|
| system | `/init`, `/bin`, `/sbin`, `/usr`, most of `/etc` | replaced; files the old build had and the new one lacks are removed |
| slot identity | `/etc/boot-cmdline` | never touched by a system set: it must match the Penguin prefs and root label of that image |
| machine state | `/etc/remote`, `/etc/bluescsi-wifi`, `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/macbox/.basilisk_ii_xpram`, `/var/lib/macbox-settings`, `/home`, snapshots | kept |
| slot record | `/var/lib/copland-update/current` (see "The slot record") | written only by the updater and by a commit; never copied between slots as machine state |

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
  **Only its logic can be reused, not the helper itself.** The helper exits
  unless `doas` set `DOAS_USER` to a non-root user who owns
  `/run/desk/socket`, so that user's desktop session must be running. It
  reads a binary request with `recv()` on fd 0, so its input must be a
  socket, and the request must repeat the helper's own scan result and the
  four PRAM bytes read before. rcS has no desktop yet, and a detached root
  updater has no `DOAS_USER`. The reusable parts are `startup_map()` and
  `startup_pram()` in `desktop/src/startup_media.c`.
- **The README's TLS proxy does not exist.** BusyBox TLS proves nothing
  about the server, so HTTPS adds no authenticity here.

## What the stock firmware offers

| firmware fact | consequence for this route |
|---|---|
| An image file backs a SCSI ID and stays open from firmware start | Linux can rewrite any attached image through its SCSI ID, as a block device. This is the main path |
| Images are scanned only when the firmware starts, the SD card is re-seated, or USB mass storage exits. A SCSI bus reset does not re-scan, and no SCSI command restarts the firmware | A new or renamed image file appears only after the BlueSCSI loses power. A Mac restart may not cut that power |
| Toolbox send-file (0xD3, 0xD4, 0xD5) works on every target, and `SET_WORKING_DIR` (0xD9, 0x02) can point it at the card root | Linux could put a new file on the card with `SG_IO`. The kernel option is already on; nothing in the repo sends these commands yet |
| The working directory is one value for the whole firmware. It applies to every SCSI ID and stays until the firmware restarts. A bus reset or a Mac restart does not clear it; only a path of one NUL byte does | After a session that set it to `/`, every other Toolbox client works in the card root, for example the BlueSCSI Toolbox program under Mac OS after a warm restart. A file it sends under the name of an image or of `bluescsi.ini` is emptied at once. The client must reset the directory when it finishes or fails |
| Send is append-only: the offset field is ignored, a retried chunk is appended twice, at most 127 × 512 = 65,024 bytes per command, one transfer at a time | No resume. Any error means starting the file again |
| From `SEND_FILE_PREP` until `SEND_FILE_END` the file's directory entry says 0 bytes. Only END, or a close for another reason, writes the length and the first cluster | A power cut leaves an empty file under the image's name, and the clusters already written are lost card space. An aborted send whose file gets closed leaves a short file. See "Adding a slot file through Toolbox" |
| An empty image file is refused at firmware start, but its SCSI ID stays enabled with no file behind it | Later files for that ID are skipped as "already in use". The ID answers NOT READY. From `sd.c`, not run: Linux then waits up to 100 s for it at each boot |
| No rename, delete, checksum or free-space command. Names are at most 32 characters. An existing name is silently emptied and overwritten | Verify by reading back with `GET_FILE` (files under 4 GiB) and hashing on the Mac. Old files can never be removed remotely |
| The firmware reports SCSI-2, so Linux puts the LUN into the top three bits of CDB byte 1 of every command, `SG_IO` included (`scsi_lib.c`; neither Mac SCSI driver sets `no_scsi2_lun_in_cdb`) | A Toolbox argument in that byte is cut to five bits. `GET_FILE` takes the file index there, so an index of 32 or more reads another file. The old length form of send (CDB bytes 1 and 2) is cut to 8191 bytes. Not affected: the 0xD9 subcommands 1 to 3, and send with the block count in CDB byte 6 |
| Nothing stops a send from truncating the file that backs a live SCSI ID | Never send to the name of an image that is in use |
| `bluescsi.ini` `[SCSI<id>] IMG0=` picks a file at the next start, and the ini can be rewritten by Toolbox, but not atomically | A power cut during the rewrite leaves a short ini: defaults, and possibly no Wi-Fi. Avoid |
| START STOP UNIT (0x1B) with LoEj and Start=0 switches a fixed disk at run time to the next root file whose name starts with the same three characters (`HD5`), in alphabetical order, wrapping round; with no other such file it reopens the same one and reports it ejected. Toolbox 0xD8 switches the addressed target to a file from folder `CD<id>`, picked by index, and does not check the device type | Either one swaps the backing file under a mounted filesystem. Neither survives a firmware restart. Not used, and the updater never sends 0x1B with LoEj or 0xD8 to a slot's SCSI ID |
| Any `X.ori` in the card root is copied over `X` at every firmware start, and is never deleted | It would undo every update at each power-up. Not used |
| Wi-Fi is a raw Ethernet bridge with a 20-frame ring that silently drops when the Mac does not poll. Credentials come from `bluescsi.ini`, or from a SCSI join that the firmware does not save | TCP hides the drops. Machines that take updates should have their Wi-Fi credentials in `bluescsi.ini` |

`SET_WORKING_DIR` is in the releases from v2026.04.27 on (and in
v2026.04.19-dev). It came in as `SET_UPLOAD_DIR` in a commit of 15 March
2026; v2026.03.01 does not have it. `GET_CAPABILITIES` (0xD9, 0x01) reports
it in byte 1, bit 0x04, but the bit alone gives a false "yes" on old
firmware. Before v2026.02.08 the firmware ignores the subcommand and always
answers with its device list, and byte 1 of that is the device type of SCSI
ID 1, or 0xFF when ID 1 is unused. Bit 0x04 is set for 0xFF and for types 4
to 7, which include the DaynaPORT (6). So the client accepts the answer only
when byte 0 is 0, byte 1 has no bit above 0x07, and bytes 2 to 7 are all
zero. A device list cannot look like that: it would need fixed disks on IDs
2 to 7, and 7 is the Mac's own ID. Then the client sets the directory, reads
it back with `GET_WORKING_DIR` (0xD9, 0x03), and stops unless it reads `/`.

## Two Copland disks on one bus

Mechanism B below puts two Copland images on one SCSI bus. What the ROM and
Mac OS then do was tried in QEMU 11.1.2 q800 with the real Quadra ROM
(`images/quadra.rom`): a good image at ID 3
(`out/startup-disk/boot2/cold.hda`), PRAM naming ID 3, and a second Copland
image at ID 0 (`out/fontsboot/quadra610/HD30_512.hda`) behind a qcow2
overlay that was damaged in different ways before the boot. **None of this
was run on a real Mac, or with the IIcx or LC II ROM.** The review's own
logs and screenshots were in a temporary folder and are not in the
repository; one run takes about a minute to repeat.

| second disk, at ID 0 | what happened |
|---|---|
| intact | Linux on ID 3 up (`rcS: done`) after 21 s. Mac OS wrote 32 sectors to the second disk |
| Linux Boot partition zeroed at its start | **No Linux.** Mac OS stops at "This disk is unreadable by this Macintosh. Do you want to initialize the disk?" (16 MB), before Startup Items. Pressing Return (Cancel) at 45 s let the boot go on; `rcS: done` at 70 s |
| MacOS partition with its MDB kept and its B-trees zeroed | the same dialog (224 MB) |
| map and driver valid, both HFS partitions blank | the same dialog |
| driver count in block 0 zero, both HFS partitions blank | Linux on ID 3 up after 34 s. Mac OS wrote nothing to the second disk. Linux still listed its six partitions |
| block 0 zeroed, or blocks 0 to 63 | Linux up, nothing written; Linux no longer sees the partitions |
| driver count zero, and PRAM names this disk | the ROM boots ID 3 instead |
| both disks intact, PRAM all zeros | the ROM writes its defaults (`ff ff ff df` at 0x78, 0x40 at 0x8A) and boots **ID 0**. Penguin stops at its "24-bit addressing" dialog |

What follows:

- **A half-written slot can stop the good slot.** The dialog waits for a
  person. Linux never starts, so the Mac is off the network, and the
  dialog's Initialize button erases the volume.
- **Mac OS writes the other slot at every boot.** It mounts both Apple_HFS
  volumes of the other disk read-write, and Penguin then ends Mac OS without
  unmounting them. In the recorded run `out/startup-disk/mount-ffffffdc-30`
  the other disk's Linux Boot went from 3 files to 5, from 11,796 free
  blocks to 11,664 and from write count 5 to 16; its MacOS volume went from
  write count 634 to 636.
- **The "unmounted cleanly" flag says nothing here.** After those boots all
  four volume headers still had it set (`drAtrb` 0x0100). Linux mounts a
  volume read-only only when the flag is clear, so it would mount these
  read-write whether or not Mac OS left them consistent. `hfsclean` changes
  the one flag byte and checks nothing.
- **A driver count of zero hides a disk.** The ROM loads no driver from it.
  Mac OS does not mount or write it, the ROM does not boot it, and Linux
  still sees its partitions. `startup_map()` already refuses such a disk.
  This is the *slot mark* of the design below.
- **After a PRAM reset the ROM picks the disk.** It can be either slot.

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
- **PRAM needs its battery.** The startup SCSI ID lives in PRAM. With a
  flat or missing battery, or after a PRAM zap, the ROM writes its defaults
  and picks a disk itself: ID 0 in QEMU with the Quadra ROM. On the Quadra
  the defaults also mean 24-bit addressing, where Penguin waits at a dialog.
  The state of the battery in each test Mac is not recorded anywhere in
  `docs/`.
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
runs from one and sees the other as a second disk (`/dev/sdX`). It hides
the other disk, writes its Linux Boot and root partitions (system set) or
the whole disk (whole image), reads back and checks, shows the disk again,
then sets the startup SCSI ID in PRAM and restarts. Linux does not write the
slot it runs from. Mac OS is another matter: at each boot it mounts and
writes the HFS volumes of every slot that is not hidden, the fallback's
included (see "Two Copland disks on one bus").

**C. One image with A/B parts.** Two kernel files on Linux Boot and two
root partitions, switched by rewriting the alias and the command line in
`Penguin Prefs`. Needs a new image layout (`rootfs/init` hard-codes
partitions 3, 5 and 6), a one-time re-image, and a non-atomic write to the
Mac boot volume, which Mac OS mounted in that same boot and did not unmount.
The Mac OS volume,
the launcher and Penguin stay single points of failure. Falling back by
hand means typing a 16-digit label into Penguin.

**D. Send a new image file through Toolbox.** Upload to the card root,
read back, hash. The file takes effect only at the next firmware start, and
which file wins for an ID then depends on directory order or on an ini
rewrite. Old files cannot be deleted. The whole image (0.8 to 1.2 GB) goes
through `SG_IO` in 65,024-byte pieces with no resume. The file has its image
name while it is being sent, so an interrupted send leaves an empty or short
file that the firmware acts on at its next start.

**E. Toolbox upload plus a run-time switch.** There are two switches: START
STOP UNIT with LoEj and Start=0, and Toolbox 0xD8 with a file in folder
`CD<id>`. Either changes a slot's backing file without a power cycle.
Neither survives a firmware restart, both swap the file under whatever Linux
has mounted there, and their behaviour under Linux is unexamined.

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
| B two SCSI IDs | system set, whole image | second image on the card, two free IDs | not by Linux; Mac OS writes the HFS volumes of every shown slot at boot | old slot boots, because the written slot is hidden first (shown in QEMU only) | other slot bootable; switch by PRAM | next restart | **recommended** |
| C A/B parts in one image | system set | new layout, re-image | boot volume only | prefs may be torn | old parts, chosen in Penguin | next restart | not chosen |
| D Toolbox new file | whole image | free card space, firmware v2026.04.27 or later | no | an empty or short file under the image's name, and lost card space; send again under the same name | old file still there, but needs an ini rewrite | after BlueSCSI power cycle | only to add a slot file |
| E Toolbox + run-time switch | whole image | as D | depends on the ID | unknown | unknown | at once, until power-up | not used |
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
  root partition, or the updater has to unmount them first. This holds for
  a hidden slot too: Linux still sees its partitions.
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

### The slot mark

A slot is **shown** when the driver count in block 0 of its disk
(`sbDrvrCount`, bytes 16 and 17) is what the image was built with, and
**hidden** when it is zero. The ROM does not boot a hidden slot, Mac OS does
not mount or write it, and the Startup Disk code refuses it. Linux sees its
partitions as before. The count is 1 on the Quadra images looked at, so no
copy of the old value has to survive a power cut. Rules:

- The updater hides a slot before the first write to it: block 0 with the
  count at zero, then sync.
- It shows the slot again as the **last** step, after everything else is
  written and read back: block 0 with the true count, then a read-back.
- A slot whose trial failed is hidden again by the old slot at its next
  boot. It is written again before it is tried again.
- So every shown slot is the committed one, the fallback, or a slot on its
  trial. A ROM that picks a disk by itself can reach nothing else.

The mark takes the place of a "writing" note on the running root. Such a
note could be lost for 30 s after it was made (ext2 without a journal, see
[disk-boot.md](disk-boot.md)), and Mac OS and the ROM would not read it
anyway. The mark is one 512-byte block on the slot it describes.

Shown in QEMU with the Quadra ROM only. It has to be tried with each real
Mac's ROM before anything relies on it.

### The slot record

PRAM tells the ROM where to start, but PRAM can change without the updater
(battery, zap). So the committed slot is also written on the disks. Each
root holds a small root-owned file, working name
`/var/lib/copland-update/current`, with the root label of the committed
slot and a counter that goes up by one at each commit. A system set does not
replace this file and it is not copied as machine state. A root without the
file counts as naming itself with counter 0.

At boot, rcS reads the record in its own root and, mounted read-only, in the
root of every other shown slot. The record with the highest counter names
the committed slot; on a tie its own record counts.

- **The running slot is the committed one.** If PRAM does not name its SCSI
  ID, rcS writes PRAM. Nothing else happens.
- **It is not.** Then this boot is a trial, or the ROM came here by itself,
  or a person chose this slot by hand. If the committed slot is present and
  shown, rcS writes PRAM to its ID and waits for `copland-update commit`.
  If none comes within the deadline, it restarts and the ROM boots the
  committed slot.

One rule covers the trial of a new build and a PRAM that was reset. It also
means that a person who chooses the fallback by hand has to commit it within
the deadline, at the Mac or over SSH, or the Mac goes back.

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
3. Hide the slot (the slot mark) and sync.
4. Kernel: put it on the other slot's Linux Boot, as described below.
5. Root: `e2fsck -p`, mount the other slot's root, replace the system
   files, remove what the old manifest had and the new one lacks, copy the
   machine state across, write the build ID and, from trial-boot stage 2
   on, the slot record, unmount.
6. Drop the page cache and read both back from the disk. Compare the kernel
   file and each system file with the manifest.
7. Show the slot: write block 0 with its true driver count and read it
   back.

The download and the write happen one after the other, so the bulk
transfer and the disk write do not compete for the SCSI bus.

**The kernel on the other slot.** Unless the slot was already hidden when
the Mac started, Mac OS mounted that Linux Boot volume in this same boot and
did not unmount it, and its "clean" flag proves nothing. Two ways to write
the kernel; a QEMU test decides:

- *As a partition image.* `make-hda.sh` already builds the 16 MB Linux Boot
  volume. Ship it whole and write it over partition 4 with `dd`. Linux then
  never allocates on HFS, and the old state of the volume does not matter.
  The volume must be built with that slot's name ("Linux Boot <hex>"). Open:
  whether Penguin's alias, which also stores the volume's creation date and
  the kernel's file number, still finds the kernel. The set grows by the
  6.5 MB `initrd.gz` unless that file goes.
- *As a file.* Mount the partition, overwrite `vmlinux` in place, unmount,
  then run `hfsclean -d` on it. The volume is then marked dirty and Mac OS
  runs its own check (MountCheck) at the next mount; `macbox-run` does the
  same for MacBox volumes. `hfsclean` must be given the partition
  (`/dev/sdX4`), not the disk: given the disk it flips every Apple_HFS
  partition, partition 3 included. Not tried with the real ROM:
  [macbox-robustness.md](macbox-robustness.md) names two bugs in the ROM's
  handling of a dirty volume that macbox patches and a real Mac does not.

The partition image is preferred if the alias test passes.

### Switching and falling back

Step by step, each stage usable on its own:

1. **Manual.** The updater sets the startup ID with a root-only startup
   command (see "Order of work", step 4) and restarts. If the new slot is
   bad, a person at the Mac goes back: hold Shift while Mac OS starts, or
   cancel Penguin's 3-second countdown, then choose the other disk in Mac
   OS's Startup Disk control panel and restart. The clean `system.dsk` has
   an empty Control Panels folder, so the panel has to be put on the boot
   volume first. At this stage PRAM is the only record: after a PRAM reset
   the ROM may start either slot and nothing corrects it.
2. **Trial boot.** The slot record comes in here. Before it shows the new
   slot, the updater writes that slot's record: the label and counter of
   the committed slot, which is the one it runs from, and a `trial` line.
   The new slot's rcS finds that the record does not name it. By the rule
   in "The slot record" it writes PRAM back to the old slot and waits for
   `copland-update commit`. The push command sends the commit once it can
   log in over SSH. If no commit comes within the deadline (say ten
   minutes), the Mac restarts and the ROM boots the old slot. `panic=30`
   on the command line makes a panic restart too. When the old slot comes
   up and finds a shown slot whose record still has the `trial` line, that
   trial failed, and it hides the slot.
3. **Trial boot from the launcher.** Stage 2 does nothing for a kernel that
   never reaches rcS, because PRAM still names the new slot. The `Boot
   Linux` launcher runs under Mac OS before Penguin and is this
   repository's own code, so it can write PRAM back earlier. It can only
   read HFS, and the slot record is on ext2, which Mac OS ignores. So it
   gets its own sign: while the new slot is still hidden, Linux on the old
   slot creates a marker file on the new slot's Linux Boot volume that
   holds the old slot's SCSI ID. The launcher, on finding the marker,
   deletes it, calls FlushVol, writes PRAM to the old slot's ID, and only
   then starts Penguin. Any restart of a failed trial then returns to the
   old slot. Linux needs no HFS write at commit. The PRAM write uses the
   Mac's Start Manager and is not in the repository in any form today. A
   whole-image update replaces the launcher too, so there the code that
   falls back is itself part of what is on trial.

**Commit**, in this order: write the record in the own root, with the own
label, a counter one above the highest one found on any shown slot, and no
`trial` line (new file, fsync, rename, fsync of the folder); then write
PRAM to the own ID. Nothing has to be
removed afterwards, so nothing can be left behind that asks for a rollback.
A power cut before the record is durable leaves the old slot committed and
PRAM on the old slot; the old slot hides the new one as a failed trial and
the push command starts again. A power cut after it also leaves PRAM on the
old slot. The old slot boots, finds the higher counter in the new slot's
root, and by the rule above returns to the new slot after the deadline.

What is and is not automatic, with stage 3 in place:

| failure of the new slot | what happens |
|---|---|
| userland comes up without network or SSH | deadline passes, restart, old slot |
| kernel panics | restart after 30 s (if restart works on that Mac), old slot |
| kernel or `/init` hangs without a panic | **nothing**, until a person presses the power or restart key; then old slot |
| ROM cannot boot the slot | with a driver count of zero the Quadra ROM in QEMU booted the other ID. Other damage to the map or driver is not tested |
| Mac OS on the new slot does not reach the launcher (only a whole-image update changes that volume) | PRAM still names the new slot. A person zaps PRAM, after which the ROM may pick either shown slot, or the card comes out |

### Whole image

The same slots carry it. The compressed image is fetched to the staging
folder and checked. Then:

1. Hide the slot: write block 0 **of the new image** with its driver count
   set to zero, and sync.
2. Decompress the image onto the other slot's disk from block 1 to the
   end.
3. Let Linux re-read the partition map, drop the page cache, read blocks 1
   to the end back and compare them with the image.
4. Copy the machine state and the slot record into the new root. This
   changes the root partition, so it comes after the compare.
5. Show the slot: write block 0 as the image has it and read it back.

Then switch as above. The updater refuses an image whose root label equals
the running slot's, or one that is larger than the slot file.

A power cut anywhere before step 5 leaves the slot hidden, and the good
slot boots without a dialog. While a slot is hidden, nothing but the updater
writes it (0 sectors in the QEMU run), so an interrupted compare can be run
again after the restart. That ends when the slot has been shown and any
system has booted: Mac OS has then written its HFS volumes, and the disk no
longer matches the image bit for bit.

How to compare is open until the first milestone has numbers (see "Transfer
times"). A SHA-256 over the whole slot is probably the slowest way.
Candidates: `gunzip -c` of the staged file into `cmp` against the disk,
which needs no hash because the staged file is already authenticated; or
one SHA-256 per partition in the manifest, so that a partition that did not
change is neither written nor read.

### Adding a slot file through Toolbox

A new slot file (a third image, or the first second one on a machine whose
card cannot come out) is the only job for the Toolbox commands. The path is
long, has no resume, and comes last in the order of work. The file has its
image name from the first byte on, so the firmware acts on whatever is on
the card at its next start. That start does not need a power cut: the
firmware's watchdog reboots it after a 30 s hang. Rules for the client:

- **Firmware v2026.04.27 or later**, probed as described under "What the
  stock firmware offers". Stop if the probe fails.
- **A new SCSI ID.** Not the startup ID and not an ID that has an image.
- **Send the image hidden**, with the driver count in block 0 at zero. A
  short file that a firmware start attaches then has a partition map, but
  the ROM and Mac OS should ignore it. The slot is shown later by a block
  write, when the whole file is attached and checked. Not tested.
- **Leave a note first.** Before `SEND_FILE_PREP`, write "upload in
  progress: file, ID" to the running root and fsync it. After a power cut
  the updater then knows what it left on the card.
- **Working directory.** Set it to `/` at the start of each session and
  confirm it with `GET_WORKING_DIR`. Reset it with a one-byte NUL path when
  the session ends or fails. At boot the helper resets it too if its note
  exists.
- **Send with the block count in CDB byte 6**, never with the old length
  form.
- **Check before hashing.** Take the file's index and size from
  `LIST_FILES` after the send. Stop if the size differs, or if the index is
  32 or more: Linux cannot address that file with `GET_FILE`. The index
  counts every entry of the card root, folders included, except dot-files.
  Then read back with `GET_FILE` and hash. The other way round the limit is
  a kernel patch that sets `no_scsi2_lun_in_cdb` on the two Mac SCSI hosts.
- **Retry under the same file name**, never under a second name for the
  same ID. A leftover normally comes first in directory order, wins the ID,
  and cannot be deleted. An empty leftover is always safe to send again,
  because the firmware has closed it. A leftover with content that a
  firmware start has attached may be sent again only while nothing has that
  ID mounted or writes to it; afterwards cut the BlueSCSI's power before
  the ID is used.
- **Finish** by cutting power to the BlueSCSI, so the firmware scans the
  file.
- **Never** send 0x1B with LoEj or 0xD8 to a slot's SCSI ID.

What an interrupted send leaves behind:

| event | on the card | at the next firmware start |
|---|---|---|
| power cut between PREP and END | the name with length 0. The clusters already written are lost card space, and nothing can free them remotely | the file is refused as empty, but its ID stays enabled with no file behind it. The ID shows a not-ready disk until a send has succeeded and the firmware has started again. Other files for that ID are skipped |
| send aborted and the file closed (another PREP, a `GET_FILE` at offset 0, a write error) | the name with the length written so far | a short disk is attached. Sent hidden, the ROM and Mac OS should ignore it. What they do with a short disk that is not hidden is not tested |

### In place, for a single image

Mechanism A is the same helper pointed at its own slot. It is the first
thing to build because it needs no second image, and it is what a
single-image machine keeps. Differences:

- The old kernel is copied to a second file on Linux Boot before `vmlinux`
  is overwritten. On today's Quadra image that needs the rescue
  `initrd.gz` removed, or new images built with `BOOT_MB=32`.
- The kernel is written as a file by Linux's HFS code, on a volume Mac OS
  mounted in this boot and did not unmount. `hfsclean -d` on the partition
  afterwards makes Mac OS check the volume at the next start. The running
  slot cannot be hidden, so nothing protects this write.
- The root's files are replaced one by one (write beside, then rename). The
  staged tree stays until the install is recorded complete, so a boot that
  finds "installing" can run it again.
- There is no previous root to return to.

## Integrity and authenticity

**Integrity.** SHA-256 at three points: the bundle after download, each
component before it is written, and what was written, read back from the
disk after the page cache is dropped. For a system set the read-back is by
file, against the manifest. For a whole image it may be a compare against
the authenticated staged file instead of a hash (see "Whole image"). A raw
compare of HFS partitions works only while the slot is hidden.
`sha256sum` speed on a real 68k Mac is not measured. The only figure is
from QEMU, not a Mac: BusyBox `md5sum` of 224 MB, read from the disk, took
303 s of guest time, which is 0.74 MB/s.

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
| hiding the slot | block 0 of the other slot | old slot boots; the other slot is hidden or as it was; the updater starts again |
| kernel or root write | the other slot only, which is hidden | old slot boots, with no dialog from Mac OS (shown in QEMU only); the other slot is still hidden and is written again from the start |
| read-back | nothing | old slot boots; the other slot is still hidden and unchanged; check again |
| showing the slot | block 0 of the other slot | old slot boots. The other slot is hidden, or shown and complete. Stage 1: the push command repeats the switch. From stage 2: the old slot hides a shown slot that still has its `trial` line, and the push command starts again |
| PRAM write | normally one byte (the first three of the four stay `ff ff ff`) | old or new slot. New: the trial runs. Old: as in the row above. The startup command's read-back never ran; from stage 2 rcS checks PRAM against the slot record at boot |
| trial boot, before commit | nothing essential | stage 2 or 3: old slot, which hides the new one. Stage 1: new slot again |
| commit | the record in the new root, then PRAM | record not yet durable: old slot, still the committed one. Record durable, PRAM not yet written: old slot once more, which finds the higher counter and returns to the new slot after the deadline. Both written: new slot |
| any time: PRAM reset (flat battery, zap) | PRAM, by the ROM | the ROM starts a shown slot of its choice (ID 0 in QEMU). From stage 2 on, a slot that is not the committed one points PRAM back and restarts after the deadline. On the Quadra the reset also means 24-bit addressing: Penguin waits at a dialog for a person |

The rows from "hiding" to "showing" rest on the slot mark, which is shown in
QEMU with the Quadra ROM only.

In place (A):

| power lost during | after the next power-on |
|---|---|
| download, staging, check | unchanged system |
| copy of the old kernel | unchanged system; Mac OS may check the Linux Boot volume |
| overwrite of `vmlinux` | **Linux does not start.** At the Mac: open Penguin, choose the saved old kernel. If the HFS volume itself is damaged, Mac OS may stop at the "initialize this disk?" dialog (seen in QEMU for a zeroed volume start); Cancel there, and if Penguin cannot be reached the card comes out |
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
A whole Quadra image writes 1,159 MB and reads it back. For the disk I/O
alone, at an assumed 1 MB/s that is 19 minutes each way, at 0.5 MB/s
39 minutes.

**Those figures leave out the CPU work, which will probably dominate.** The
write goes through `gunzip`, and the read-back through a hash or a compare.
The one figure there is already rules out 1 MB/s for a hashed read-back:
`md5sum` with the read ran at 0.74 MB/s (224 MB in 303 s) in QEMU at
`-icount 6`, about 15.6 MIPS, which is Quadra class.
[performance-030.md](performance-030.md) puts a 16 MHz 68030 at 2 to
4 MIPS. At that MD5 pace a Quadra image takes about 26 minutes to read back.
SHA-256 costs more per byte; how much on a 68k is not measured. As an
estimate, not a measurement: an hour or more for a SHA-256 read-back of the
Quadra image, and several hours for the IIcx image on a 16 MHz 68030.

So the first milestone times `sha256sum` and `gunzip -c` over a fixed
64 MB, and the whole-image read-back may use `cmp` or per-partition hashes
(see "Whole image"). Writing only the partitions that changed is the
obvious saving.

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
   Penguin), and choose the other slot in Startup Disk. From trial-boot
   stage 2 on, commit that slot within the deadline, or it restarts into
   the committed one. A hidden slot cannot be chosen this way. In place:
   choose the saved old kernel in Penguin.
3. Zap the PRAM so the ROM picks a startup disk itself. It may pick either
   shown slot; in QEMU the Quadra ROM took ID 0. This also resets 32-bit
   addressing and the monitor depth, which the boot needs, so it is a last
   resort.
4. Take out the SD card.

Step 4 is the only one left when Mac OS on both slots fails, when the card's
Wi-Fi settings are wrong, or when the BlueSCSI itself does not start.

## Order of work

1. **Kernel push in place, with measurements** (the first milestone,
   below).
2. **Root tree as a build output.** Split the root step of `make-hda.sh`
   so that it can write the tree and its file list; record the build
   options and a build ID in the image.
3. **System set in place.** The helper, the manifest, staging, the file
   classes, detached run and status, `push-update.sh`.
4. **Two slots, manual switch.** The IIcx volume name, `S48volumes`,
   padded slot files, the slot mark, apply to the other slot,
   machine-state copy. A root-only command for the startup ID, for example
   `copland-update startup get|set ID`, built from `startup_map()` and
   `startup_pram()` with the checks the panel's helper makes: one SCSI
   bus, a driver on the disk, one blessed System Folder, the `NuMc`
   signature, a full read-back, a rollback. rcS and the detached helper
   must both be able to call it. The panel's `nopass` rule stays as it is.
   Before this is used on a Mac:
   - in QEMU, as kept tests: the torn-write and slot-mark runs of "Two
     Copland disks on one bus";
   - in QEMU: whether Penguin finds its kernel after Linux Boot was
     replaced by a partition image;
   - in QEMU: twenty boots of one slot, then a boot of the other, to see
     whether Mac OS's writes at each boot harm the fallback;
   - on each real Mac: the PRAM write, and the slot mark with that Mac's
     ROM.
5. **Trial boot.** The slot record, the rule in rcS, commit and deadline,
   `panic=30`; then the marker and the PRAM write-back in the launcher.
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
  `vmlinux` in place; unmount; run `hfsclean -d` on the partition
  (`/dev/sdX4`, not the disk); read back and compare; restart.
- First in QEMU with the real ROM, on a copy of the same image, to learn
  whether Penguin starts the overwritten file, whether it minds a missing
  `initrd.gz`, and whether Mac OS mounts the volume that was marked dirty.
  Then on the Quadra.
- Record under `out/` and copy into this page: download rate through SSH
  and through plain HTTP; `sha256sum` time for the kernel; HFS write and
  read-back time; whether `reboot` restarts the real Quadra; whether Wi-Fi
  is back without a power cycle; `uname -v` before and after.
- Also record, over a fixed 64 MB so that the figures scale to a whole
  image: a plain read from the disk (`dd` to `/dev/null`), the same read
  through `sha256sum`, and `gunzip -c` of a gzipped 64 MB piece of the
  image. The kernel alone is too small to tell.

Done when the Quadra runs a kernel that was never on the card while the
card was in a reader.

## Risks

- **The PRAM write has never run on a real Mac.** The record format
  (`ff ff ff`, then 0xdf minus the ID) is described in the code as the
  Quadra ROM's default. The IIcx and LC II may differ.
- **The slot mark is shown in QEMU with the Quadra ROM only.** If a real
  ROM or the Apple driver treats a zero driver count differently, a
  half-written slot can stop the good one at a dialog, and the Mac is off
  the network until a person presses Return.
- **PRAM can be lost.** A flat battery makes every power-off a PRAM reset.
  The slot record corrects the startup ID only once Linux runs, and on the
  Quadra a reset PRAM means 24-bit addressing and a dialog first.
- **The fallback is written by Mac OS at every boot.** Its two HFS volumes
  are mounted and never unmounted. Whether that harms it over many boots is
  not tested. Hiding the fallback after a commit would stop it, at the
  price of the keyboard route back (open question 12).
- **Restart from Linux is unproven on hardware.** Trial boot depends on it.
- **Linux's HFS write path is little used.** Writing the other slot limits
  the damage to that slot, and a partition image avoids the path there
  altogether; in place it is the boot volume.
- **Penguin's alias** after an in-place overwrite, and after a partition
  image, is untested. The flag of Linux Boot after a Penguin boot was
  "clean" in the QEMU runs; on a real Mac it is not looked at yet.
- **Sustained SCSI traffic.** The recorded PDMA timeout hit exactly the two
  DaynaPORT commands the Wi-Fi driver uses. A long download followed by a
  long write is the heaviest load this bus has seen.
- **Whole-image times may be long.** At an assumed 0.5 MB/s a Quadra image
  takes about 80 minutes of disk I/O to write and read back. Unpacking and
  hashing come on top and may take longer than the I/O. Nobody has measured
  either.
- **State splits between slots.** A user's files stay on the slot they were
  made on until a shared data disk exists.
- **Two images on one bus.** Mac OS mounts four HFS volumes with repeated
  names; only the Quadra build's unique suffix has been designed for that.
- **The Toolbox path can leave things on the card that nothing removes
  remotely:** an empty or short image file, lost clusters, a working
  directory that points at the card root. See "Adding a slot file through
  Toolbox".
- **Security.** No signatures; a `nopass` helper is root for any
  administrator process; HTTP pull is safe only with the digest from SSH.
- **Wi-Fi settings are outside the update.** Lost credentials cut the Mac
  off, and rewriting `bluescsi.ini` remotely is not atomic.
- **The PowerBook Duo is not a supported machine yet.**
  [hardware-support.md](hardware-support.md) rates the Duos "unknown", from
  the source only. `CONFIG_ADB_PMU` is now built, but PRAM access and
  restart through the PMU have never run on a Duo.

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
6. Which firmware release is on each board? The Toolbox path needs
   v2026.04.27 or later for `SET_WORKING_DIR`.
7. Should `BOOT_MB` become 32 so two kernels and the rescue `initrd.gz`
   fit, or should the unused `initrd.gz` go?
8. May the default command line gain `panic=30`?
9. Does the owner's System 7.5.3 install have the Startup Disk control
   panel to put on the boot volume?
10. Can the Mac reach the build machine directly on the Wi-Fi network, for
    the HTTP fetch?
11. Which Duo, and is supporting it (PMU, PRAM, restart) part of this
    work?
12. After a commit, should the fallback slot stay shown or be hidden?
    Shown (assumed here): a person can choose it in Mac OS's Startup Disk,
    but Mac OS writes its HFS volumes at every boot. Hidden: nothing writes
    it and the ROM can only start the committed slot, but going back needs
    a running Linux.
13. Is the PRAM battery good in each test Mac? With a flat one the ROM
    picks the startup disk after every power-off.

## Not planned: receiving files in the firmware

A receiver inside the BlueSCSI firmware could take an image over Wi-Fi
while the Mac is switched on but will not boot, which is the one case this
design cannot cover. The stock firmware cannot do that: it has no IP stack of its
own and only passes raw Ethernet frames between the radio and the SCSI bus.
Adding one means a firmware fork to build and maintain. The owner has
decided against custom firmware for now, so this is out of scope.
