# copland-update: network updates on the Mac

Status 2026-12-30: implemented and tested in QEMU q800 with two Copland
disks on one SCSI bus and a local HTTP server (see "Tested"). **No real
Mac has run it.** The repository side is in [update-repo.md](update-repo.md);
the reasons behind the two slots, the slot mark and the slot record are in
[wifi-update.md](wifi-update.md).

`copland-update` fetches the newest system set (kernel plus root tree) of
its channel from a signed repository, checks it, and writes it to the
*other* Copland disk on the SCSI bus. It never writes the disk it runs
from. The next start is a trial: unless an administrator commits the new
slot, the Mac restarts into the old one.

## Before it can be used

- **An image that pins a repository.** Keys, URL, channel and CPU profile
  are fixed when the image is built. Nothing is trusted on first use, and
  the network cannot change them (the files are in the *identity* class,
  which a system set never carries).

  ```sh
  UPDATE_KEYS=~/copland-keys/pinned.keys UPDATE_REPO=https://www.example.org/copland \
  UPDATE_CHANNEL=quadra UPDATE_PROFILE=quadra scripts/make-hda.sh out/HD00_512.hda

  scripts/make-universal.sh --stamp 2 --update-keys ~/copland-keys/pinned.keys \
      --update-repo https://www.example.org/copland --update-channel iicx
  ```

  `make-universal.sh` sets the profile to `portable`. `UPDATE_DEADLINE`
  (seconds, default 600) sets how long a trial waits for a commit. The
  files land in `/etc/copland-update/` (`keys`, `repo`, `channel`,
  `profile`, `conf`). `make-hda.sh` refuses a keyring that is not one, or
  that holds a secret key.
- **Two slots.** Two images from two separate `make-hda.sh` or
  `make-universal.sh` runs, on two SCSI IDs, for example `HD00_512.hda` and
  `HD30_512.hda` on one SD card. Separate runs give them different root
  labels; a copy of one file under a second name does not work and is
  refused. Both images must be the same size or the second one larger than
  what will be written to it: a slot file cannot grow.
- **Root.** Every command except `status` needs root: `doas copland-update
  ...` asks for the administrator's password. There is no `nopass` rule.

## Commands

| command | what it does |
|---|---|
| `copland-update status` | this slot and its system number, the other slot (shown or hidden), the startup SCSI ID in PRAM, the repository, the last result |
| `copland-update check` | fetches `index.sig` and `index` of the channel, has `copland-sig accept` check them, and says whether a newer system set is on offer |
| `copland-update fetch` | `check`, then downloads the manifest and the parts into `/var/lib/copland-update/stage` on the root, with resume, and checks each SHA-256 |
| `copland-update install` | `fetch`, then writes the other slot, reads it back, shows it and points PRAM at it. `--slot sdX` picks the slot when there are several, `--no-switch` leaves PRAM alone, `--reboot` restarts at the end, `--background` detaches from the terminal (an SSH session may drop): follow it in `/var/log/copland-update.log` or with `status` |
| `copland-update commit` | keeps the slot that runs now (the end of a trial) |
| `copland-update startup [ID]` | reads or sets the startup SCSI ID in PRAM, with the Startup Disk panel's checks |

`copland-update boot` runs from `/etc/init.d/S03update` at every start.

A typical update, at the Mac or over SSH:

```sh
doas copland-update check
doas copland-update install --background
copland-update status                 # until it says "restart to try it"
doas reboot
# after the new slot is up:
doas copland-update commit
```

## What install does

1. Checks the staged parts again (they sat on the disk since the download),
   unpacks the file list and refuses one with an absolute path, a `..` or a
   file an update must never replace.
2. **Hides the other slot**: its driver count in block 0 goes to zero
   (`copland-slot hide`). The ROM and Mac OS leave a hidden disk alone; a
   power cut from here on leaves the good slot bootable without an
   "initialize this disk?" dialog (shown in QEMU with the Quadra ROM only,
   [wifi-update.md](wifi-update.md)).
3. **Kernel**: clears the other slot's Linux Boot dirty flag with
   `hfsclean` so Linux can mount it read-write, then overwrites `vmlinux` in
   place (so the file keeps its number, which Penguin's alias stores),
   unmounts, and marks the volume for Mac OS to check (`hfsclean -d`; `conf`
   line `hfs-dirty 0` turns that off).
   This follows `macbox-prepare-disk`: `hfsclean` changes a flag and does
   not repair HFS damage. A failed trial can leave the flag dirty even
   after a successful write; the next install must clear it again.
4. **Root**: `e2fsck -p`, mount, unpack the root tree, remove what the
   previous system set's file list had and the new one lacks (nothing, on a
   root that never had an update), copy the machine's own state from the
   running slot (`passwd`, `shadow`, `group`, `autologin`, `localtime`,
   `hostname`, `hosts`, printers, `/etc/remote` with the SSH host key,
   `/etc/bluescsi-wifi` with the Wi-Fi passwords, MacBox settings; not
   `/home` and not snapshots, which stay per slot), and write the slot's new
   file list, its system number and its slot record (`trial`).
   The slot's identity (`/etc/boot-cmdline`, `/etc/copland/card`,
   `/etc/copland-update/`) and the owner-made files (`/etc/macbox/ROM`,
   the MacBox base disks and the rest of the *local* class) stay as they
   are on that slot.
5. **Read-back** after dropping the page cache: the kernel's SHA-256 and
   every file's SHA-256 against the file list.
6. **Shows the slot** again with this disk's driver count and reads block 0
   back, then sets PRAM to its SCSI ID.

The download and the writing happen one after the other, so the transfer
and the disk writes do not compete for the one SCSI bus that also carries
the Wi-Fi.

## Trial boot

Each root holds a slot record, `/var/lib/copland-update/current`:

```
copland-slot-record 1
committed Copland-0123456789abcdef
counter 3
trial
```

A root without one names itself with counter 0. At every start S03update
reads its own record and, mounted read-only, that of every other shown
slot. The record with the highest counter names the committed slot; on a
tie its own record counts.

- **This slot is the committed one**: PRAM is set to it if it names another
  disk, and any shown slot whose record still says `trial` failed its trial
  and is hidden again.
- **It is not** (a trial, a PRAM reset, or a slot chosen by hand): PRAM is
  set back to the committed slot at once, a notice goes to the console, and
  after the deadline the Mac restarts into the committed slot, unless
  `copland-update commit` runs first.

`commit` writes the record with this slot's label and a counter one above
the highest it found (new file, sync, rename, sync), then sets PRAM.

What is automatic and what is not:

| the new slot | what happens |
|---|---|
| comes up, nobody commits | restart after the deadline, old slot, which hides the new one |
| comes up without network | the same |
| kernel panics | restart only with `panic=SECS` on the command line (`make-universal.sh --panic 30`), then old slot |
| kernel or `/init` hangs before rcS | **nothing**: PRAM still names the new slot. A person restarts with Shift held or zaps PRAM, or the card comes out. The design's stage 3, a marker that the Boot Linux launcher reads under Mac OS, is not built |

## Downloads on a slow link

The Wi-Fi link through the BlueSCSI can be slow and lossy (pings of 3 to
4 s were seen on a IIcx). Each part is fetched with BusyBox `wget -c`,
which continues a broken transfer with a `Range` request, up to 40
attempts with a back-off up to a minute (`conf` lines `tries N` and
`timeout SECONDS`). A part is accepted only when its size and SHA-256 match
the manifest; a part that is complete but wrong is fetched again once, then
the update stops. Index files are small and fetched whole, three times if
the signature does not match (a publish renames the two files one after
the other).

## Memory, disk and benchmarks

- Everything streams: `gunzip -c | tar -x`, `sha256sum`, `awk` over the
  file list. Nothing goes to `/tmp`. The largest program is BusyBox; the
  two helpers are static musl binaries of about 100 KB (`copland-sig`) and
  50 KB (`copland-slot`). No RAM figure from a real Mac exists yet; the
  QEMU run used a 32 MB q800.
- The staging folder needs the compressed set (about 10 MB for a Quadra
  set) plus 4 MB on the running root; the other slot's root needs 8 MB free.
- The heavy steps run under `nice`.
- It refuses to run while the overnight tests hold their lock
  (`/run/copland/overnight.lock`) or while `/run/copland/benchmark` exists,
  which a benchmark script can create. Benchmarks also should not run while
  an update writes the bus.

## Other changes

- `S48volumes` no longer mounts the HFS volumes of a disk that carries a
  `Copland-` root partition: the other slot is written by `copland-update`
  and must not be held open, not even read-only.
- `scripts/build-in-container.sh` builds `copland-sig` and `copland-slot`
  (static musl) into `/usr/sbin`.

## Tested

On 30 December 2026, `tools/update/qemu-test.py` passed all 30 checks
across five boots (QEMU q800, 32 MB, direct `-kernel` boot, the test script
selecting the root slot from PRAM). The inputs were the portable main
`6310bbf` build `p5da1101b`, with this branch's updater files overlaid.
The local HTTP server dropped connections every 4,000,000 bytes with no
added delay (`--drop-every 4000000 --delay 0`).

Covered: rejection of a damaged object without touching the other slot,
resumed download, install and read-back, preservation of machine state,
set-user-ID and slot identity, removal of obsolete files, an uncommitted
trial that restarts into the original slot, hiding the failed trial,
reinstalling it, committing the next trial, waiting past its deadline,
and rebooting into the committed slot with an up-to-date result.

The first run exposed a retry bug: an install deliberately marked Linux
Boot dirty for Mac OS, but the next install did not clear the flag before
mounting it. Linux mounted read-only and the retry failed. The client now
prepares that flag as `macbox-prepare-disk` does, and recognizes hfsclean's
successful-change exit status 10. The full five-boot rerun passed.

Host checks: the repository functional suite passes; `copland-sig` and
`copland-slot` build for m68k with static musl; the client and init script
pass `sh -n`, and image/build scripts pass `bash -n`.

Not tested: any real Mac (the PRAM write, the slot mark with a real ROM,
restart from Linux, Wi-Fi throughput, `sha256sum` and `gunzip` speed on a
68030, RAM use on a 16 MB machine), a full image build with the new
`UPDATE_*` options, the real Boot Linux and Penguin path after a kernel
overwrite, whole-image units and packages (not implemented on the Mac), a
Desktop control panel (not built).
