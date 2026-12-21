# Clean System 7.5.3 disks

Run from the repository root after building Copland. The host needs Python 3,
curl, hfsutils, QEMU with q800 support and the Mac helpers used by
`scripts/install-mac-apps.sh`. Keep the ROM, downloads, HFS images and
snapshots local. The checked-in SHA-256 values pin the 19 North American
MacBinary segments fetched over HTTPS from download.info.apple.com. They
are project checksums, not a separate Apple signature.

## Install from Apple media

Use a fresh directory for each installation. The existing System disk is
only the installer host. The scripts use copies and QEMU overlays.

```sh
D=out/install753
python3 tools/appmacs/stage753.py --bootstrap images/system753.dsk --out "$D"
python3 tools/appmacs/install753.py "$D/staging.dsk" "$D/minimal.dsk" --target "$D/target.dsk"
python3 tools/appmacs/install753.py "$D/minimal.dsk" "$D/clean.dsk"
python3 tools/appmacs/install753.py "$D/staging.dsk" "$D/extras.dsk" --target "$D/target.dsk"
tools/appmacs/build753.sh "$D/clean.dsk" "$D/extras.dsk"
```

1. On the first QEMU boot, open part 01 in the Install folder. Review the
   license and open Installer on the mounted disk. Switch disks until the
   target is **Copland System**. Choose **Custom Install → System Software
   → Minimal System for any Macintosh**. Quit Installer and use **Special
   → Shut Down**. The script exports the target after Mac shutdown.
2. On the second boot, verify System 7.5.3 Revision 2 in About This
   Macintosh. In Monitors select 256 colors so Display Preferences exists.
   Close all windows and shut down.
3. On the third boot use Easy Install on the fresh target and add
   **Custom Install → Printing → ImageWriter** if missing. Quit and shut
   down. Only the files needed by each profile are copied from this donor.
4. The builder publishes a new read-only family in `out/system753` and
   records both input hashes. To keep several builds, pass a fresh third
   argument and export `COPLAND_SYSTEM753` pointing there. Never replace
   the backing files of an existing guest or reuse its deltas.

## Disk roles

| File | Active components |
| --- | --- |
| system.dsk | Apple minimal system, empty Extensions, Control Panels and Startup Items |
| minimal.dsk | System plus the standard fonts, Chooser and SimpleText as a startup application |
| network.dsk | Minimal plus MacTCP |
| printing.dsk | Minimal plus ImageWriter |
| console.dsk | System plus the standard fonts, SimpleText in Apple Extras, Finder integration and the baseline set |
| finder.dsk | Network plus Finder integration and the baseline set for private installations |

Finder integration includes Finder Scripting Extension and ObjectSupportLib
for Apple events, Linux Toolbox in Startup Items and Linux Terminal in the
Apple menu. The smaller application profiles omit these helpers. MacTCP
and ImageWriter alone do not configure a network connection or printer.

## Component sets

Apple's Minimal System leaves out most of an ordinary System Folder, and
the builder then disables the little that is left. `build753.sh` puts
a small set back from your Easy Install disk. Choose the set with
`COMPONENTS`. The physical startup disk `system.dsk` is always minimal.

```sh
COMPONENTS=minimal tools/appmacs/build753.sh "$D/clean.dsk" "$D/extras.dsk" out/system753-minimal
```

| Set | Application disks (minimal, network, printing) | Finder disks (console, finder) |
| --- | --- | --- |
| minimal | nothing added | nothing added |
| baseline (default) | Chooser | Chooser, Calculator, Key Caps, Note Pad, Scrapbook. The Color, Labels, Map, Monitors, Numbers, Sound, Text and Views control panels. Clipping Extension and Finder Help |
| standard | as baseline | baseline plus QuickTime, AppleScript with its scripting additions, and Color Picker |

The baseline set holds only files that run no code at startup. None has
an INIT resource, so it asks for no System heap. The Finder loads
Clipping Extension when it starts. The set adds about 0.4 MB of disk to
a Finder disk and 26 KB to an application disk. Its files total 0.5 MB,
but Monitors, Sound and Finder Help are already on a Finder disk and only
move out of the disabled folders.
An application Mac has no Finder to open a control panel, so it gets
only the Chooser, which opens from the Apple menu of any application.

The standard set loads at startup. QuickTime asks for 384 KB of System
heap and AppleScript and Color Picker for 320 KB each (their `sysz`
resources, an upper bound). It adds about 1.8 MB of disk. Use it for a Finder
disk that runs multimedia software, script applets or installers that
need them. The application disks do not change.

One QEMU q800 boot of each `console.dsk` to an idle Finder, with a 32 MB
Mac and a snapshot three seconds later:

| Set | Non-zero RAM in the snapshot | Change |
| --- | ---: | ---: |
| minimal | 2788 KB | |
| baseline | 2844 KB | +56 KB |
| standard | 2908 KB | +120 KB |

Startup took 2.4 to 3.4 seconds in every case and varied more between
two runs of one disk than between sets. Measure startup time on the
target Mac before relying on it. These boots checked that the Finder
came up and the Apple menu listed the new items. They did not open
a control panel or play a QuickTime movie.

Memory, General Controls, Date & Time, Keyboard and Mouse stay out of
every set. Memory can turn on 24-bit addressing or virtual memory, which
MacBox does not support. General Controls brings back the improper
shutdown warning. Keyboard and mouse settings belong to the Linux
desktop. Apple Guide, Foreign File Access, the CD-ROM driver, File
Sharing, PC Exchange, Speech and Extensions Manager also stay out. They
cost startup time and System heap and MacBox has no use for them.

The builder records the set in the `components` file beside the disks.
To add a set to an existing private Finder disk, work on a fresh copy.
Never change a base that a Mac, snapshot or overlay already uses.

```sh
cp out/system753/finder.dsk out/finder-standard.dsk
chmod u+w out/finder-standard.dsk
tools/appmacs/components753.sh standard finder out/install753/extras.dsk out/finder-standard.dsk
chmod 0444 out/finder-standard.dsk
```

An item that is already active stays as it is. An item in the matching
disabled folder moves back. The rest comes from the donor. Use `app` in
place of `finder` for a disk that boots straight into one application.

Two gaps remain in every set. No printer is chosen: ImageWriter on
`printing.dsk` is only a driver file until someone selects it in the
Chooser, and a clone forgets the choice when it ends. No other disk has
a driver, so the Chooser there lists nothing
([appletalk753.sh](appletalk.md#setting-up-the-mac) adds AppleTalk and
LaserWriter 8 to a staging copy from your own disks). MacTCP on
`network.dsk` and `finder.dsk` has Apple's factory settings unless the
donor's copy was configured. See [Known issues](known-issues.md).

The app, desktop, low-memory, across-Mac and Finder snapshot tests pick
these images when present. Explicit disk arguments still work. Without
a clean build the existing legacy fixtures remain available. Tests that
require installed commercial software still need their own fixtures.

```sh
python3 tools/snapshot/snaptest.py --user mac --out out/snap753
tools/appmacs/run-test.sh out/apps753
tools/appmacs/run-low-memory-test.sh
tools/appmacs/run-across-test.sh --interactive
APPSET=finder SCREEN=800x600 scripts/make-hda.sh out/copland-753.hda
```

To test private installation from a copy of Netscape 2.0, run
`python3 tools/desktop/finder-installer-test.py --clean753 out/system753/console.dsk out/system753/finder.dsk /path/to/Netscape2.0.hqx`.
The fresh system offers a restart after installation. The test selects
Quit and checks that Navigator opens in its own MacBox with its original icon.

The HDA builder uses system for physical startup and console for the
shared MacBox. Use APPSET=finder for a desktop with installers, or
APPSET=minimal for the dedicated 2 MB SimpleText test. APPSET=network
and APPSET=printing select their corresponding application disks.
Explicit MACVOL, BOOTVOL and APPBASE can override the defaults.
Snapshots are generated on the target. Build fresh snapshots when the
ROM, base, memory or display settings change. A headless snapshot and
a framebuffer snapshot have different identities.

For the disposable two-boot preparation test only, match the QEMU serial
command line exactly. This image enables a root shell and is unsuitable
for deployment.

```sh
APPSET=minimal ROOTSHELL=1 \
CMDLINE='console=ttyS0 logo.nologo vt.global_cursor_default=0 root=/dev/sda5 ro init=/init desktop macbox rootshell' \
scripts/make-hda.sh out/prepare753.hda
python3 tools/appmacs/snapshot-preparation-test.py out/prepare753.hda
```

## Private application compatibility

A newly built Finder disk includes an empty `MacBox Applications` folder.
It enables writable HFS copies for the surveyed releases of Gif•gIf•giF
and Jot-A-Lot. Linux Toolbox checks the creator and resource fork length,
copies both forks to the private overlay on first launch, and opens that
copy. Jot-A-Lot also gets its adjacent Default Pad when present. Existing
copies are reused so a later launch does not overwrite local edits.
Changes made there stay in that Mac's overlay. To use a different build,
give it its own source path and private disk. The shared console has no
such folder.

To add extensions from a local System disk you are entitled to use, run
the following from the repository root with a fresh destination.

```sh
tools/appmacs/compat753.sh out/system753/finder.dsk images/system753.dsk out/finder-classic.dsk
```

The default `classic` profile copies Appearance, Appearance Extension,
QuickTime, MacTCP and MacTCP DNR. For QuickTime alone, the
[standard component set](#component-sets) takes it from the Easy Install
disk and needs no other donor. The donor can have Appearance and
QuickTime in the disabled folders. Use a donor configured for the intended
network. To retain the Finder disk's MacTCP configuration and skip the
resolver copy, append `media`. No source disk is mounted directly.
Use a fresh guest and fresh overlays with the output. Do not substitute
it under a running or previously installed Mac. The optional components
and disk images remain local.

For an Open Transport comparison, use a separate Easy Install disk with
the 68K libraries, Shared Library Manager, TCP/IP and Network Software
Selector. Select Open Transport in Apple Extras, quit the selector, shut
down and cold boot. Ensure Startup Items exists and install Linux Toolbox
on the private copy. In the survey, MacCVSClient reported Open Transport
1.1 on that disk. NetScrawl's bundled Read Me specifies 1.1.1 or later.

The Linux Toolbox launch check for the surveyed NetScrawl 1.0 68K build
reports the missing requirement when Open Transport is absent or older
than 1.1.1. It does not check TCP/IP configuration or network reachability.

MacBox routes default sound input requests to its existing 22,050 Hz,
8-bit mono driver. Named device requests keep their original destination.
Use a cold boot for a new MacBox build. A saved Mac session can contain
the previous driver state. Host audio permissions are described in
[Sound settings](control-panels.md).

## Open Transport snapshot on a Quadra disk

Use an Easy Install disk with Network Software Selector. In the first
session select **Use Open Transport Networking** and quit the selector.
Shut down, boot the exported disk again, open TCP/IP, activate it, choose
**Ethernet** and **Using DHCP Server**, then save and shut down. Each
invocation of `install753.py` exports a fresh disk after Special → Shut Down.

```sh
D=out/install753
python3 tools/appmacs/install753.py "$D/extras.dsk" "$D/selected.dsk"
python3 tools/appmacs/install753.py "$D/selected.dsk" "$D/enabled.dsk"
tools/appmacs/compat753.sh "$D/enabled.dsk" images/system753.dsk "$D/ot.dsk" media
tools/appmacs/compat753.sh out/system753/finder.dsk images/system753.dsk "$D/classic.dsk"
APPBASE="$D/classic.dsk" APPSET=network OTBASE="$D/ot.dsk" SCREEN=800x600 \
  scripts/make-hda.sh out/quadra/HD00_512.hda
```

The optional `OTBASE` adds a second read-only disk under Linux root.
The default root size grows by the disk size plus 32 MiB. If overriding
`ROOT_MB`, allow space for both bases, snapshots and writes. The normal
private app disk keeps MacTCP. The OpenTransport profile uses a 12 MiB
Mac by default, with a framed Finder and MacBox's slirp network.

Open **Snapshots**, select **OpenTransport** and choose **Prepare Now**,
or launch **OpenTransport** from Applications to create it on first use.
The snapshot is generated on the target for the current user. Select
**Prepare when idle** to opt into automatic preparation. The equivalent
shell commands are below.

```sh
doas -n /usr/sbin/macbox-app OpenTransport --prepare
desk-app OpenTransport
```

Inside the restored Finder, open the Unix volume to run applications from
the shared Mac folder. Each clone discards its private disk writes on exit.
Save documents on Unix to keep them. To persist changes to TCP/IP settings,
configure a new base before building the HDA. Open Transport 1.1 remains
below NetScrawl's minimum version.

Run `tools/appmacs/open-transport-test.sh out/quadra/HD00_512.hda` on
a fresh build. This boots through the Quadra ROM using a disposable overlay,
checks the preparation and restore logs, and opens TCP/IP for inspection.
A DHCP selection alone does not confirm a lease or connectivity.
