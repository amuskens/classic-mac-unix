# Preview: showing documents that have no application

Preview is a native desktop application (`deskpreview`, part of the `desk`
binary) that shows a file without changing it. Finder starts it for a
document that Preview can read when no application has been chosen for
that kind of file, and Quick Look uses the same code to show the file in
its floating window.

This page covers what is built (pictures, the text of word processor
documents, and PDF pages with their text in the desktop's font) and what
is still to do.

## Using it

Double-click a picture in Finder, or select it and press Command-O. The
window opens at the picture's own size, or fitted to the screen when it is
larger. Select a file and press Space for Quick Look: the icon and details
appear at once and the picture replaces them when it has been read.

| action | keys | toolbar |
|---|---|---|
| zoom in, zoom out | Command-=, Command-- (also + and -) | **+**, **-** |
| actual size | Command-0 | **100%** |
| fit the window | Command-9 | **Fit** |
| turn a quarter right, left | Command-R, Command-L | **Turn** |
| scroll | arrow keys, Page Up, Page Down, Space, Home, End, the wheel, or drag the picture | scroll bars |
| next, previous picture of a multi-page TIFF | Right, Left (when there is nothing to scroll sideways), Page Down at the end | **<**, **>** |
| close | Command-W | close box |

Zoom steps run from 6% to 800%. While **Fit** is on, the picture follows
the window when you resize or zoom it, and is never enlarged past 100%.
The toolbar shows the file's size in pixels and the zoom.

A word processor document opens the same way, as text only: its
paragraphs in the desktop's font, wrapped to the window, with bold kept
where the file marks it. **+** and **-** (Command-=, Command--) switch the
text between normal, double and triple size, and **100%** (Command-0)
returns to normal. Drag to select text, Shift-click to extend the
selection, and use **Edit > Select All** and **Copy** (Command-A,
Command-C) to take it to another application. The toolbar says "Text
only" as a reminder that fonts, pictures and page layout are not shown.
Quick Look shows the start of the text on a sheet.

A PDF opens a page at a time, fitted to the window. **<** and **>**,
the Left and Right arrows, and Page Up and Page Down at the top or the
end of a page turn the pages. Zooming draws the page again at the new
size, so it stays sharp; the window says "Drawing page..." while it
does. Lines, shapes and pictures are drawn as the file has them. Text is
drawn in the desktop's own font, each word stretched into the place and
size the file gives it: the page looks right and can be read, but not in
its typefaces. Words whose letters the file does not identify show as
gray bars. The toolbar says "Not all is shown" when a page has something
Preview left out (a blend of colours, or a picture in a format it cannot
read, which shows as a pale gray box). Text cannot be selected yet.

To use Preview for a kind of file that opens elsewhere, or to stop using
it, select a document, press Command-I and choose under **Open with**
([desktop.md](desktop.md#choosing-the-application-for-a-document)).
**Automatic** uses Preview for every file it can read, except shared
`TEXT` documents (SimpleText) and movies. Plain text still opens in Text
Viewer.

## Formats

| format | recognised by | what is shown |
|---|---|---|
| PNG | signature | every colour type and depth, palette and alpha (over white), Adam7 interlacing |
| JPEG | signature | baseline, extended sequential and progressive; gray, YCbCr, RGB, Adobe CMYK and YCCK; the EXIF orientation |
| GIF | signature | the first picture, interlaced or not; the transparent colour as white |
| BMP | signature | 1 to 32 bits, RLE4, RLE8 and bit-field masks, either row order |
| PBM, PGM, PPM | signature | plain and raw, up to 16 bits |
| TIFF | signature | strips: uncompressed, PackBits, LZW and Deflate with the horizontal predictor; bilevel, gray, palette, RGB and CMYK; 1 to 16 bits; every picture in the file as a page |
| PICT | Mac type `PICT`, or the version opcode after the 512-byte header | the bitmaps and pixel maps of version 1 and 2 pictures (1 to 32 bits), placed in the picture's frame. Screen shots are of this kind. |
| MacPaint | Mac type `PNTG`, or `.pntg`, `.mac`, `.pnt` | the 576 × 720 page |

Not shown yet: JPEG with arithmetic coding, lossless JPEG and 12-bit
samples; tiled, fax-compressed and JPEG-compressed TIFF; the lines, shapes
and text of a PICT (a picture made only of those gives a message) and
QuickTime-compressed PICT images; animation; colour profiles and gamma.
A damaged file shows the rows that could be read, and the toolbar says
"damaged".

### Documents

| format | recognised by | what is read |
|---|---|---|
| RTF | `{\rtf` at the start | text, paragraphs, tabs, table cells, bold, `\'hh` in Windows-1252 or the Mac character set, `\u` Unicode, field results, list markers |
| Word `.doc` | an OLE compound file named `.doc` or `.dot`, or with Mac type `W8BN` or `W6BN` | the main text of Word 97 to 2003 through the piece table (so fast-saved files too), 8-bit and 16-bit; field results; table cells as tabs. Word 6 and 95 files in the same container are read as 8-bit Windows-1252. |
| Word `.docx` | a zip archive named `.docx`, `.docm` or `.dotx` | `word/document.xml`: text, tabs, line breaks, table rows, bold runs, headings and titles in bold |
| OpenDocument `.odt` | a zip archive whose first member names the type, or named `.odt` | `content.xml`: text, tabs, line breaks, table rows, headings in bold |

Left out of every format: fonts, sizes, italics, colours, alignment,
pictures, headers, footers, footnotes, comments and page breaks. Bold in
`.doc` and `.odt` is not read (it lives in separate style tables), apart
from `.odt` headings. Password-protected Word files give a message. Word
for Macintosh 5.1 and earlier, WordPerfect, ClarisWorks and Pages files
are not read. Characters are converted to MacRoman, which is what the
desktop's fonts hold: a letter with an accent MacRoman lacks loses the
accent (Dvořák becomes Dvorák), and anything else outside it shows as
`?`. RTF text in a non-Western code page or font character set comes out
wrong. Without the Mac's ROM fonts the desktop font is ASCII only, and
accented letters are shown without their accents.

### PDF

Recognised by `%PDF-` near the start of the file.

| part | what is read |
|---|---|
| file structure | cross-reference tables and streams, object streams, updates appended to a file, files for both old and new readers; a file whose table is wrong or missing is searched for its objects |
| filters | Flate and LZW with PNG and TIFF predictors, ASCII85, ASCIIHex, RunLength; several in a row |
| pages | the page tree with inherited boxes and resources, the crop box, rotation |
| paths | lines, curves and rectangles, filled (both rules) and stroked, with smoothed edges; clipping to the box of the clip path |
| colour | gray, RGB and CMYK, ICC-based and calibrated spaces by their number of components, indexed images, a tint for separations; fill opacity |
| images | 1 to 16 bits; JPEG (`DCTDecode`) through the JPEG decoder; stencil masks, soft masks, inline images; any placement, including turned and mirrored |
| text | all text operators; fonts of one-byte codes with their encoding and `Differences`, fonts of two-byte codes with a `ToUnicode` map; widths from the file, or built in for Helvetica, Times and Courier |
| forms | form XObjects, nested |

Left out: encrypted files (a message says so, also for the many that
need no password); the outlines of embedded fonts, so every font is
shown as the desktop's; italics; text in fonts that give no way to tell
their letters (gray bars); axial, radial and mesh shadings and tiling
patterns (a pattern fill is mid gray); JPEG 2000, JBIG2 and fax images
(pale gray boxes); clip paths that are not rectangles (their box is
used); dashes and line joins (lines are solid with square ends);
blend modes and transparency groups; annotations, form fields and
links; selecting and copying text. Widths of the bold and italic
standard fonts are taken from the regular ones.

## How it works

| piece | where |
|---|---|
| the application: window, events | `desktop/src/preview_app.c` |
| the viewer: layout, zoom, scrolling, toolbar; `preview_render` for Quick Look | `desktop/src/preview.c`, `preview.h` |
| storing, reducing and drawing pictures | `desktop/src/pic.c`, `pic.h` |
| decoders | `pic_png.c`, `pic_jpeg.c`, `pic_formats.c`, `inflate.c`, `lzw.c` |
| the text of documents: RTF, OLE and Word, zip and XML | `desktop/src/doc.c`, `doc.h` |
| PDF: objects, tables, filters, page tree | `desktop/src/pdf.c`, `pdf.h` |
| PDF: drawing a page (paths, images, text, fonts) | `desktop/src/pdf_page.c` |
| Finder: which files open in Preview, Quick Look's child process | `finder.c` (`open_item`), `finder_open.h`, `finder_modern.h` |
| tests | `src/test_pic.c`, `src/test_preview.c`, `src/test_doc.c`, `tests/pics/` (made by `tools/mkpics.py`), `tests/docs/` (made by `tools/mkdocs.sh`), `src/test_pdf.c`, `tests/pdfs/` (made by `tools/mkpdfs.py`), `tools/desktop/preview-test.py` |

**Memory.** The file is mapped, not read, so its pages can be dropped
again. A decoder hands rows to a sink that stores one byte a pixel for a
gray picture and two (RGB565) otherwise: the desktop shows at most 256
colours, so nothing visible is lost. Preview allows the stored picture a
quarter of the memory that is free when it starts (`MemAvailable`),
between 512 KiB and 8 MiB. A picture that needs more is reduced by a whole
factor as it arrives, by averaging; the toolbar still shows the file's own
size, and 100% then shows the reduced pixels enlarged. Quick Look reduces
to the size of its window. A baseline JPEG is decoded a band of blocks at
a time. When it is to be reduced by 2, 4 or 8 the inverse transform
produces 4×4, 2×2 or single samples a block from the low coefficients,
which also takes a fraction of the time. Progressive JPEG, interlaced PNG
and GIF, run-length BMP and PICT have to be held whole while they are
read (for progressive JPEG three bytes a pixel at 4:2:0); Preview refuses
with a message when that is more than two to three times its allowance.

**Documents.** A reader turns the file into one run of MacRoman text with
line ends, tabs and two marker bytes that switch bold. Preview allows the
text a quarter of its memory allowance and the unpacked XML of a `.docx`
or `.odt` the whole allowance (the XML is freed once the text is out); a
document that needs more is cut short and the toolbar says so. A `.doc`
is read in place from the mapped file, following the sector chains, so a
large file with pictures costs only its text. The view breaks the text
into lines for the window's width and keeps four bytes a line; changing
the width or the text size lays it out again and keeps the line at the
top in view. Scrolling moves pixels as for pictures. Quick Look reads at
most 6000 characters and 512 KiB of XML.

**PDF.** Objects are not copied out of the file. An object is a pointer
into the mapped file (or into an unpacked object stream), and a
dictionary is searched in place each time an entry is wanted, so a large
file costs its table of object positions (12 bytes an object) and the
object streams that were needed. A page is drawn into a stored picture
(RGB565, or one byte a pixel on a gray screen) at the size it is shown,
and the picture viewer scrolls and dithers it like any other. If that
size does not fit the memory allowance the page is drawn smaller and
shown enlarged. Paths are filled a pixel row at a time from four sample
rows, with the exact share of each pixel a span covers across. Images go
through the same sink as picture files, so a scan much larger than the
window is reduced as it is read and never held whole; a JPEG is reduced
in its inverse transform. Text is collected a word at a time, drawn with
the desktop font into a small bitmap, and that bitmap is placed with the
text matrix like a one-bit image, four samples a pixel. Numbers are
16.16 fixed point in page units and 24.8 in pixels.

**Drawing.** Colour pictures are dithered to the palette's 6×6×6 cube and
gray ones to its sixteen grays with an 8×8 ordered matrix fixed to the
picture. On a gray or black-and-white screen everything is drawn in grays
(four levels at 2 bits) and the server turns those into what the screen
has. Because the pattern does not depend on the scroll position, scrolling
moves the pixels already in the window and draws only the strip that
comes into view. Shown at less than half its stored size, the picture is
drawn from a reduced copy so that it is averaged, not sampled.

**Untrusted files.** Every decoder checks each length and offset against
the end of the file and stops at the first thing it cannot use.
`make -C desktop test-preview-asan` runs the tests with the address and
undefined-behaviour sanitizers; `test_pic` decodes 300 damaged variants
of each of its 39 pictures, `test_doc` reads 400 of each of 11
documents, and `test_pdf` opens and draws 400 of each of 6 PDFs. Preview runs as the session's user in its own
process. Quick Look does not decode in Finder: it forks a child that
draws into a buffer and writes it to a pipe, with a two-minute limit, so
a file that crashes or stalls a decoder leaves Finder showing the icon
and details. Neither process is confined further yet (see below).

No floating point is used (the LC II and Duo 230 have no FPU).

## Tests

```sh
make -C desktop test                      # includes test_pic, test_preview, test_doc and test_pdf
make -C desktop test-preview-asan         # the same four with sanitizers
python3 tools/desktop/preview-test.py     # QEMU q800, 640x480x8: Quick Look, open, zoom, turn, close, a .docx, PDFs
```

The QEMU test needs `out/vmlinux`, `out/initramfs.cpio.gz`,
`out/appbase.dsk` and Pillow. It checks the screen by counting pixels of
four flat colours.

The test documents come from two writers that share no code, macOS
`textutil` and pandoc (`sh desktop/tools/mkdocs.sh desktop/tests/docs`
makes them again). Neither writes 8-bit Word text, small OLE streams or
the Word 6 layout, so `tools/mkdocs_word.py` builds two files for those
by hand. They check the reader against the format as this code
understands it, not against Word: no file written by Microsoft Word, and
no Word 6 or 95 file at all, has been tried yet.

Not measured yet: decoding times on a real 68030 or 68040. QEMU says
nothing about them.

The test PDFs are written object by object by `tools/mkpdfs.py`, one
small file for each way of storing things, and `test_pdf` checks pixels
at known places. While writing the renderer its output was compared with
poppler's `pdftoppm` for those files and for PDFs that came with macOS
and other installed applications, and 300 of those were drawn without a
crash or a hang (150 under the sanitizers). None of those files are in
the repository.

## Plan

1. **Pictures** (built).
2. **Word processor documents** (built, text only). Still to do: italic
   and bold from the style tables of `.doc` and `.odt`, space between
   paragraphs, Word for Macintosh 5.1 files, other code pages.
3. **PDF** (built: structure, paths, images, text in the desktop's
   font). Still to do, most useful first: the outlines of embedded
   TrueType and Type 1C fonts, so that pages look like themselves;
   selecting and copying text; standard encryption with an empty
   password; shadings; clip paths of any shape; fax and JBIG2 scans.
4. Later: copy a picture to the clipboard as PICT; print through
   `macprintd`; PICT drawing commands; a seccomp filter for Quick Look's
   child and for Preview once the file and the desktop socket are open;
   stepping through the pictures of a folder.
