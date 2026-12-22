# Printing: the print service

This is part B of [printing-spec.md](printing-spec.md): `macprintd`, the
service that takes print jobs from the Macs and from the `macprint`
command, turns QuickDraw pictures into PDF and sends jobs to network
printers. The Printers control panel (part A, `desktop/src/printconf.c`),
the PDF Printer driver (part C, `macbox/macprint_client.h`) and AppleTalk
(part D) talk to it through the socket protocol below.

Source: `print/` (C++17, no libraries beyond the C library). Build:
`make -C print` in the build container (m68k, static) or
`scripts/build-in-container.sh`, which installs it as `/usr/bin/macprintd`
with `/usr/bin/macprint` as a link to the same file.

## The service

`/etc/init.d/S47macprint` starts `macprintd` as root at boot; it puts
itself in the background and writes its log to `/var/log/macprint.log`
(256 KB, then it is moved to `macprint.log.old`). `/etc/init.d/shutdown`
stops it before `/` goes read-only.

```
macprintd [-f] [-t] [-T] [-S socket] [-d spool] [-c printers.conf]
          [-p passwd] [-l logfile] [-B spool-MB]
```

With nothing to print, `macprintd` sleeps until a client connects or a
child exits. It wakes on a timer only for a deadline: a client that
has been silent in the middle of a job for 10 minutes, a failed job
that leaves the list after 10 minutes, or a queued job whose worker
could not start (every second). It used to wake every second, which
cost about 0.5% of a 16 MHz 68030. `-t`, or the file
`/etc/macprint/tick` for the boot script, wakes it every second again.

`-f` stays in the foreground, `-t` wakes every second, `-T` is the test mode (runs without root, for
the host tests: no setfsuid, no nobody), `-S -d -c -p -l` change the paths
(default `/run/macprint/socket`, `/var/spool/macprint`,
`/etc/macprint/printers.conf`, `/etc/passwd`, `/var/log/macprint.log`), and
`-B` the spool budget (default 192 MB).

### Processes and rights

- **The daemon** (root) only reads packet headers and the `JOB ` body,
  stores each job's data in its own spool folder
  (`/var/spool/macprint/ID/`, root, 0700) and keeps the queue. It never
  parses pictures or talks to printers. It refuses `/run/macprint` or the
  spool if they are not root's own folders, and empties the spool at
  start (jobs do not survive a restart).
- **One worker per job**, one job at a time, `nice 10`, in its own process
  group so `CNCL` can stop all of it.
  - For the PDF printer it takes the user's rights for every file
    operation (`setfsuid`/`setfsgid`) and opens the home folder and each
    part of the PDF folder with `O_NOFOLLOW` (a symlink anywhere on the
    way is refused), makes missing folders with mode 0755, checks that the
    last folder belongs to the user, writes `.macprint-ID.part` with
    `O_EXCL|O_NOFOLLOW`, `fsync`s it and renames it to the final name with
    `renameat2(RENAME_NOREPLACE)` (or `linkat` where that is missing). The
    name is the document name made safe (no `/`, no leading dot, at most
    120 bytes of whole UTF-8 characters, `.pdf` added); if it exists,
    `Name 2.pdf`, `Name 3.pdf` and so on.
  - **The converter** (PICT to PDF) is a child that runs as `nobody`
    (65534) with `no_new_privs`, resource limits (CPU 3600 s, file size
    512 MB, address space the job plus 96 MB, 5 open files) and a seccomp
    allowlist (read, write, close, memory, lseek, fstat, signals, time,
    exit; nothing that opens files or sockets). It gets the spooled job
    `mmap`ed and the PDF file descriptor, and only writes.
  - **The sender** (network printers) is a child that runs as `nobody` with
    `no_new_privs`, with only the job file and a message pipe open.
- **Limits**: 64 MB per job, 500 pages, 8 unfinished jobs per user, 60 in
  all, 32 clients at a time, a client that sends nothing for 10 minutes is
  dropped, and the spool budget (192 MB) over all jobs.

## Configuration

### `/etc/macprint/printers.conf` (root, 0644)

```
# name         kind    address
printer PDF    pdf     -
printer Office ipp     ipp://192.168.0.50/ipp/print
printer Laser  socket  192.168.0.51:9100
printer Lab    lpd     lpd://server/queue
default Office
appletalk "Linux Printer" Office
```

Names with spaces are quoted. Kinds:

| Kind | Address | What is sent |
| --- | --- | --- |
| `pdf` | `-` | Nothing: the PDF goes into the user's PDF folder. |
| `ipp` | `ipp://host[:631]/path` (or `http://`) | IPP/1.1 `Print-Job` over plain HTTP. PICT jobs as `application/pdf`, PostScript as `application/postscript`, PDF as `application/pdf`. |
| `socket` | `host[:9100]` | The document as is (raw, "JetDirect"). |
| `lpd` | `lpd://host[:515]/queue` | RFC 1179: control file first, then the data file. |

`default NAME` is the default for PostScript and PDF jobs; PICT jobs with
no printer go to the PDF printer. A PDF printer named `PDF` is always
there, even without the file. `appletalk NAME PRINTER` is for macpapd
(part D); macprintd accepts the line and does nothing with it. The file is
read again for every job, so changes take effect without a restart.

A PICT job for a `socket` or `lpd` printer is refused with "this printer
takes PostScript or PDF; print to an IPP printer or to PDF": nothing on
this machine turns PDF into a printer's language. `ipps://` and `https://`
are refused (no TLS).

### `~/.macprint` (the user's, 0600)

```
pdf_folder Documents/Printed
open_pdf 1
```

`pdf_folder` is relative to the home folder (also `~/...`) or absolute;
the default is `~/Documents/Printed`. The folder must belong to the user.
`open_pdf` is read but **not done yet** (showing the PDF in the Finder
needs the Finder side).

## The protocol

`/run/macprint/socket`, `SOCK_SEQPACKET`, mode 0666. The C header is
[`print/macprint_proto.h`](../print/macprint_proto.h). It is spec 3.1 with
these details fixed, all compatible with the spec and with the clients of
parts A and C:

- **Header**: `char type[4]` (the four ASCII bytes in order, so on m68k it
  is also the `uint32_t` `'JOB '`), then `uint32_t len`, native order: the
  length of the body after the 8-byte header. The daemon also accepts
  `len` equal to the whole packet (body + 8); a packet whose `len` fits
  neither is an error. Packets are at most 65536 bytes including the
  header.
- **A connection carries any number of jobs**, one after the other
  (`JOB `...`END `, `JOB `...`END `), and `LIST`/`CNCL` between them. The
  daemon closes a connection only on a malformed packet or after 10
  minutes without one.
- **`JOB `**: 144 bytes as in the spec. `page_w`/`page_h` 0 means the PICT's
  own frame. Strings may be MacRoman or UTF-8 (valid UTF-8 is kept, other
  bytes are read as MacRoman); control characters become spaces. `name` is
  the PDF's file name and title, `app` its Creator.
- **`PAGE`**: a whole PICT (without the 512-byte file header; the daemon
  also takes one with it). A longer PICT continues in further `PAGE`
  packets with bit 31 of `len` set. A kind 1 job without pages is an error
  at `END `.
- **`DATA`**: at most 61440 bytes of body (60 KB).
- **`END `**: the only answer for a job: `OK  ` with `uint32_t id`, or
  `ERR ` with the reason. Errors in `JOB `, `PAGE` or `DATA` (wrong kind,
  unknown printer, limits) are kept and answered at `END `; after one, the
  rest of the job is read and dropped. A client sends a whole job and reads
  one answer.
- **`ERR `** body: UTF-8 text with its NUL, the NUL counted in `len`.
- **`ABRT`**: drops the job being sent; no answer.
- **`LIST`**: one `ITEM` per job, then `END ` with an empty body. `ITEM` is
  112 bytes: `uint32 id, uid, state, pages; char name[64]; char
  printer[32]` (UTF-8, NUL-padded). States: 0 still being sent, 1 waiting
  in the queue, 2 printing, 3 failed (the Printers panel shows Sending,
  Waiting, Printing, Failed). A finished job leaves the list; a failed one
  stays for 10 minutes, and `CNCL` on it removes it. Root sees every job,
  others their own.
- **`CNCL`** `uint32 id`: `OK  ` with the id, or `ERR ` "no such job" (also
  for someone else's job, so others' job ids are not confirmed). Owner or
  root. A job that is printing is stopped.
- An unknown type gets `ERR ` and the connection stays; a packet with a
  bad length or a truncated header gets `ERR ` and the connection is
  closed. A second `JOB ` before `END ` is an error.

## The `macprint` command

```
macprint list
macprint cancel ID
macprint send [-P printer] [-J name] [-s WxH] FILE
macprint pict2pdf IN.pict OUT.pdf [WxH]
```

`send` finds the kind from the file (`%PDF`, `%!`, else a PICT, with or
without the 512-byte header) and streams it; `-s` gives the page size in
points for a PICT. `MACPRINT_SOCKET` changes the socket path. `pict2pdf`
converts without the service (for tests and scripts; it runs the
converter in the calling process, without the sandbox).

## PICT to PDF

The converter reads PICT version 1 and 2 (also the extended version 2
header with its resolution) and writes PDF 1.4 with Flate-compressed
content and images, with integer arithmetic only (paths in 1/64 point).

**The page.** The picture's frame goes to the top left of the page 1:1 at
72 dpi; a frame larger than the page is scaled down to fit. The PDF Printer
records the whole paper as the frame, e.g. (-18,-18)-(774,594) for US
Letter with the printable area at (0,0), and sends the paper size as the
page size, so the paper maps onto the page exactly. An extended v2
header's resolution is honoured (a 144 dpi picture comes out at half
size).

**Covered**

| Group | Opcodes |
| --- | --- |
| State | `Clip` (rectangle or region, as a clip path), `BkPat`, `PnPat`, `FillPat`, `BkPixPat`, `PnPixPat`, `FillPixPat`, `PnSize`, `PnMode`, `OvSize`, `Origin`, `FgColor`, `BkColor`, `RGBFgCol`, `RGBBkCol`, `HiliteMode`/`HiliteColor`/`OpColor`/`DefHilite` (read, ignored), `Version`, `HeaderOp` |
| Text state | `TxFont`, `FontName`, `TxFace`, `TxMode`, `TxSize`, `SpExtra`, `PnLocHFrac`, `ChExtra`, `TxRatio` |
| Lines | `Line`, `LineFrom`, `ShortLine`, `ShortLineFrom` (the pen is a rectangle, as in QuickDraw) |
| Shapes | rectangles, rounded rectangles, ovals, arcs, polygons, regions: frame, paint, erase, fill (and the `Same...` forms) |
| Text | `LongText`, `DHText`, `DVText`, `DHDVText` |
| Bitmaps | `BitsRect`, `BitsRgn`, `PackBitsRect`, `PackBitsRgn`, `DirectBitsRect`, `DirectBitsRgn`: 1, 2, 4, 8, 16 and 32 bits, pack types 0 to 4, colour tables, source rectangles, `srcOr`-like modes as masks, region clips |
| Other | `ShortComment`, `LongComment` (PostScript comments 190 to 196 are dropped with a note), `OpEndPic`; reserved opcodes are skipped by the sizes in Inside Macintosh: Imaging With QuickDraw, A-58 |

**Patterns.** PDF has no QuickDraw patterns: a pattern becomes the grey
(or the mix of fore and back colour) of its share of set bits; `ppat`
pixel patterns become their average colour. Black, white and the greys
come out right; hatching and textures come out as flat tones.

**Fonts.** Times, Helvetica, Courier and Symbol with bold and italic map
to the standard 14 PDF fonts; New York goes to Times, Geneva, Chicago and
Arial to Helvetica, Monaco to Courier, every other font to Helvetica of the
same size. Text is re-encoded from MacRoman to WinAnsi (with a
`Differences` array for fi, fl, dotless i and the accents WinAnsi lacks);
the Mac's maths characters (≠ ∞ ≤ ≥ ∂ ∑ ∏ π ∫ Ω √ ≈ ∆ ◊) switch to the
Symbol font for that character. Outline and shadow are drawn as stroked
text (shadow offset by one point), underline as a bar under an estimated
width; `srcXor` text is left out.

**Not covered (known gaps)**

- Transfer modes other than copy and or: `srcXor`, `srcBic`, the `notSrc`
  modes, the arithmetic modes and `invert` shapes are drawn as copy or
  left out (with a note in the log). Hilite is ignored.
- Text widths: the PDF font's widths are used, not the Mac font's, so a
  line set in Geneva can come out a little longer or shorter than on the
  screen; the positions from `DHText`/`DVText` are kept.
- Regions with more than 20000 rectangles or 1024 spans per row are drawn
  as their bounding box.
- Embedded PostScript in comments (the LaserWriter's way of printing
  through QuickDraw) is dropped; what QuickDraw draws next to it is used.
- QuickTime opcodes (0x8200, 0x8201) are skipped.
- No font embedding; fonts other than the four families come out in
  Helvetica.

**Limits.** At most 16384 pixels each way in an image, 4 million opcodes
per page, and a content stream of 15 MB per page; past that the page ends
with a note. Every length and offset in the picture is checked against the
data and every multiplication against overflow; a damaged picture ends its
page and the PDF is still complete.

**Why not zlib.** The spec allows zlib, but there is no m68k zlib in the
build container or the root file system (the linux-apps builds fetch one
for their own use only). A small deflate of our own
(`print/src/deflate.cpp`, about 300 lines: LZ77 with hash chains and fixed
Huffman codes, stored blocks when those are smaller) keeps `macprintd` one
static file with nothing vendored. It compresses QuickDraw content
streams and 1-bit images about as well as zlib's fast levels; zlib's
dynamic Huffman codes would save some more on photographs.

## Tests

`make -C print test` builds for the host (with AddressSanitizer and
UBSan where the compiler has them) and runs:

- `test_pict`: synthetic PICTs (v1 and v2 shapes, text and colour, every
  bitmap depth and pack type, pixel-exact image checks, the extended
  header, multi-page jobs, file names, deflate round trips), and three
  pages the PDF Printer recorded from SimpleText and ClarisWorks under
  System 7.5.3 (`tests/data/`, only text typed in the test), checked with
  a PDF parser of its own (xref offsets, `/Length`, the Flate data and its
  Adler-32, content streams and images), and a fuzz loop that mutates the
  pictures (`MP_FUZZ_ITERS`, default 3000). It writes the PDFs and the
  synthetic pictures to `obj/host/pdf/`.
- `tests/pdfcheck.py` (Python's zlib) and `qpdf --check` if qpdf is there.
- `test_daemon` (Linux only, so in the build container): starts
  `macprintd` on test paths and tests the protocol, several jobs on one
  connection, errors, limits, cancel, list visibility, the PDF printer
  with symlink attacks (a link as the PDF folder, as a folder on the way,
  as the temporary file), and printing to fake raw, LPD and IPP printers.
  As root it also checks that the PDF belongs to the user and that one
  user cannot see or cancel another's jobs:
  `docker run --rm -v "$PWD":/src -w /src apple-linux-build:latest make -C print test OBJ=/tmp/o`
- `tests/qemu_test.py` boots the image in QEMU's Quadra 800 with the m68k
  `macprintd` added and prints from the serial shell as root and as `mac`
  to the PDF printer, PostScript to a raw printer and a PICT to an IPP
  printer on the host. QEMU timings are not measurements of a real Mac.

## Not done yet

- `open_pdf` (needs the Finder).
- LPD from a reserved source port: some servers want one; ours sends from
  an ordinary port (the sender runs as nobody).
- No TLS: `ipps://` is refused.
- The static glibc binary resolves host names with glibc's built-in DNS
  and files support only (`/etc/hosts`, `/etc/resolv.conf`), no NSS
  modules.
- Jobs do not survive a restart of the service.
- No timing on a real 68030 yet.
