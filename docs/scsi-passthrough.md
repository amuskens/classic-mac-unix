# SCSI passthrough to a Mac (scanners and the like)

Status: written and host-tested. Not yet run with a real scanner. The
checks that refuse disks and the DaynaPort have been run only as host tests
(section 6).

A Mac in a MacBox can be given one or more real SCSI devices, such as a
scanner, a SCSI printer, or another device that answers as a processor.
Mac OS sees each one at its own SCSI ID. The device's own Mac driver
(a TWAIN or Photoshop plug-in, DeskScan, a Chooser driver) talks to it through
the old SCSI Manager, as on a real Mac.

## 1. Setting it up

### In MacBox Settings (an application's private MacBox)

Select the application in Linux Finder and choose File > MacBox Settings.
The **SCSI device** menu lists the devices Linux sees that may be given
(section 2), as "VENDOR MODEL (ID n)". Choose one and click Save. The
choice takes effect the next time the application starts. The Mac sees the
device at its real SCSI ID (a device at ID 7 or above is moved to ID 6).

- The choice is kept by SCSI address (host:channel:target:LUN) in
  `/var/lib/macbox-settings/UID-KEY-scanner`, not by `/dev/sgN`, so it
  survives `sg` renumbering. At each launch, `desk box-scanner UID KEY`
  finds the device's current node, and `macbox-local` or `macbox-app` pass
  it to macbox as `--scsiN /dev/sgM`.
- A scanner that is off is shown as "SCSI ID n (not connected)" and the
  choice is kept. That launch gets no scanner, and the launcher's log says so.
- The row is dimmed with **Use main Mac**: those applications use the main
  Mac's devices. **Use Defaults** chooses None.
- Only one Mac can hold a scanner at a time. If two Macs are given the same
  one, the one that starts second runs without it (section 2).
- `macbox-app` does not give the scanner to the cold boot that takes an
  application's shared snapshot. Only the user's own launch gets it.

`make -C desktop test` checks the list (`test_scanners`, a made-up `/sys`
with a disk, a CD, the DaynaPort, a tape, a ScanJet and a scanner) and the
row (`test_boxsettings`, screenshot `box-07-scanner.ppm`).

### For the main Mac, or by hand

In `/etc/macbox/prefs` (owned by root), give the Mac's SCSI ID the
device's Linux SCSI generic node:

```
scsi4 /dev/sg1
```

To find the right node, run `cat /sys/class/scsi_generic/sg*/device/model`
or check `dmesg` for `Attached scsi generic sg1 type 6`. Use IDs 0 to 6.
ID 7 is the Mac. The Mac ID does not have to match the device's real ID.

At startup macbox logs what it gave:

```
macbox: scsi: Mac SCSI ID 4 = /dev/sg1, host 0 target 4 LUN 0, type 6, "EPSON    Perfection636   "
```

It also logs what it refused, and that ID stays empty:

```
macbox: scsi: REFUSING scsi4 /dev/sg0: it is a disk or CD drive (give the Mac a disk with "disk" instead); Mac SCSI ID 4 stays empty
```

Linux numbers the `sg` nodes in the order it finds the devices. If the
scanner is off at boot, `/dev/sg1` may be a different device. The checks
in section 2 then refuse it if it is a disk or the DaynaPort. If it is
another device of an allowed type, it is given. Switch the scanner on
before Linux starts, or check the log.

## 2. What may be given

Only targets whose INQUIRY data says they hold no one's files
(`scsi_pass_problem` in `macbox/basilisk/scsi_pass.h`):

| Device type | Given? | Why |
|---|---|---|
| 6 scanner, 3 processor, 2 printer, 9 communications | yes | HP ScanJets and several other scanners answer as processors |
| 0 disk, 4 WORM, 5 CD-ROM, 7 optical | **no** | Raw commands would get round the disk checks in [sandbox.md](sandbox.md) section 2.7. A BlueSCSI emulates these types, and its vendor ("toolbox") commands reach files on its SD card |
| 1 tape, 8 changer | **no** | A BlueSCSI can emulate a tape. These devices hold data |
| DaynaPort (vendor `Dayna`, a processor) | **no** | `bluescsi-wifi` drives it ([networking.md](networking.md)) |
| a device at that address that is not connected (peripheral qualifier ≠ 0), or any other type | **no** | |

The pref must name `/dev/sgN` exactly. macbox opens it with `O_NOFOLLOW`,
checks that it is a character device with the `sg` major number (21),
and sends its own INQUIRY before it decides. The open uses `O_EXCL`, so
two Macs given the same scanner cannot both have it: the second one logs
`another program or Mac has it open`.

## 3. How it works

- Basilisk's `scsi.cpp` already runs the old SCSI Manager calls
  (`_SCSIDispatch` selectors 0 to 14). It collects each TIB into a
  scatter/gather table, and `SCSIComplete` runs the whole command.
  The System's own SCSI Manager is patched out (`rsrc_patches.cpp`).
- `scsi_macbox.cpp` replaces `scsi_dummy.cpp`. It sends the command
  with one `SG_IO`. Mac addresses are macbox's own addresses, so the
  table goes to the kernel as an iovec with no copying.
- **Sense data.** After a CHECK CONDITION, Linux fetches the sense data
  itself, and that clears it in the device. macbox keeps it, and answers the
  Mac's next `REQUEST SENSE` from it. Any other command throws it away.
- **Time limit.** The Mac's `SCSIComplete` limit (in ticks) is raised to
  at least 30 s, because a scanner holds a READ while its head moves. It
  is capped at 10 minutes. The Mac stops while a command runs, as it does
  with blind transfers on a real Mac.
- **LUNs.** One `sg` node is one LUN. A command for LUN 0 or for the
  node's own LUN goes to it, and any other LUN gets "no device".

## 4. Sandbox

- **Landlock:** a rule for each `/dev/sgN` that a `scsiN` pref names
  (read, write, ioctl). The rule is made before `InitAll`, and
  `SCSIInit` opens the devices as root inside it.
- **seccomp:** `SG_IO` is allowed only when argument 0 is one of the
  descriptors `SCSIInit` opened (`MacboxScsiFds`). Mac code can `dup2`
  a disk's descriptor onto that number. That gains nothing: after the
  drop, macbox has no `CAP_SYS_RAWIO`, so the kernel allows only its
  short list of safe commands on a block device, and refuses `SG_IO` on a
  partition entirely.
- The descriptors are close-on-exec. The Linux Terminal's helper is forked
  before `InitAll`, so neither it nor its shells ever hold them.

## 5. Not done

- **SCSI Manager 4.3** (`_SCSIAtomic`, `SCSIAction`) is not emulated.
  Drivers that need it and cannot fall back to the old calls find no
  devices. Most scanner drivers from System 7 days use the old calls.
- No disconnect or reselect, and no asynchronous commands. Each command runs
  to the end while the Mac waits.
- **Large transfers.** One command is limited by the Linux host adapter
  (`max_sectors` of `mac_scsi` or `esp`). A single READ larger than that
  fails with `scCommErr`. Scanners usually read in blocks of 64 KB or less.
  This has not been measured.
- Long scans are untested on both buses. The Quadra's ESP pseudo-DMA still
  has an open timeout issue ([known-issues.md](known-issues.md)), and the
  IIcx's 5380 is polled.
- The main Mac has no SCSI device setting in a panel yet: use the pref.

## 6. Tests

- `make -C macbox/basilisk host-test` runs `test_scsi_pass`. It checks
  which device types and vendors are given or refused, the time limit,
  the `REQUEST SENSE` reply and the accepted pref paths.
- **Not tested:** a real scanner on the Quadra 610 or the IIcx. QEMU
  `q800` emulates only disks and CD-ROMs, so on QEMU only the refusal path
  can be tried, by giving a Mac the `sg` node of a disk.
