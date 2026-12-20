# Boot a whole Mac in a window or Space

In Linux Finder, Control-click or right-click a startup disk image, a
read-only classic HFS volume under `/Volumes/SCSI`, or a System Folder.
Choose **Boot in MacBox…** for a window or **Boot in Space…** to start
fullscreen. Confirm with **Boot**. A whole Mac boots through its own
System and Finder. Opening an installer image normally still uses the
installer workflow.

**Startup disk writes last only for this session.** Use Shut Down in
the guest's Special menu or return to a window and click its close box.
Save anything you want to keep elsewhere before closing. A whole-system
boot has no Unix share or Linux Terminal. Keep the external disk mounted
until the guest has exited. Switching Spaces leaves the Mac running.

The same commands are available in Terminal as the logged-in desktop user.

```sh
desk-boot "$HOME/Mac/Startup.dsk"
desk-boot --space "/Volumes/SCSI/Copland System"
desk-boot --space "/Volumes/SCSI/Copland System/System Folder"
desk-boot "$HOME/Mac/My System Folder"
```

Control–Command–F toggles fullscreen. F9 opens Mission Control.
[MacBox Spaces](desktop.md#macbox-spaces) describes sound, priority and
how to reach the lower edge of a full-sized desktop after switching
to a window. Linux keeps the hardware, SSH and networking. Fullscreen
does not assign a physical NuBus slot. The separate experimental
[NuBus passthrough](nubus-passthrough.md) needs a reserved card and
a compatible ROM.

## Supported sources

* Raw classic HFS images and Apple Partition Maps containing exactly
  one supported startup volume. Finder recognizes .dsk, .img, .hda,
  .hfs, .iso and .toast. The contents must include HFS boot blocks,
  a blessed System Folder, and System and Finder resources. HFS+,
  optical images containing only ISO 9660 and compressed containers
  are unsupported. The selected slice may be up to 800 MiB and needs
  that much free Linux disk space plus a 16 MiB reserve. The reader
  uses positive signed 32-bit file offsets.
* An external HFS partition mounted by S48volumes. Selecting the volume
  or its blessed System Folder boots the same volume, including files
  outside that folder. The direct path checks the read-only loop and
  mount identity and avoids copying the disk. Media that require a
  partition offset use a staged copy. Never supply a physical device.
* A loose System Folder copied by Linux Finder, with `System`, `Finder`,
  their `.rsrc` resource forks and any `.finf` metadata. The 68k
  helper creates a new HFS volume, copies both forks recursively,
  blesses the folder and uses the boot blocks of the installed System 7
  app base. No ROM, System or fonts are bundled with the helper. It needs
  enough free space for both the temporary image and its staged copy.
  Use classic names of 31 bytes or less and no colons. The limits are
  4,096 entries, 16 nested levels and 128 MiB of fork data. Links and
  nested mounts are rejected. AppleDouble files do not replace `.rsrc`.

Boot checks are structural. A system can still require different boot
code, ROM, hardware, extensions or RAM. Use an intact image when possible.
A system supplied by the user keeps its own installed fonts.

## Implementation and verification

The desktop user resolves paths and reads the catalog. Only a loop
number or a bounded byte stream crosses the privileged launcher.
The launcher checks the active desktop owner, uses the fixed MacBox
configuration and creates a per-boot disk overlay. It does not import
preferences from a disk, start a prebuilt app snapshot, or require a
Toolbox agent on the startup disk. The guest uses its own instance and
XPRAM. Booting the same source again while open is refused.

The m68k build links the separate `macbox-folder` helper with libhfs
from [hfsutils 3.2.6](https://deb.debian.org/debian/pool/main/h/hfsutils/hfsutils_3.2.6.orig.tar.gz)
under GPL-2.0-or-later. The archive is verified during the build.

Run the boot test with a prepared HDA directory and a System 7.5.3
disk that contains a System Folder. Both inputs use disposable overlays.

```sh
python3 tools/desktop/macbox-boot-test.py out/fontsboot/quadra610 out/quadra/next/ps.dsk
```

The test exercises the read-only disk, a minimal Finder copy and an
image made from that copy. It checks Finder startup, the sandbox and
disk overlay, guest size, F9, foreground return and the surviving
read-only mount. It also checks rejection of a link inside a folder.
