# PDF Printer: printing from the Mac to PDF on Linux

Part C of [printing-spec.md](printing-spec.md) (section 3.4). "PDF Printer"
is a Chooser printer driver for System 7. Applications print to it as to
any printer; each page is recorded as a QuickDraw picture and handed to
macbox, which sends it to the Linux print service `macprintd` (part B).
`macprintd` turns the pictures into a PDF in the user's PDF folder.

```
application ──Printing Manager──▶ PDF Printer (PDEF 0/4/7, Mac code)
   PrOpenDoc / PrOpenPage ...        OpenPicture on the printing port
                                       │ PBControl on ".LinuxPrint"
                                       ▼
                          macbox: EMUL_OP 0x71ED (print_macbox.cpp)
                                       │ JOB, PAGE..., END / ABRT
                                       ▼
                   /run/macprint/socket (SOCK_SEQPACKET) ──▶ macprintd ──▶ PDF
```

| piece | where |
|---|---|
| driver file "PDF Printer" (`PRER`/`CPDF`) | `tools/pdfprinter/` → `out/pdfprinter/PDFPrinter.bin`, built by `tools/pdfprinter/build.sh` (Retro68) |
| macbox's `.LinuxPrint` driver and the socket client | `macbox/basilisk/print_macbox.cpp`, `macbox/macprint_client.h` (packets), `macbox/print_proto.h` (the Mac-side calls) |
| install | `scripts/install-mac-apps.sh` puts it in `System Folder:Extensions` |
| tests | `tools/pdfprinter/test_bridge.c` (host), `tools/pdfprinter/qemu-test.py` with `tools/pdfprinter/fakeprintd.c` (QEMU) |

## Using it

Install it into a Mac disk like the other Mac programs
(`scripts/install-mac-apps.sh`, or `... IMAGE.dsk`), start the Mac, open
the **Chooser** from the Apple menu and click **PDF Printer**. Close the
Chooser; System 7 asks to choose Page Setup in the open applications.
Page Setup offers US Letter or A4, portrait or landscape; Print offers all
pages or a range. The PDF appears in the folder `macprintd` writes to
(`~/Documents/Printed` unless the Printers control panel says otherwise).

Every page is 72 dpi with an imageable area 18 points (a quarter inch)
inside the paper, as on most printers of the time.

Outside macbox (a real Mac with plain Mac OS) the driver loads, but
printing stops at `PrOpenDoc` with an alert that it needs Copland's macbox.

## The driver file

Built from C with Retro68 (`m68k-apple-macos-gcc`), but not linked as a
Retro68 program. Each code resource is one flat block of
position-independent code (`-m68020 -mpcrel`, own linker script
`pdef.ld`, no runtime library): the Printing Manager loads PDEFs from the
printer file, may purge them after a call and load them elsewhere next
time, so nothing in them may be relocated at load time, and there are no
globals. `build.sh` refuses a link with absolute relocations or writable
data. State lives where the Printing Manager keeps it: the print record,
the printing port and the dialog record.

Resources:

| resource | what |
|---|---|
| `PDEF` 0 | the document loop: `PrOpenDoc` (+0), `PrCloseDoc` (+4), `PrOpenPage` (+8), `PrClosePage` (+12) |
| `PDEF` 1, 2, 3 | the same code: the glue picks `bJDocLoop & 3`; our records say draft (0), but a record left over from a spooling driver may say 1 |
| `PDEF` 4 | `PrintDefault` (+0), `PrStlDialog` (+4), `PrJobDialog` (+8), `PrStlInit` (+12), `PrJobInit` (+16), `PrDlgMain` (+20), `PrValidate` (+24), `PrJobMerge` (+28) |
| `PDEF` 5 | `PrPicFile`: accepts and returns (never called: the record does not ask for spooling) |
| `PDEF` 7 | `PrGeneral` |
| `DRVR` -8192 `.Print` | the device driver `PrOpen` opens (`PrDrvrOpen`). Open/Close succeed, writes and the low-level `PrCtlCall` controls are accepted and dropped, Status answers `statusErr` |
| `PACK` -4096 | the Chooser's device package: flags 0 (no AppleTalk, no ports, no list, no buttons), answers `noErr` to any message |
| `DLOG`/`DITL` -8192, -8191 | Page Setup, Print (invisible until `PrDlgMain` shows them, so applications can append items) |
| `ALRT`/`DITL` -8190 | the error alert (^0 = macbox's text, ^1 = the error number) |
| `STR ` -8191, -4096 | the driver's name; the Chooser's description |
| `ICN#` -4080, -4096, 128; `ics#` -4080, 128 | the Chooser's and the Finder's icon (`make-icon.py`) |
| `BNDL`/`FREF` 128, `CPDF` 0, `vers` 1 | Finder bundle and version |

Each PDEF starts with its jump table (`entry.S`): one `bra.w` per routine at
the offset in the low byte of the routine's Printing Manager selector (the
selectors are in Retro68's `Multiverse.h`, for example `PrJobInit` =
`$44040410`: PDEF 4, 4 bytes of parameters, offset `$10`). The routines are
ordinary Pascal functions; Retro68's gcc names them in capitals.

### Printing a document (PDEF 0)

- **PrOpenDoc** validates the record, makes the printing port (a
  `CGrafPort` with Color QuickDraw, else a `GrafPort`, in the 178-byte
  `TPrPort`, allocated unless the application passes one) and a small state
  block (pointer in `TPrPort.spare[0]`). The port's coordinates are the
  paper's (`rPaper`, so the imageable area starts at 0,0); `visRgn` and
  `clipRgn` are the whole paper, because applications cull their drawing
  against `visRgn`. The port's pixel map has bounds far outside the page
  and a 64-byte buffer, so QuickDraw clips every drawing operation away
  while still recording it. It opens `.LinuxPrint` (macbox's driver), sends
  `JOB` (the front window's title as the job name, the application's name,
  the page size in points) and remembers the page range from the Print
  dialog; it sets the record's range back to 1-9999 so applications that
  skip pages themselves print all of them and the driver drops those
  outside the range.
- **PrOpenPage** opens a picture whose frame is the paper (or the
  application's `pPageFrame`): `OpenPicture` also hides the pen until
  `ClosePicture`.
- **PrClosePage** closes the picture and, if the page is in the range,
  hands it to macbox (`PRN_CS_PAGE`: the locked picture's address and
  size), then disposes of it.
- **PrCloseDoc** sends `END` (or `ABRT` after an error, a cancel or with no
  page sent), closes the port and frees what PrOpenDoc allocated.

The pictures are ordinary version 2 PICTs (`OpenPicture` on a colour port)
with `picFrame` = the paper in port coordinates, for US Letter portrait
(-18,-18)-(774,594). The PDF page is the frame's size; the frame's top
left is the page's top left.

Errors: the first one stops the job. The driver shows its alert once, with
macbox's text (for example "The Linux print service is not running") and
sets `PrError` to `iPrAbort`, which applications take as a quiet cancel.

### The dialogs (PDEF 4)

`PrStlInit` and `PrJobInit` make a `TPrDlg` from our `DLOG`, fill in the
current settings and set `pItemProc` (ours handles the radio buttons, the
page numbers, OK and Cancel) and `pFltrProc` (the Dialog Manager's
standard filter, with `SetDialogDefaultItem`/`SetDialogCancelItem`: Return
and Enter, Escape and Command-period, the default button's outline).
`PrDlgMain` calls the init routine it is given (ours, or the
application's, which calls ours and appends items), shows the dialog and
calls `pItemProc` for each item until `fDone`. The PDEF is locked from the
init call to the end of `PrDlgMain`, since the dialog record points into
it. `PrStlDialog` and `PrJobDialog` are `PrDlgMain` with our own init.

`PrintDefault` and `PrValidate` keep our settings in the record:
`iPrVersion` 1, `prStl.wDev` and `prInfo.iDev` `$6400` (our own device
number: not 3, which tells applications that the printer speaks
PostScript), `printX[0..1]` = `'CPDF'`, `printX[2]` paper (0 Letter, 1 A4),
`printX[3]` landscape. A record that is not ours becomes the defaults
(Letter, portrait); `PrValidate` answers whether it changed anything.

### PrGeneral (PDEF 7)

| opcode | answer |
|---|---|
| `getRslDataOp` (4) | one resolution, 72 x 72 dpi (`iRgType` 1) |
| `setRslOp` (5) | 72 x 72 accepted, anything else `noSuchRsl` |
| `draftBitsOp`, `noDraftBitsOp` (6, 7) | accepted; nothing changes |
| `getRotnOp` (8) | landscape or not, from the record |
| anything else | `iError` = `opNotImpl`, nothing else touched |

## macbox: `.LinuxPrint` and the socket

macbox installs a small driver `.LinuxPrint` next to `.LinuxPTY` and
`.LinuxToolbox`: Open succeeds, Prime and Status fail, Control is
**EMUL_OP `0x71ED`**, Close is **EMUL_OP `0x71EE`** (abandons an open job),
followed by the same I/O return as `.LinuxToolbox`'s stub. These are the
next numbers after the Remote Toolbox's `0x71E8`-`0x71EC`; `0x71F0`,
`0x71F1`, `0x71FC` and `0x71FE` are taken, `0x71EF` stays free. The stub
source:

```
op_open:    moveq #0,d0 ; rts
op_prime:   moveq #-50,d0 ; bra.s ioreturn
op_control: .short 0x71ed ; cmp.w #1,$1a(a0) ; bne.s ioreturn ; rts
op_status:  moveq #-18,d0
ioreturn:   (immediate: ioResult = d0; else jIODone)
op_close:   .short 0x71ee ; rts
```

Control calls (`macbox/print_proto.h`; csParam offsets):

| csCode | in | out |
|---|---|---|
| 128 `PRN_CS_JOB` | +0 ptr to the 144-byte job block, +4 its length | |
| 129 `PRN_CS_PAGE` | +0 ptr to the PICT, +4 its length | |
| 130 `PRN_CS_END` | | +8 the service's job id |
| 131 `PRN_CS_ABORT` | | |
| 132 `PRN_CS_ERRTEXT` | +0 buffer, +4 its size | the last error's text (Pascal string, MacRoman) |
| 133 `PRN_CS_HELLO` | | +8 `'MBPR'`, +12 version 1 |

Every address and length from the Mac is checked against Mac RAM before
anything is read; the job's strings are read byte by byte up to their field
size and converted from MacRoman to UTF-8 (control characters become
spaces). The picture is sent straight from Mac RAM. Limits from the spec:
500 pages and 64 MB per job (`memFullErr` and `ABRT` beyond them). A `JOB`
while a job is open (the application quit in the middle) sends `ABRT`
first.

The packets (`macbox/macprint_client.h`, spec 3.1): an 8-byte header (the
type's four ASCII characters in order, then a native `uint32_t` with the
body's length, bit 31 for a continuation), at most 64 KB. A page larger
than 60 KB is split into `PAGE` packets of 60 KB, the first with bit 31
clear, the rest with it set. `END` waits up to 30 s for `OK  ` (job id) or
`ERR ` (its text goes into the alert); sends give up after 10 s
(`SO_SNDTIMEO`). Everything runs on the Mac thread inside the EMUL_OP, so
the Mac waits while a page is sent.

### The sandbox

Once macbox is locked down, seccomp refuses `socket(AF_UNIX)`
([sandbox.md](sandbox.md) 2.3), and `macprintd` takes the user from
`SO_PEERCRED` when the client connects. So `PrintPrepare()` runs after
`MacboxDropPrivileges()` and before `MacboxSandboxLock()`: as the user, it
makes four seqpacket sockets and connects the first if the service is
already running. A job uses that connection as long as it lasts (several
jobs one after another on one connection); if it is not there or broke
(`macprintd` restarted), the next spare socket is connected — `connect()`
stays allowed for slirp, and a failed `connect()` on a Unix socket leaves
it usable. After four broken connections the Mac must be restarted to
print. No sandbox rule changed. What the spare sockets give Mac code is a
`connect()` to seqpacket listeners it can reach: the print service, and
the desktop's socket, which already refuses a second client from a box.
`MACBOX_PRINT=off` (environment) turns it all off; `MACBOX_PRINT=/path`
uses another socket (tests).

## Tests

- **Host** (`tools/pdfprinter/build.sh` runs it; `cc` on macOS, also run
  in the Linux build container): packet layout, UTF-8 cut at a character
  boundary, reply parsing (OK, ERR, truncated, garbage). On Linux also a
  whole job through a `SOCK_SEQPACKET` socket pair to a fake service
  thread: a 150,000-byte page arrives as three packets (two
  continuations) and reassembles exactly, a second job on the same
  connection, `END`'s timeout and a closed peer.
- **QEMU** (`tools/pdfprinter/qemu-test.py`): boots the q800 with
  `macbox rootshell` from a copy of `images/system753.dsk` with PDF
  Printer installed, runs `fakeprintd` (a stand-in for `macprintd` that
  stores what it receives) in the guest, opens the Chooser with `mactool
  apple Chooser`, finds the PDF Printer icon by its bitmap and clicks it,
  prints a typed line from SimpleText with Command-P and Return, and checks
  the packets and the page.

Results: see [Results](#results).

## Results

2026-12-21, QEMU q800 (128 MB, System 7.5.3 from `images/system753.dsk`),
macbox with every sandbox layer on, `fakeprintd` in place of `macprintd`
(part B was not there yet). A QEMU run says nothing about speed on a real
Mac.

| test | result |
|---|---|
| host `test_bridge` (macOS: packets; Linux container: packets and socket pair) | pass |
| `qemu-test.py`: `.LinuxPrint` installed (unit 60), Chooser shows PDF Printer with its icon, selecting it and closing the Chooser gives System 7's "You have changed your current printer" | pass |
| SimpleText, Command-P, our Print dialog, Return: `JOB` (612 x 792, name "untitled", app "SimpleText", uid 501 = the Mac's user, not root), one `PAGE` of 192 bytes, `END` answered `OK` | 12/12 pass |
| the page: a version 2 PICT, frame (-18,-18)-(774,594), the typed line as `LongText` in Geneva 12, SimpleText's "- 1 -" footer | pass (`out/pdfprinter-qemu/page-1.pict`) |
| by hand: Page Setup (A4, landscape) then Print: `JOB` 842 x 595, frame (-18,-18)-(577,824); second job on the same connection | pass |
| by hand: pages 2 to 3 of a three-page SimpleText document: two `PAGE`s, "page two" and "page three" | pass |
| by hand: print with the service stopped: our alert "The Linux print service is not running (/run/macprint/socket: Connection refused). (-28)", SimpleText carries on; service started again, next print connects a spare socket and works | pass |
| by hand: ClarisWorks 2 word processor: Print dialog, one page, text in Helvetica, name "Untitled 1 (WP)" | pass |
| macbox connected at start-up (service already running) and later (service started after macbox) | both seen |
| `seccomp refused` in macbox's log during all of the above | none |

Not tried: Photoshop and other applications' `PrGeneral` calls, a real
Mac, an application that appends items to the dialogs, very large pages
(several 60 KB packets were only tested on the host).

## Not done

- No status window or Command-period during printing (pages are recorded
  in memory and sent at once; a long document shows only the watch).
- Copies are always 1 (it is a PDF).
- The low-level `PrCtlCall` text streaming (`iPrDevCtl`, `iPrIOCtl`) is
  dropped: an application that prints only that way gets empty pages.
- PostScript in picture comments (`PostScriptBegin` and friends) is
  recorded in the picture; the converter drops it (spec 3.3). The record
  does not say LaserWriter, so applications send QuickDraw.
- Background printing and the Print Monitor are not involved.
- The Chooser shows an empty list on the right for PDF Printer: the
  device package uses none of the Chooser's lists or ports. Filling it
  (with, say, the PDF folder) would need the package's list messages.
