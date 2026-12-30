# Booting with NuBus/PDS cards on the LC II, IIcx and Quadra 610: runbook

What to set in Mac OS before Penguin starts Linux, what can go wrong, and
what to collect and send back. It goes with docs/cards.md (support matrix
and plan; this is its item W0) and the card report tool `nubus-report`
(item W1). Nothing here has been tried on real hardware yet; statements
marked "unverified" come from documentation or memory, not from a test.

## 1. Short version

On every machine, in Mac OS, before you start Penguin:

1. **Main screen.** In Monitors, drag the menu bar to the screen of the card
   you want Linux to use. Linux and macbox use only that screen; other
   screens stay dark (or show their last Mac picture) under Linux.
2. **Colour depth.** If that screen is on any card other than the onboard
   video (Quadra 610 DAFB, LC II V8) or Apple's Macintosh Display Card
   4•8 / 8•24 or Macintosh II Video Card, choose **Thousands** or
   **Millions**. At 256 colours or less, Linux has no palette driver for
   those cards: colours come out wrong and cannot be fixed from Linux.
   Depth and resolution cannot be changed after Linux boots.
3. **Network.** In the Network control panel choose **LocalTalk Built-in**,
   or turn AppleTalk off in the Chooser. Restart Mac OS once, then start
   Penguin. See section 3 for why.
4. **IIcx only:** install MODE32 7.5 and turn 32-bit addressing on in the
   Memory control panel (section 4.2).
5. **Kernel command line:** add `nubus.populate_procfs=1 cardreport`
   (section 5). These and a few other diagnostic words keep the desktop
   and MacBox on; any other change turns them off for that boot.
6. Boot, then send back what section 6 lists.

## 2. What Linux does with cards

- **Video:** Linux does not set video modes. Penguin passes the frame
  buffer Mac OS was using for the main screen (address, size, depth), and
  the `macfb` driver uses it as it is. Only the main screen is passed.
  - At Thousands (16 bpp) and Millions (32 bpp) no palette is involved, so
    any card should work (unverified for third-party cards).
  - At 2, 4 or 8 bpp the colours depend on the card's colour table (CLUT).
    macfb can load it only on onboard DAFB, V8/Sonora/RBV and on Apple's
    Macintosh Display Card (4•8, 8•24) and Macintosh II Video Card
    ("Toby"). On any other card Linux now says so at boot:

        macfb: no palette (CLUT) driver for Generic NuBus video: at 8 bpp the colours are the ones Mac OS left in the DAC and cannot be changed; choose Thousands or Millions in Monitors before booting Linux

    and macbox writes the same advice to its log (`/var/log/macbox.log`) and,
    when it sees the problem at start-up (still root), to the kernel log. A
    palette refusal noticed later, after macbox has become the console user,
    goes to its log only (the user cannot write `/dev/kmsg`). With the
    native desktop (`desktop macbox`) macbox draws into a desktop window and
    does not check the card at all; only the boot line above appears. macbox still starts: Mac OS inside macbox uses the
    standard 256-colour palette, which is probably what the card holds if
    the real Mac OS was in 256 colours (not Grays) when Penguin started
    (unverified). Programs that change the palette will look wrong.
  - The Linux text console on such a card draws its colours with the
    nearest entries of Apple's standard colour table (patch 0211), so it
    is readable if Mac OS was in 256 colours (or 16, or 4) when Penguin
    started. If Mac OS was in Grays, or the monitor is a grey one, add
    `video=macfb:gray` to the kernel command line: the console and the
    desktop then use a grey ramp. `copland.grays` does it for the desktop
    and a full-screen Mac but not for the console; give both for all
    three.
    Before patch 0211 the console came out pale on white at 8 bpp.
  - The Color Classic, Color Classic II and Macintosh TV have no palette
    driver by default. `video=macfb:vidtest` tries the LC II's (V8) one;
    report the colours at 4 and 8 bpp if you try it. Either option changes
    the command line, so that boot is untrusted (docs/accounts.md).
- **Ethernet:** any card with a Linux driver (`mac8390` for the 8390-based
  cards, `macsonic` for SONIC-based ones) becomes `ethN`, and macbox uses
  it through Linux. The Apple Ethernet NB Twisted-Pair and SMC-based cards
  have no Linux driver.
- **Everything else** (sound, video capture, SCSI, serial, IIe Card,
  coprocessors) has no Linux driver and macbox cannot use the card either.
  Passing a card through to a macbox is planned (docs/cards.md, route P),
  not done.

## 3. The slot interrupt risk (all three machines)

On the IIcx and the Quadra 610 every NuBus/PDS slot interrupt goes through
one VIA2 input. If a card raises its interrupt line while Linux boots and
no Linux driver clears it, Linux has to mask that input, and from then on
**no slot interrupt works**, including those of cards that do have a Linux
driver (Linux `arch/m68k/mac/via.c`, comment at lines 90-96 and the code at
526-541). The kernel comment names the typical cause: a network card that a
Mac OS driver brought up before Penguin ran. Possible results: a hang
during boot, an Ethernet card that never receives anything, or a screen
whose vertical-blank interrupt dies.

So before Penguin:

- Network control panel: **LocalTalk Built-in**, or AppleTalk inactive in
  the Chooser; then restart Mac OS so the EtherTalk driver is never opened.
- Do not use Mac OS programs that open a card Linux cannot drive (sound
  or capture card software, a card-based SCSI disk) in the same session
  before starting Penguin.
- If Linux stops right after `NuBus: Scanning NuBus slots.` or during the
  network driver messages: take the non-video cards out, boot once with
  only the video card, and add cards back one at a time.

Penguin may try to quiet video cards before it boots; whether it does, and
for which cards, is unverified (docs/cards.md, review corrections), so do
not count on it.

`nubus-report` marks every card without a Linux driver with this warning.

## 4. Machine by machine

### 4.1 Quadra 610 (the main test machine)

- **Video:** onboard DAFB, with a CLUT driver: 256 colours is fine there.
- **Slot:** one processor-direct (PDS) slot. Apple's NuBus adapter for it
  takes **one 7-inch NuBus card** with a limited power budget (from
  memory, unverified; Apple's Centris/Quadra 610 Developer Note has the
  figures). 12-inch cards (Macintosh II Video Card, most RasterOps,
  SuperMac and Radius 24-bit cards) do not fit. 7-inch examples: Apple
  4•8, 8•24, 8•24 GC, 24AC. The card is believed to appear as slot E
  (unverified: the report tells).
- **Card as main screen:** if the card has the menu bar, Linux uses the
  card and not the DAFB. With patch 0041 macfb finds the card by its slot
  address, so it never writes DAFB registers while drawing on a card.
- **Ethernet:** onboard SONIC (AAUI port, `macsonic`). With an Ethernet
  card as well there are two interfaces; which one is `eth0` is unverified,
  and the boot scripts configure only `eth0` (DHCP). Check `ifconfig -a`
  and the report's `-> ethN` lines.
- **CPU:** a 68LC040 has no FPU; the kernel emulates it (slow for Mac FPU
  code). A Power Macintosh Upgrade Card must be set to boot in 68040 mode:
  Linux/m68k cannot use the 601.
- **Cache:** frame buffer writes over NuBus through the adapter are
  uncached on the 040 (serialised), so Thousands/Millions on a card will
  be slower than the onboard DAFB.

### 4.2 IIcx

- **Video:** no onboard video, so a video card is required and it is the
  Linux screen. Apple 4•8 / 8•24 and the Macintosh II Video Card have CLUT
  drivers (8•24 at 8 bpp is checked only against emulator models; Toby
  1/2/4 bpp is unverified). Any other card: Thousands or Millions.
- **Slots:** three NuBus slots, 9, A and B; 12-inch cards fit.
- **24/32-bit addressing:** the IIcx ROM is not 32-bit clean, so Mac OS
  runs in 24-bit mode unless MODE32 7.5 (or the 32-bit System Enabler) is
  installed. Install it and turn 32-bit addressing on:
  - with more than 8 MB in 24-bit mode Penguin hands Linux a bad memory
    map and the kernel panics before the console (seen in Snow with 16 MB,
    docs/se30-boot.md);
  - in 24-bit mode each card shows only a 1 MB window; cards with more
    video memory in use (an 8•24 at Millions, large screens) use 32-bit
    pixmaps, and what Penguin passes then is unverified. The Thousands/
    Millions advice is untested in 24-bit mode.
  - Without MODE32: 8 MB and 256 colours on an Apple card is the safe set.
- **Ethernet:** NuBus 8390 cards (Apple EtherTalk NB, Asante MacCon,
  Farallon, Dayna, Kinetics, Interlan, Cabletron) have a driver but none is
  tested. The Apple Ethernet NB Twisted-Pair has none. The BlueSCSI
  DaynaPORT has no Linux driver yet either.
- **Memory floor:** see docs/disk-boot.md (`MAC_MINIMAL=1`, 8-10 MB notes).

### 4.3 LC II

- **Video:** onboard V8, CLUT driver present but never run anywhere
  (no LC II ROM for an emulator): please test 256 colours and report.
- **Slot:** one LC PDS slot, believed to appear as slot E (unverified).
  PDS video cards (e.g. RasterOps ColorVue 8LC) have no CLUT driver: if
  one is the main screen, use Thousands if it offers it.
- **Ethernet PDS cards:** Apple Ethernet LC Twisted-Pair and Asante MacCon
  LC (SONIC, `macsonic`), DaynaPort E/LC and LC cards (8390, `mac8390`),
  Farallon. An Apple SONIC card that reports DrSW 1 / DrHW 0x110 may be
  claimed by the wrong driver first (docs/cards.md W10; the report says).
  The DaynaPort CS/LC-CS (CS8900, no declaration ROM) needs a kernel
  option that is off (`MAC89x0`); tell us if you have one.
- **No FPU:** a PDS card with a 68882 might help macbox a lot, but whether
  Linux sees and uses it is unverified.
- **Memory:** 10 MB is the floor of the whole project; macbox does not fit
  in 10 MB yet (docs/disk-boot.md).

## 5. Booting with the card report

Kernel command line additions:

- `nubus.populate_procfs=1`: Linux puts every card's declaration-ROM
  resources under `/proc/bus/nubus/<slot>/`: board name, vendor, part
  number, revision, the functional resource names. This is what identifies
  an unknown card. It costs a little kernel memory (a few KB per card).
- `cardreport`: the boot script `S10cards` then writes the full report to
  `/var/log/nubus-report.txt`, and a copy, owned by the user, to
  `nubus-report.txt` in the console user's `~/Mac` (`/home/mac/Mac`, the
  "Unix" volume inside macbox; docs/sandbox.md) so it can be opened from
  the Mac side. S10cards makes `~/Mac` (the user's, 0700) if it is not
  there yet, skips it if it is a link or not the user's, removes whatever
  has the report's name first and creates a new file, so a link the user
  left there cannot point root's write at a system file.
  With `cardreport`, `S11report` then also runs `copland-report` (below).
- Without `cardreport`, the boot still prints one line per card and the
  palette warning:

        cards: slot 9: Macintosh Display Card 8*24 [screen]
        cards: slot B: Apple Ethernet NB Twisted-Pair [NO LINUX DRIVER]

Where to put them:

- Building the disk: `CMDLINE="root=/dev/sda5 rootfstype=ext2 rw rootwait
  init=/init console=tty0 console=ttyS0 macbox nubus.populate_procfs=1
  cardreport" scripts/make-hda.sh` (the default command line with the two
  words added; docs/disk-boot.md).
- Or in Penguin's settings dialog (the kernel command line field), then
  save the settings.

Serial console: `ttyS0` is SCC channel A, the modem port (from the
address map QEMU and Linux use; unverified on hardware). Use a Mac 8-pin
mini-DIN to RS-232 or USB serial cable on the modem port and set the
terminal on the other computer to 38400 baud, 8N1, no flow control. The
early boot letters (head.S), the kernel's messages (pmac_zilog's default
for a bare `console=ttyS0`) and the login that `/etc/inittab` starts on
`ttyS0` all use 38400, so leave the speed off the command line. Log the
whole boot to a file on the other computer: it shows the kernel's
messages even when the screen stays dark.

Commands (Linux shell, serial console or the text console before macbox):

    nubus-report                    # readable summary
    nubus-report --full -o /tmp/r   # everything to send back
    cat /tmp/r                      # print it on the serial console

### The hardware report: copland-report

`copland-report` writes one text file about the whole Mac, not only its
cards: the model ID and its name, `/proc/cpuinfo` and `/proc/hardware`,
the RAM Mac OS reported against the RAM Linux uses (with a warning when
Linux lost some, as on a IIci with built-in video), the kernel's memory,
macfb, ADB and SCSI lines, the command line set up with the image against
the running one, the Linux clock against the Mac clock Penguin read, the
boots and shutdowns Linux recorded, `nubus-report`, and lines for the
tester to fill in (the desktop, Restart, Shut Down). The kernel log saved
at boot (`/var/log/dmesg.boot`, by `S06bootlog`) and the current one
follow.

    copland-report                  # into ~/Mac/copland-report.txt
    doas copland-report             # also onto the Mac boot volume

As root it also writes `/var/log/copland-report.txt`, and puts two
SimpleText files at the top of the Mac boot volume: "Copland Report" (the
report without the logs) and "Copland Boot Log". Restart into Mac OS and
copy them to a floppy or another disk: no network, Docker or MacBox is
needed. It mounts the boot volume read-write only for those two files;
Linux mounts an HFS volume read-only if Mac OS did not shut it down
cleanly, and the report then says so and skips it. `--no-boot-volume`
leaves the volume alone. With `cardreport` on the command line `S11report`
runs it at every boot.

`/var/log/boots.log` gets a `boot` line at each boot and a `shutdown` line
when Linux's shutdown script reaches its end. Two `boot` lines in a row
mean that boot ended in a crash, a hang or a power cut. A `shutdown` line
followed by a Mac that did not switch off or restart means the last,
hardware, step failed.

A `boot` line reads `boot`, the boot time in UTC, the card image's build ID
(`/etc/copland/build`, empty on an image that is not a card's) and last a
`kernel=` word: `uname -r`, then `uname -v` with its spaces as `_`, for
example `kernel=6.18.68_#Q7e56c2ab_Tue_Dec_29_19:51:00_UTC_2026`. The
`#` word is the kernel's build ID, the folder in `out/kernels/` that has
its symbols. Lines written before this field existed simply end earlier.

### Boot steps: rcS.log

`/var/log/rcS.log` says where a boot spent its time and where it stopped.
`rcS` writes one line when it starts, two for each `S` script it runs
and one when it ends, and three lines that split its own work before
the scripts: `rcS console font` and `rcS splash` once those are on the
screen, and `rcS services` when the first script is about to start:

```
5.01 rcS start
5.40 rcS console font
5.71 rcS splash
6.15 rcS services
6.16 S04macrom start
6.36 S04macrom done 0
6.36 S05machine start
6.82 S05machine done 0
...
7.37 S15bluescsi start
7.52 S15bluescsi done 0
7.53 S49desktop start
7.70 S49desktop done 0
7.70 S07swap start
...
8.40 S95overnight start
8.43 S95overnight done 0
8.56 rcS done
```

(QEMU q800, not a real Mac: the times on a IIcx are much longer.)

The scripts run in their order, except that `S07swap`, `S46appletalk`,
`S47macprint` and `S48volumes` wait until `S49desktop` has started the
desktop (`rcs_late` in `rcS`). Nothing before the desktop needs them,
and on a IIcx they took about 43 s before it (out/iicx-ux/measure,
2026-12-30). None of them writes where the session's user can write,
which the user's programs, started by the desktop, could race;
`S10cards` and `S11report` write into the user's `~/Mac` with
`cardreport` and stay before the desktop. The console login, and with
it the Bluebox, still starts only after `rcS done`.

On the "tiny" tier (up to 12 MB, the Duo), `S07swap` stays before the
desktop: with about 2 MB available once the desktop is up, the session
should not start without swap. rcS reads the tier from
`/run/copland/macbox.env` once `S05machine` has written it.

The window this opens: for about the 43 s the late scripts take on a
IIcx, the Finder is up but there is no swap yet, no print service, no
AppleTalk and no `/Volumes/SCSI`. An app Mac launched then may be
refused for memory (`macbox-mem.sh` counts half of `SwapFree`, which is
0 until `S07swap`), or come up without printing and without the SCSI
volumes. When the late scripts are done rcS makes
`/run/copland/late-done`; nothing waits for it yet.

Each program a boot script starts costs about 0.4 s on a 16 MHz IIcx at
boot (a fork and an exec of the static BusyBox, read over its polled
SCSI), so the scripts read `/proc`, `/sys` and their own files with the
shell's `read` and `case` (`/usr/share/copland/cmdline.sh` for the
kernel command line). Results that do not change between boots are kept:
`S10cards` keeps the card lines `nubus-report --boot` printed in
`/var/lib/copland/cards.boot` with everything they follow from and runs
it again only when that changes (the kernel, the cards, which drivers
are bound, the screen, the kernel command line and the macfb/NuBus kernel
lines); `S05machine` keeps the ROM's checksum in `rom.cksum` with the
ROM's inode, size and times, and reads the SSH host key back only when
its inode, size and times differ from `hostkey.stamp` (not by comparing
file times, which a reset clock breaks). `/init` leaves out
`e2fsck -p` when the root's superblock says it was unmounted cleanly
(docs/disk-boot.md, "fsck").

The first number is the uptime in seconds (`/proc/uptime`). `done` is
followed by the script's exit status. A script's time is its `done`
minus its `start`; the time before the first `start` is rcS's own work
(console font, splash, the command-line check), split by its three
lines. A log that ends with a
`start` line is a boot that stopped, or was reset, in that script. No
`rcS done` line and no `start` without its `done` means rcS itself was
stopped between scripts. What a script starts in the background (the
Wi-Fi daemon, DHCP) is not timed.

The previous boot's log is `rcS.log.0`. `rcS` writes the lines with
shell builtins only (a fork costs about 100 ms on a IIcx) and does not
run `sync`, which is a separate program here. Instead, while `rcS`
runs, the kernel writes dirty data back after 2 seconds instead of 30
(`vm.dirty_expire_centisecs` 200, `vm.dirty_writeback_centisecs` 100;
`rcS` reads the old values with one `cat` and puts them back at its
end), so a line is on the disk
about 3 seconds after it is written as long as the kernel and the SCSI
bus still work. If the root is read-only and `/var/log` cannot be
written, the log is `/run/rcS.log`, in RAM, for that boot only. A card's
first boot clears `/var/log` in `S05machine` but keeps this boot's
`rcS.log`.

### Diagnostic words that keep the boot trusted

A disk made by `make-hda.sh` records its command line in
`/etc/boot-cmdline`. When Penguin's line differs, rcS treats the boot as
untrusted: no automatic login, no desktop and no MacBox until
`doas boot-cmdline accept` (docs/accounts.md, "Boot volume"). The words
below are the exception. Add any of them, anywhere in Penguin's line, or
take them away again, and the boot stays trusted:

| words | what they do |
|---|---|
| `nubus.populate_procfs=1 cardreport` | the card report (above) |
| `mac5380=-1,-1,-1,-1,-1,0` | SCSI pseudo-DMA off: polled transfers, slow but exact (docs/duo-230.md) |
| `video=macfb:vidtest` | macfb's experimental palette code for the LC and Color Classic |
| `console=ttyS0,38400` | the serial console at 38400, the speed of the ttyS0 login; `console=ttyS0` may also be left out. Other speeds count as a change |
| `copland.grays`, `copland.colors` | greys, or colours, on a 2, 4 or 8 bpp screen whatever S05machine guessed (docs/universal-image.md) |
| `copland.safe` | safe mode: the text console and its login only, no desktop and no Mac |

Everything else counts as a change, and so do these words with other
values, quotes, a recorded word repeated or the recorded words in another order.
rcS prints the diagnostic words it accepted (`rcS: diagnostic words on
the command line (trusted): ...`), and `boot-cmdline` shows them later.
If the boot is untrusted anyway, the screen and the serial port show the
expected and the running line. Log in by name, put the line back in
Penguin's prefs and restart, or, if the change is yours, run
`doas boot-cmdline accept` and restart.

## 6. What to send back

Per machine:

1. A list of the cards: maker and model as printed on the card or box, ROM
   chip labels, card length (7 or 12 inch), which slot, which monitor.
2. The serial log of the whole boot with `nubus.populate_procfs=1`.
3. The output of `nubus-report --full` (or `/var/log/nubus-report.txt`).
   It contains `dmesg`, `/proc/nubus`, `/proc/bus/nubus/devices`,
   `/proc/fb`, the fb0 sysfs attributes, the bound drivers and network
   interfaces, and a hex dump of every `/proc/bus/nubus/<slot>` resource.
4. Photos of the screen: the Linux text console and the macbox desktop,
   at each depth you can set in Monitors (1, 4, 8 bit, Thousands,
   Millions), noting which depth each photo is.
5. Anything odd: a hang (where, last line on the serial log), a black
   screen, colours wrong at a depth the report calls OK.
6. The output of `copland-report` ("Copland Report" and "Copland Boot
   Log" from the Mac boot volume, or `~/Mac/copland-report.txt`), with
   its last section filled in.

### The "TrueColor 24"

Not identified yet. If it is a 24-bit NuBus card that keeps its frame
buffer in normal slot space, it should work as "Generic NuBus" at Millions
today (unverified). To identify it, the report prints its board name,
vendor, part number, revision and date from its own ROM, its category /
type / DrSW / DrHW numbers and its functional resource names, and marks it
`UNIDENTIFIED` if Linux has no name for its DrHW. Send that block, the
maker and model printed on the card, and its length. Guesses so far, all
unverified: a Truevision NuVista/NuVista+, or a RasterOps, SuperMac or
Radius 24-bit card sold under another name. The DrHW number settles it.
