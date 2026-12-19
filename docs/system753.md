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
| minimal.dsk | System plus SimpleText as a startup application |
| network.dsk | Minimal plus MacTCP |
| printing.dsk | Minimal plus ImageWriter |
| console.dsk | System plus SimpleText in Apple Extras and Finder integration |
| finder.dsk | Network plus Finder integration for private installations |

Finder integration includes Finder Scripting Extension and ObjectSupportLib
for Apple events, Linux Toolbox in Startup Items and Linux Terminal in the
Apple menu. The smaller application profiles omit these helpers. MacTCP
and ImageWriter alone do not configure a network connection or printer.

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
