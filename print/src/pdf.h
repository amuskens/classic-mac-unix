// A minimal PDF 1.4 writer: numbered objects, a classic xref table, Flate
// streams, the standard 14 fonts, and image XObjects (colour, indexed and
// stencil masks). Output streams to a file descriptor; only the page being
// drawn is kept in memory.
#ifndef MP_PDF_H
#define MP_PDF_H

#include "util.h"

struct Deflater;

enum PdfFont {
    F_TIMES, F_TIMES_B, F_TIMES_I, F_TIMES_BI,
    F_HELV, F_HELV_B, F_HELV_I, F_HELV_BI,
    F_COUR, F_COUR_B, F_COUR_I, F_COUR_BI,
    F_SYMBOL, F_DINGBATS,
    F_COUNT
};

enum PdfColorSpace { CS_GRAY, CS_RGB, CS_INDEXED, CS_MASK };

struct PdfImage {
    int w, h;
    int bpc;                // 1, 2, 4, 8
    PdfColorSpace cs;
    const uint8_t* palette; // CS_INDEXED: RGB triples
    int ncolors;            // 1..256
    bool invert;            // CS_MASK: paint the 1 bits (Decode [1 0])
};

struct PdfWriter {
    int fd;
    bool err;
    unsigned long off;          // bytes written
    uint8_t obuf[8192];
    size_t on;
    uint32_t* xref;             // offset of each object (index = number)
    size_t nobj, xcap;
    Buf pages;                  // uint32 page object numbers
    uint32_t font_obj[F_COUNT];
    uint32_t enc_obj;           // shared MacRoman-in-WinAnsi encoding
    // current page
    bool in_page;
    int page_w, page_h;
    Buf content;
    uint32_t fonts_used;        // bit per PdfFont
    Buf images;                 // uint32 object numbers used on this page
    // current stream
    Deflater* z;
    unsigned long stream_start;
    uint32_t len_obj;
    // image rows
    size_t img_row_bytes;
    int img_rows_left;
    char title[200], creator[100], date[24];
};

bool pdf_begin(PdfWriter* w, int fd, const char* title_utf8, const char* creator_utf8, long now);
void pdf_page_begin(PdfWriter* w, int width, int height);
// Content stream text for the current page
static inline Buf* pdf_content(PdfWriter* w) { return &w->content; }
// Resource name of a font for the current page ("/F3"), marks it used
void pdf_use_font(PdfWriter* w, PdfFont f);
// Starts an image XObject; returns its object number (0 on error).
// Then exactly h rows of pdf_image_row_bytes() bytes, then pdf_image_end.
uint32_t pdf_image_begin(PdfWriter* w, const PdfImage* im);
size_t pdf_image_row_bytes(const PdfImage* im);
void pdf_image_row(PdfWriter* w, const uint8_t* row);
void pdf_image_end(PdfWriter* w);
void pdf_page_end(PdfWriter* w);
// Finishes the file (pages tree, catalog, xref); false on any error
bool pdf_end(PdfWriter* w);
void pdf_abort(PdfWriter* w);

// Standard font helpers
const char* pdf_font_name(PdfFont f);
// Approximate advance width of a WinAnsi/Symbol byte, 1/1000 em
int pdf_char_width(PdfFont f, uint8_t c);

#endif
