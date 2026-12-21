# One image for the Quadra 610, the IIcx and the PowerBook Duo 230

One build boots all three Macs. Each SD card gets its own copy, stamped
with its own names, and adapts itself to the Mac it boots on. A card can
move between the three Macs.

Status 2026-12-21: built and checked in QEMU q800 (the 68040 path), in
Snow as a 16 MB SE/30 (the 68030 and NCR 5380 path) and with host tests.
No real Mac has booted it yet. The Duo 230 has never run Copland; see
[duo-230.md](duo-230.md). Snow has no IIcx video card ROM here, so the
IIcx's NuBus video is untested.

## Build

```sh
scripts/build.sh                     # the portable profile (the default)
scripts/build-remote.sh              # only for SSH (--remote-key)
scripts/make-universal.sh --stamp 3 --remote-key ~/.ssh/copland_quadra_test.pub
```

This writes `out/universal-image/card-a/HD00_512.hda`, `card-b/…` and
`card-c/…`, and `out/universal-image/cards.txt` with each card's root
name, command line and SHA-256.

Copy each image to its SD card by the name of the SCSI ID you want:

| Mac | File on the SD card |
|---|---|
| Quadra 610 | `HD00_512.hda` (ID 0) |
| PowerBook Duo 230 | `HD00_512.hda` (ID 0, internal BlueSCSI) |
| IIcx | `HD30_512.hda` (ID 3), as in [iicx-test.md](iicx-test.md) |

The name of the file only sets the SCSI ID. The disk contents are the same.

Options of `make-universal.sh`:

| Option | Effect |
|---|---|
| `--cards a,b,q` or `--stamp N` | the cards to write (default one card, `a`) |
| `--overnight CONF` | installs the [overnight tests](overnight-tests.md) |
| `--remote-key PUB` | SSH as `mac` with this Ed25519 key ([remote-access.md](remote-access.md)) |
| `--panic SECS` | `panic=SECS`: after a kernel panic the Mac restarts instead of stopping |
| `--no-serial CARD` | leaves `console=ttyS0` off that card, for a Duo that hangs in the early boot ([duo-230.md](duo-230.md), "Serial port") |
| `--out DIR` | default `out/universal-image` |

The script needs the clean System 7.5.3 disks ([system753.md](system753.md);
`COPLAND_SYSTEM753` points at them if they are not in `out/system753`) and
Retro68 for the Boot Linux launcher. It stops if `out/` holds a 68040-only
build. It warns if the kernel lacks `CONFIG_ADB_PMU` or if
`images/quadra.rom` is missing.

## Provisioning the SD cards

One card per Mac. The cards of one build differ only in their names, so
any card works in any of the three Macs, but give each Mac its own card
and keep a note of which is which. Steps on the build Mac:

1. **Build.** In the main checkout (it has `images/` and `out/system753`):
   ```sh
   scripts/build.sh && scripts/build-remote.sh
   cp tools/overnight/overnight.conf.example out/overnight.conf
   # add push=<this Mac's LAN address>:8765 to out/overnight.conf to collect results live
   scripts/make-universal.sh --stamp 3 --overnight out/overnight.conf \
       --remote-key ~/.ssh/copland_quadra_test.pub
   ```
   Leave `--panic` off for the first night: a panic restart on the Duo
   goes through the PMU and may hang instead. Leave `--overnight` off for
   cards that should just boot to the desktop.
2. **Write each card.** Format each spare BlueSCSI's SD card as FAT32 or
   exFAT and copy the files below to its top level. Then check the copy
   against `cards.txt` and eject:
   ```sh
   cp out/universal-image/card-a/HD00_512.hda /Volumes/BLUESCSI/HD00_512.hda
   shasum -a 256 /Volumes/BLUESCSI/HD00_512.hda    # must match card a in cards.txt
   diskutil eject /Volumes/BLUESCSI
   ```

   | Mac | Card | Disk file | Wi-Fi file | `bluescsi.ini` `[SCSI]` |
   |---|---|---|---|---|
   | Quadra 610 | a | `HD00_512.hda` (ID 0) | `NE4.hda`, empty | `WiFiSSID=`, `WiFiPassword=` |
   | IIcx | b | `HD30_512.hda` (ID 3) | `NE4.hda`, empty | the same |
   | Duo 230 | c | `HD00_512.hda` (ID 0, internal) | none on the first boot ([duo-230.md](duo-230.md), step 2); `NE4.hda` once it has booted | the same |

   - The file name only sets the SCSI ID. Pick IDs that no other device
     on that Mac's bus uses. On the IIcx, ID 3 keeps clear of an internal
     disk at 0.
   - Leave `WiFiMACAddress` out of `bluescsi.ini`. Each board then makes
     its own MAC from its serial number. A copied ini with a fixed
     address would give two Macs the same one.
   - The Quadra keeps its second Wi-Fi board as it is.
   - Never put two Copland cards on one Mac's bus. Never clone a card that
     has booted: it carries that Mac's host key and `provisioned` marker.
     To start a card again, copy the image from `out/universal-image`
     again.
   - The cards hold the owner's Quadra ROM. Do not publish or share them.
3. **Before the first boot of each Mac** (once, in Mac OS):
   - IIcx: MODE32 7.5 on the startup disk and 32-bit addressing on in
     Memory ([iicx-test.md](iicx-test.md)). Without it Boot Linux stays in
     Mac OS by design. Monitors: one screen, 256 colours or greys.
   - Duo: on AC power, undocked or docked as you choose (undocked: no
     FPU, see "Not in this image"). Memory: 32-bit addressing on,
     Virtual Memory off. Monitors: 4 or 16 greys.
   - Quadra: nothing new.
4. **First boot.** Each Mac boots Mac OS, then Linux. S05machine adapts
   the card and makes its SSH host key; on a 68030 this takes minutes in
   the background. The fingerprint appears on the screen and the serial
   port and in `/var/lib/copland/hostkey.fp`. Note it before you trust
   SSH to that Mac.
5. **Overnight.** With `--overnight`, the tests start by themselves about
   a minute after the desktop appears and run until `hours=` or
   `stop_at=`. To switch them off on one Mac:
   `doas rm /etc/copland/overnight.conf`. To stop a running night:
   `doas copland-overnight --stop`. Run the listener with
   `python3 tools/overnight/listen.py --bind <LAN address>` if the
   configuration has `push=`.
6. **In the morning.** See [overnight-tests.md](overnight-tests.md),
   "Owner's runbook", step 6: the listener's `out/overnight/`, or
   `ssh mac@<host> tar -C /var/lib/copland-test -cf - . > card-a.tar`, or,
   with no network, copy the image off the SD card and run
   `tools/overnight/extract.sh HD00_512.hda`. A copy is faster and safer
   than reading the SD card in place.

## What is the same on every card

All cards of one build have the same files. `cards.txt` and
`/etc/copland/build` record the build:

- **Kernel.** One kernel for the 68030 and the 68040. The CPU is chosen
  at run time, as on main. Two additions:
  - `CONFIG_ADB_PMU=y`, for the Duo's keyboard, trackball, clock, PRAM
    and power-off. The driver only accepts PMU type `MAC_ADB_PB2`, so it
    does nothing on the Quadra and the IIcx.
  - `patches/kernel/0110-scsi-dayna-polled-io-on-ncr5380.patch` marks
    BlueSCSI's DaynaPORT "borken". NCR5380 then moves its data by polled
    I/O, so Wi-Fi can receive on the IIcx and the Duo
    ([duo-230.md](duo-230.md), "BlueSCSI Wi-Fi"). The disk keeps
    pseudo-DMA. Only NCR5380.c reads the flag, so the Quadra's ESP is
    unaffected.
- **Userland.** The portable profile: desk, macbox and the tools are
  built with `-m68030`. The `quadra` profile's binaries contain
  68040-only FPU instructions and must not go on a shared card
  ([desktop-portability.md](desktop-portability.md)).
- **Boot Linux.** The 32-bit-checking launcher from
  [iicx-test.md](iicx-test.md). It stops in Mac OS unless 32-bit
  addressing is on. That matters only on the IIcx, whose ROM is not
  32-bit clean; on the Quadra and the Duo it changes nothing.
- **Startup volume.** The Memory and Monitors control panels are enabled.
  Display Preferences is left alone (`SCREEN=none`), so each Mac starts
  Linux at the depth Monitors chose.
- **Macs.** The minimal app set (SimpleText). Mac OS starts on demand
  (`MAC_ON_DEMAND=1`), so the desktop comes up first.
- **ROM and widgets.** The owner's Quadra ROM and `widgets.bin` from the
  build host, as in every image built so far. These cards are the
  owner's own and must never be published.

## What differs per card

`make-universal.sh` writes each card with `make-hda.sh`. Each card gets:

- a random root partition name `Copland-<hex>`;
- a matching "Linux Boot <hex>" volume;
- its own Penguin command line and `/etc/boot-cmdline`;
- `/etc/copland/card` (`card=a`).

Without different names, two copies on one SCSI bus could mount each
other's root. The owner keeps spare BlueSCSIs next to the ones already in
use, so this matters.

No card carries an SSH host key. Each Mac makes its own at first boot.

## First boot: `S05machine`

`rootfs/etc/init.d/S05machine` runs at every boot, before the other
services. The same script is in every image, so it does nothing harmful on
a Mac that is not one of the three. Its steps:

1. **Detect.** It reads the model from `/proc/hardware`, the CPU and FPU
   from `/proc/cpuinfo`, the RAM, and the screen from
   `/sys/class/graphics/fb0`. It writes them to `/run/copland/machine`
   and `/var/lib/copland/machine.txt`. The class is `q610` (the
   "Quadra 610" or "Centris 610" ROM name), `iicx`, `duo230` (`duo` for
   the other Duos) or `other`. Nothing is cached, so a card that moves to
   another Mac is detected again.
2. **MacBox RAM caps** (`/run/copland/macbox.env`). `macbox-start` and
   `macbox-app` read these values with awk; neither script sources the
   file.

   | RAM | Console Mac | App Macs | `COPLAND_IDLE_PREPARE` |
   |---|---|---|---|
   | up to 12 MB | none (desktop only) | 2 MB | 0 |
   | 13 to 24 MB | 4 MB | 2 MB | 0 |
   | 25 to 56 MB | 6 MB | the profile's size | 0 |
   | more | the profile's size | the profile's size | 1 |

   The idle-preparation flag is recorded but not used yet. The image is
   built with `MAC_ON_DEMAND=1`, which turns idle preparation off.
3. **Greys** (`/run/copland/desk.env`). On a Duo with a 4- or 8-bit
   screen it sets `DESK_GRAYSCALE=1`, and `S49desktop` passes it to desk.
   Without it, the 16-grey panel would show the 16-colour palette. The
   boot splash, painted before S05 runs, still uses the colour palette.
4. **Host name.** If `/etc/hostname` is missing, the host name becomes
   `<class>-<card>`, for example `duo230-c`. A name chosen in the Sharing
   panel is kept. A name that S05 chose (recorded in
   `/var/lib/copland/hostname.auto`) changes when the card moves to
   another class of Mac.
5. **First boot of the card** (no `/var/lib/copland/provisioned`):
   - It deletes the Wi-Fi profiles in `/etc/bluescsi-wifi`, unless
     `/etc/copland/keep-wifi` exists. The BlueSCSI's own Wi-Fi settings
     in `bluescsi.ini` are not on this disk and are not touched.
   - It deletes the files in `/var/log`.
   - It deletes any host key that was not made on this card.
   - It syncs, and only then writes the `provisioned` marker (through a
     temporary file). The root is ext2 without a journal: after a power
     cut in this step the next boot does it again. Every step is safe to
     repeat.
6. **SSH host key.** A key that `dropbearkey -y` cannot read back, as a
   power cut soon after the key was made can leave, is moved to
   `/etc/remote/hostkey.bad`. Without this, desk-ssh would keep the
   broken non-empty key and SSH would never start. A missing key is
   made in the background at nice 19, synced, then renamed into place,
   so it is ready when SSH starts. On a 68030 this takes minutes. The
   fingerprint of the key in place (S05's or desk-ssh's, whichever came
   first) is printed through the kernel log on the screen and the serial
   port, and is saved in `/var/lib/copland/hostkey.fp`. Check it before
   trusting the machine.

S05machine never stops the boot and never turns a service off. Its errors
go to `/var/lib/copland/s05.log`. With a read-only root it only detects.
`copland.noprovision` on the command line limits it to detection. That is
a change to the command line, so rcS also treats the boot as untrusted.

`tools/overnight/test-s05.sh` runs S05machine under BusyBox against
made-up `/proc` and `/sys` files for each of the three Macs.

## Snapshots on two CPU types

A snapshot holds the CPU's state, so a 68040 snapshot cannot resume on a
68030 ([snapshots.md](snapshots.md)). On a 68030, `macbox-app` adds
`-030` to the snapshot variant (for example
`SimpleText-desk-8-ram2-set-minimal-030`). A card moved between the
Quadra and the IIcx keeps one set of snapshots per CPU, instead of
rebuilding at each move. 68040 names are unchanged, so existing Quadra
snapshots stay valid. A launch whose RAM was capped by S05 also gets its
own variant. `macbox-app --forget` removes the new names too.

## Checked in emulators (2026-12-21)

None of this ran on a real Mac. Emulator timings are not real-Mac
timings. Logs are under `out/universal-image/` on the build Mac.

**QEMU q800 (68040 path)**, 128 MB, `tools/overnight/qemu-check.py`,
card `q` of the same build with a one-hour configuration and a listener (builds 7e52644 and 747e462, the same results on each):

- Two boots of one card: 10 of 10 checks passed. The first boot
  provisioned the card (`first boot of card q` once in
  `/var/lib/copland/s05.log`) and made the host key. The second boot did
  neither and kept the same fingerprint.
- Each run: desktop, SSH as `mac` with the key, SimpleText cold (snapshot
  taken after 6 s) and warm (`restore: first idle` after 1 s), idle,
  Wi-Fi through QEMU's Ethernet, two soak cycles, and a clean stop after
  about 236 s. Sound and the Open dialog: SKIP, as designed.
  `summary.txt` arrived 14 times per run, after each test.
- No network (`--no-net`): the harness ran to its stop. Thirty pushes
  failed and were only logged. Wi-Fi was reported as FAIL "no DHCP lease"
  (q800's on-board Ethernet exists, with no network behind it), and
  `extract.sh` read the whole results folder off the disk image.
- QEMU's Quadra 800 is class `other`. The `q610` class itself is only
  covered by `test-s05.sh`.

**Snow, Mac SE/30 (68030 + 68882, NCR 5380 SCSI)**. Snow has no IIcx
video card ROM on this Mac, so this is the closest model: the IIcx's CPU,
FPU, SCSI chip, VIAs and ADB, with built-in 1-bit video instead of NuBus.
Snow boots its own System 7.0.1 disk and Penguin, with the card as the
second SCSI disk, because the card's System 7.5.3 Boot Linux needs 32-bit
addressing, which an SE/30 ROM without MODE32 does not have.

- **8 MB** (the shipped kernel, the card's own command line): Linux
  booted from the card (`init: Copland root /dev/sdb5`), S05machine ran
  (`other, 68030, FPU yes, 4 MB`), and the services started. The splash
  then stayed for the remaining 20 emulated minutes, with 280 KB free.
  An 8 MB Duo should not be expected to reach the desktop.
- **16 MB** needs a test kernel: patch 0091 from #68 (`mac_ram=16M`,
  Penguin's 24-bit memory map) and the command line built in, because
  Penguin empties it above 8 MB. The card copy's `/etc/boot-cmdline`
  was set to that line so rcS trusts it. Results, two runs:
  - Linux had 12 MB. First boot provisioned the card in 94 s
    (host name `copland-s`, marker written). desk-ssh made the host key
    before S05's background job; S05 then recorded desk-ssh's
    fingerprint, as it should.
  - The desktop came up (desk socket at 158 s, `/init` at 17 s), and
    the Finder answered. SSH listened at 517 s.
  - The 2 MB SimpleText Mac (S05's cap for 13 to 24 MB) used the new
    `SimpleText-desk-8-ram2-set-minimal-030` snapshot name, reached
    `startup application SimpleText running` after 77 s, and then quit
    and shut down without a snapshot, in both runs. Whether 2 MB is too
    little for System 7.5.3 and SimpleText, or the quit detector
    misreads a slow emulated launch, is not known. The first run's
    harness reported this as a PASS; that bug is fixed and the second
    run reported FAIL.
  - The idle sample showed 62% nice CPU: S05's background key
    generation, still running after desk-ssh had made a key, or the
    Finder's indexer.
  - The harness's progress lines reached the serial console, and its
    results were read off the disk image with `extract.sh`.

## Not in this image

These items are in the design but not in this branch:

- **One kernel and one set of binaries per CPU.** The design (Section
  1.3) would give the Quadra a 68040 kernel and `-O3` desk and macbox.
  Build it only if a Quadra A/B Speedometer run shows that the portable
  build misses the target.
- **FPU-emulator trap fix.** Without an FPU (the Duo undocked), an F-line
  opcode that the kernel emulator rejects traps again for ever. The fix
  is a SIGILL from `fp_entry.S`. Until then, a Mac on an undocked Duo can
  hang at 100% CPU ([duo-230.md](duo-230.md), "FPU").
- **MacBox telling its Mac there is no FPU** when the host has none.
- **Grey flag in macfb for GSC models.** This would replace step 3
  above.
- **The Centris 610 ROM ident in quadra_pcm.** A "Quadra 610" whose ROM
  says Centris has no sound.

## Open pull requests the image gains when they merge

The image is built from `origin/main`. It does not include these
branches:

| PR | What the cards gain |
|---|---|
| #66 private Macs resume from a snapshot | faster private Macs. Their snapshots last for one boot, so a moved card is not affected. |
| #67 smooth sound | the Quadra's PCM counters. The overnight sound test then reports starved and late ticks; without them it reports "no counters". |
| #68 SE/30 in Snow | an emulator check of the 030 userland |
| #69 installers without the Finder | installer Macs |
| perf/quadra-mmu | 68040-only MMU work. It sits behind `CPU_IS_040` checks, so the shared kernel can carry it. Its boot words stay off the shared command line until the Quadra proves them. |
| test/integration-pm (SSH outside desk) | SSH that does not depend on desk. Until then, if desk does not start there is no SSH. The overnight harness reports this but does not start an SSH server itself. |

Patch numbers: this branch uses 0110. test/integration-pm uses 0091 to
0103.

## Facts needed from the owner

Each of these facts changes the plan for a night of tests. The overnight
harness records most of them itself.

| Question | What changes |
|---|---|
| RAM in each Mac, especially the Duo | 8 MB: an 8 MB SE/30 in Snow never got past the splash. 12 to 24 MB: 2 MB app Macs, which quit without a snapshot in Snow. Over 24 MB: the profile's sizes. |
| Are the spare BlueSCSIs Pico W boards? Firmware? Different DaynaPORT MACs? | Without Wi-Fi there is no push and no SSH, and the results stay on the SD card. |
| Duo docked or undocked; on AC power? | Undocked: no FPU (see "Not in this image"). AC power is required: Linux cannot read the battery. |
| IIcx: display card and depth; MODE32 and 32-bit addressing; 68882 present? | Without 32-bit addressing, Boot Linux stays in Mac OS by design. |
| Is the Quadra's `/proc/hardware` model "Quadra 610" or "Centris 610"? | Centris: no sound until the quadra_pcm ident change. |
| May the Quadra ROM stay on the IIcx and Duo cards? | No: build those cards without `images/quadra.rom`. They then run the desktop without Mac OS. |
| A Mac and an IP for `tools/overnight/listen.py`? | This gives the `push=` setting. |
| A serial console on any machine? | It would catch early-boot hangs on the Duo. |
