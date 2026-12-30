# Copyright and licences

Copland OS is copyright © 2026 Anders Muskens, except for the parts by
others listed below.

Copland OS is free software. You can redistribute it and/or modify it
under the terms of the GNU General Public License as published by the
Free Software Foundation, either version 2 of the License or (at your
option) any later version. The full text of version 2 is in
[LICENSE](LICENSE).

Copland OS is distributed in the hope that it will be useful, but
WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General
Public License for more details.

## Which licence covers what

| part | licence | copyright |
|---|---|---|
| Everything not listed below | GPL version 2 or later (`GPL-2.0-or-later`) | Anders Muskens |
| `patches/kernel/`, `tools/nubus-testcard/kernel/` (Linux kernel patches) | GPL version 2 only (`GPL-2.0-only`), as Linux | Anders Muskens |
| `platform/powerpc/pci-pt/kernel.patch` (Linux kernel patch) | GPL version 2 only (`GPL-2.0-only`), as Linux | Anders Muskens |
| `third_party/basilisk/` (Basilisk II) | GPL version 2 or later | Christian Bauer and the Basilisk II authors |
| `macbox/macbox.c`, `macbox/basilisk/` | GPL version 2 or later | Anders Muskens; the parts ported from Basilisk II are by Christian Bauer and the Basilisk II authors, as each file says |
| `macbox/basilisk/font8x16.h` (glyphs from Linux `lib/fonts/font_8x16.c`) | GPL version 2 only | the Linux kernel authors |
| `tools/speed/kflush-test.c` (a copy of `macos_flush_user_040()` from `patches/kernel/0100`) | GPL version 2 only (`GPL-2.0-only`), as the patch | Anders Muskens |
| `tools/snowdrive/patches/` (patches to the Snow emulator) | the context lines are Snow's code, under the MIT licence; the changes are GPL version 2 or later | Thomas W. (Snow); Anders Muskens (the changes) |
| `third_party/monocypher/` (Monocypher 4.0.2: Ed25519 for the update repository, docs/update-repo.md) | 2-clause BSD or CC0 1.0, at the user's choice; both compatible with the GPL version 2 | Loup Vaillant, Michael Savage, Fabio Scotoni and the Monocypher authors |
| `desktop/src/finder_font_data.h` (derived from Liberation Sans) | SIL Open Font License 1.1 | see `rootfs/usr/share/licenses/finder-sans.txt` |
| `desktop/src/web_font_data.h` (Expedition Serif, Mono and Sans, derived from Liberation Serif, Mono and Sans 2.1.5) | SIL Open Font License 1.1 | see `rootfs/usr/share/licenses/web-fonts.txt` |
| `tools/qemu-*/` QEMU TCG plugins (`m68kcount.c`, `wakepath.c`, `pchits.c`, `m68kwake.c`) | GPL version 2 or later. They are our own code; they include QEMU's plugin API header `qemu-plugin.h` (GPL version 2 or later, the QEMU authors) from the local QEMU install at build time, and no copy of it is in this repository | Anders Muskens |
| `docs/branding/` (the Copland OS name, emblem, wordmark and desktop pictures) | not under the GPL: see [TRADEMARKS.md](TRADEMARKS.md) | Anders Muskens |

Because MacBox contains GPL version 2-only material, MacBox as built is
distributed under GPL version 2. Do not add code under GPL version 3 only,
or under any other licence that is incompatible with GPL version 2, to
this repository.

The build downloads Linux, BusyBox and other programs. They keep their
own licences.

Some hardware facts come from other projects' source and are written
down in our own words, with no code taken: the RasterOps ColorBoard 264
register addresses in kernel patches 0220 and 0222 come from MAME's
`src/devices/bus/nubus/nubus_cb264.cpp` (BSD-3-Clause, R. Belmont), as
the patches say.

## Contributions

Contributions are accepted under the
[Contributor Licence Agreement](CLA.md). Contributors keep the copyright
in their work. See [CONTRIBUTING.md](CONTRIBUTING.md).

## Apple software

This repository contains no Apple ROMs or system software, and Copland
OS is distributed without them. You install classic Mac OS from your own
media. "Apple", "Macintosh", "Mac OS" and related names are trademarks of
Apple Inc. Copland OS is an independent project, not affiliated with or
endorsed by Apple.
