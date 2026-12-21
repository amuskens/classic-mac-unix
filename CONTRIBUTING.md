# Contributing to Copland OS

Thank you for helping. Copland OS is a community project, maintained by
Anders Muskens, who decides what is merged. Help is especially welcome
from people with 68k Macs or a Power Mac G4 who can test on real
hardware.

## Before your first pull request

Read the [Contributor Licence Agreement](CLA.md) and agree to it in a
comment on your first pull request. You keep the copyright in your work.
The agreement lets the project use and license it, and it promises that
accepted work stays available as open source. A pull request cannot be
merged until the agreement is recorded.

## Licences

- New code is under the GNU General Public License, version 2 or later
  (see [COPYRIGHT.md](COPYRIGHT.md)). Start new source files with
  `SPDX-License-Identifier: GPL-2.0-or-later`.
- Kernel patches in `patches/kernel/` are under GPL version 2 only, as
  Linux is.
- Do not add code under GPL version 3 only, or under any licence that is
  incompatible with GPL version 2. If you bring in code from elsewhere,
  say where it comes from and under which licence, and add it to the table
  in [COPYRIGHT.md](COPYRIGHT.md).
- Never add Apple ROMs, system software or other copyrighted programs.
  The build scripts use only what they find on your own machine.

## How work is organised

- One topic per branch, named by area and topic, such as
  `macbox/low-depth-video` or `desktop/...`.
- Open every pull request against `main`.
- Write each commit subject as one plain sentence that says what changed.
  Put the reason and the trade-offs in the body.
- In the pull request, say what you tested and on what: host tests, QEMU,
  Snow or which real Mac. A QEMU timing is not a measurement of a real
  68k Mac.
- Kernel changes go in `patches/kernel/` as numbered patches. Keep the
  portable C reference beside any m68k assembly fast path (see
  [docs/desktop-portability.md](docs/desktop-portability.md)).

[CLAUDE.md](CLAUDE.md) has the same rules in more detail. It is written
for the AI assistants that work on the project, but it applies to
everyone.

## The name

The Copland OS name and emblem are covered by [TRADEMARKS.md](TRADEMARKS.md).
