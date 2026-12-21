// QuickDraw PICT (version 1 and 2) to PDF page content.
// Inside Macintosh: Imaging With QuickDraw, Appendix A. The input is
// untrusted: every length and offset is checked, the parse always moves
// forward, and a damaged picture ends the page with a note.
#ifndef MP_PICT_H
#define MP_PICT_H

#include "pdf.h"

struct PictInfo {
    int version;            // 1 or 2, 0 = not a PICT
    size_t start;           // 0, or 512 when a file header precedes it
    int top, left, bottom, right;  // picFrame
};

// Recognise a picture (with or without the 512-byte file header)
bool pict_probe(const uint8_t* p, size_t n, PictInfo* info);

// Draw one picture as one PDF page. page_w/page_h in points, 0 = the
// picture's frame. The frame's top-left goes to the page's top-left, 1:1,
// scaled down only if the frame is larger than the page. Notes (unknown
// opcodes, damage, dropped PostScript) go to `note` (may be 0).
// Returns false if the data is not a picture; the page is still emitted
// (empty) so page numbers stay right.
bool pict_render(PdfWriter* pdf, const uint8_t* p, size_t n, int page_w, int page_h,
                 char* note, size_t notesz);

#endif
