# Printing and the remaining Control Panels: specification

Status: approved by the owner on 2026-12-21 ("go ahead and execute your
plan"). This page fixes the interfaces that the four workstreams share.
Each stream changes only its own files and opens its own pull request
against `main`.

Supersedes the printing plan in [roadmap.md](roadmap.md) section 4 in one
respect: PDF is made on Linux, but from QuickDraw pages, not from
PostScript. A PDF library cannot read PostScript (that needs an
interpreter such as Ghostscript, too heavy for a 68030), so the PDF
Printer captures each page while it is still QuickDraw.

## 1. What the user sees

- **Chooser on the Mac** lists two kinds of printer:
  - **PDF Printer**: our own Chooser driver. Printing makes a PDF on Linux,
    in the user's PDF folder (default `~/Documents/Printed`).
  - **Linux Printer** (and any other name the admin gives), on AppleTalk
    through the Mac's own LaserWriter 8 driver. The PostScript goes to the
    printer chosen in the Printers control panel, unchanged.
- **Printers control panel on Linux** (native desktop panel): the printer
  list, the default printer, adding a network printer, the PDF folder, and
  the print queue with Cancel.
- **More native Control Panels**: Energy Saver, Sharing, Region (number,
  date and sort formats), Apple Menu Options, and an alert sound choice
  in Sound.

## 2. Workstreams and branches

| Stream | Branch | Owns |
| --- | --- | --- |
| A. Control panels | `desktop/control-panels-printers` | `desktop/src/panels.*`, `prefs.*`, `panel_icons.h`, `wm.c` panel list, tests, `docs/control-panels.md` |
| B. Print service and PDF | `print/macprintd` | new `print/` directory: `macprintd`, `macprint` CLI, the C++ PICT-to-PDF converter, host tests, rootfs init script, `docs/printing.md` |
| C. PDF Printer driver | `macbox/pdf-printer` | new `tools/pdfprinter/` (68k driver, Retro68), `macbox/basilisk/print_macbox.cpp`, guest disk install, macbox sandbox rule |
| D. AppleTalk printing | `macbox/appletalk-print` | macbox AppleTalk frame routing, Linux AppleTalk setup, `papd`/`atalkd` build for m68k, rootfs init script |

B defines the socket protocol below; C and D are clients of it. A reads
and writes the configuration files below and talks to the same socket.

## 3. Shared interfaces

### 3.1 The print service, `macprintd`

- Runs as root from `rootfs/etc/init.d/S47macprint`, listens on
  `/run/macprint/socket` (`SOCK_SEQPACKET`, mode 0666). It reads the
  client's uid with `SO_PEERCRED` and never trusts a uid in a message.
- Writes a user's PDF with that user's rights (`setfsuid`/`setfsgid` or a
  forked child), into a folder the user owns, without following symlinks.
- Converts and sends at low priority (`nice 10`); one job at a time.
- Spool: `/var/spool/macprint/` (root, 0700), one directory per job.

Messages are packets that start with a 4-byte type and a 4-byte length
(big-endian is not required: both ends are the same Linux machine; use
native order and `uint32_t`).

| Type | From | Body |
| --- | --- | --- |
| `JOB ` | client | `struct { uint32 kind; uint32 pages_hint; int32 page_w, page_h; char name[64]; char app[32]; char printer[32]; }`. kind 1 = PICT pages, 2 = PostScript, 3 = PDF. Page size in points (1/72 inch). Empty printer = default for kind 1 is the PDF printer, for kind 2 the default network printer. |
| `PAGE` | client | One whole PICT (version 1 or 2, without the 512-byte file header) for kind 1. |
| `DATA` | client | Up to 60 KB of the PostScript or PDF stream for kinds 2 and 3. |
| `END ` | client | Ends the job; the service answers `OK  ` with the job id, or `ERR ` with a message. |
| `ABRT` | client | Abandons the job. |
| `LIST` | client | Answer: one `ITEM` packet per job (`id, uid, state, pages, name, printer`), then `END `. Root sees all jobs, others their own. |
| `CNCL` | client | `uint32 id`. The owner or root may cancel. |

Packets are at most 64 KB. A PICT larger than that is sent as several
`PAGE` packets whose first carries flag bit 31 of the length word clear and
the rest set (continuation). Limits: 64 MB per job, 500 pages, 8 queued
jobs per user.

### 3.2 Configuration

- System printers, `/etc/macprint/printers.conf` (root, 0644), edited by
  the Printers panel only for an administrator (through the existing
  privileged helper the panels already use for the clock):

  ```
  # name        kind     address
  printer PDF   pdf      -
  printer Office ipp     ipp://192.168.0.50/ipp/print
  printer Laser  socket  192.168.0.51:9100
  printer Lab    lpd     lpd://server/queue
  default Office
  appletalk "Linux Printer" Office
  ```

  `appletalk NAME PRINTER` publishes NAME on AppleTalk (stream D) and sends
  its jobs to PRINTER.
- Per user, `~/.macprint` (0600): `pdf_folder PATH` and `open_pdf 0|1`
  (show the PDF in the Finder when it is done).
- The `macprint` command line: `macprint list`, `macprint cancel ID`,
  `macprint send [-P printer] FILE` (PDF or PostScript), for tests and
  scripts.

### 3.3 PICT to PDF

C++17, no dependencies beyond zlib (Flate for content streams and images),
integer arithmetic, no exceptions or RTTI on m68k. A minimal PDF writer of
our own (objects, xref, Flate, standard 14 fonts, image XObjects).

Covered QuickDraw opcodes, first round: clip, pen size and pattern (solid
black, white and the grays as fills), fore and back colour, RGB colours,
lines, rectangles, rounded rectangles, ovals, arcs, polygons, regions (as
bitmaps), text (`LongText`, `DHText`, `DVText`, `DHDVText`) with font,
face, size and mode, `BitsRect`/`BitsRgn`/`PackBitsRect`/`PackBitsRgn`/
`DirectBitsRect` (1, 2, 4, 8, 16, 32 bit), comments (ignored), and
`LongComment` PostScript (dropped, with a note in the log).

Fonts: Times, Helvetica, Courier and Symbol (and Mac names that map to
them: New York, Geneva, Monaco, Chicago) use the standard PDF fonts with
WinAnsi re-encoding from MacRoman; other fonts fall back to Helvetica of
the same size. Unknown opcodes are skipped by their size where the format
allows; otherwise the page ends with a note.

### 3.4 macbox, the PDF Printer driver

- A Chooser driver file "PDF Printer" (type `PRER`, creator `CPDF`) built
  with Retro68 into `out/pdfprinter/`, installed into each guest disk's
  Extensions folder by the existing app installer.
- It implements the Printing Manager calls (`PrOpenDoc`, `PrOpenPage`,
  `PrClosePage`, `PrCloseDoc`, `PrintDefault`, `PrValidate`, `PrStlDialog`,
  `PrJobDialog`, `PrDlgMain`, `PrGeneral` as far as applications need) with
  US Letter and A4 page setups at 72 dpi, and records each page with
  `OpenPicture` on its printing port.
- At `PrClosePage` it hands the picture to macbox through new EMUL_OPs
  (next free range after Remote Toolbox's `0x71E8`-`0x71EC`; check
  `third_party/basilisk` for collisions). macbox sends it to `macprintd`
  as a `PAGE`; `PrOpenDoc` and `PrCloseDoc` map to `JOB ` and `END `.
- macbox opens the socket before its sandbox closes, or the sandbox allows
  exactly that `connect`.

### 3.5 AppleTalk

- macbox keeps slirp for IP. In its Ethernet glue, AppleTalk frames
  (802.3 with SNAP for EtherTalk Phase 2: DDP `0x809B`, AARP `0x80F3`) go
  to a per-session tap device instead of slirp, and frames from the tap
  come back to the Mac. Nothing else crosses.
- Linux runs AppleTalk on that link (`CONFIG_ATALK` is already on) with
  `atalkd` and `papd` (netatalk 2.x, only those two programs, built for
  m68k; or an equivalent small `papd` if netatalk will not build or is too
  large). `papd` publishes the `appletalk` names from `printers.conf` and
  hands each job to `macprintd` as kind 2.
- The link is private to the machine: never bridged to a real interface.

## 4. Testing

- Host: PICT-to-PDF round trips on synthetic PICTs (generated in the test),
  PDF syntax checked by a small parser in the test and, when present on
  the host, by `qpdf --check`; socket protocol, permissions and limits of
  `macprintd`; panel layout and behaviour in `test_render`.
- QEMU: print from SimpleText to the PDF Printer and find the PDF; choose
  Linux Printer in the Chooser and see the PostScript arrive (a `socket`
  printer pointing at a listener on the host).
- Not testable here: a real network printer, and timing on a real Mac.
