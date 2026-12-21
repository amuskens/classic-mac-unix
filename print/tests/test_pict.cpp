// Host tests of the PICT-to-PDF converter and the deflate encoder:
// synthetic pictures (version 1 and 2, all covered opcodes), PDF structure
// checks, pixel checks of images, and a random-mutation robustness loop.
//   test_pict OUTDIR        PDFs are left in OUTDIR for qpdf/python checks
// Environment: MP_FUZZ_ITERS (default 3000), MP_FUZZ_SEED.
#include "../src/convert.h"
#include "../src/deflate.h"
#include "../src/pict.h"
#include "pdfcheck.h"
#include "pictgen.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c, ...)                                                       \
    do {                                                                    \
        checks++;                                                           \
        if (!(c)) {                                                         \
            fails++;                                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);            \
            fprintf(stderr, __VA_ARGS__);                                   \
            fputc('\n', stderr);                                            \
        }                                                                   \
    } while (0)

static const char* outdir = ".";

static bool read_file(const char* path, Buf* b)
{
    int fd = open(path, O_RDONLY);
    if (fd < 0) return false;
    buf_init(b, 512 << 20);
    uint8_t t[65536];
    ssize_t r;
    while ((r = read(fd, t, sizeof t)) > 0) buf_put(b, t, (size_t)r);
    close(fd);
    return !b->err;
}

// Converts pages (each a Buf) to OUTDIR/name.pdf and checks the structure
static bool convert(const char* name, Buf** pages, int n, PdfInfo* info, char* note, size_t notesz,
                    int pw = 0, int ph = 0)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.pdf", outdir, name);
    Buf all;
    buf_init(&all, 512 << 20);
    size_t offs[64];
    for (int i = 0; i < n; i++) {
        offs[i] = all.n;
        buf_put(&all, pages[i]->p, pages[i]->n);
    }
    offs[n] = all.n;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { perror(path); return false; }
    bool ok = convert_picts(fd, all.p, offs, (size_t)n, pw, ph, name, "test_pict \xE2\x80\x94 \xC3\xA9", 1766275200, note, notesz);
    close(fd);
    buf_free(&all);
    CHECK(ok, "%s: convert_picts failed", name);
    Buf pdf;
    if (!read_file(path, &pdf)) return false;
    bool good = pdf_check(pdf.p, pdf.n, info);
    CHECK(good, "%s: PDF check: %s", name, info->err);
    CHECK(info->pages == n, "%s: %d pages, want %d", name, info->pages, n);
    buf_free(&pdf);
    return ok && good;
}

static void free_info(PdfInfo* in)
{
    buf_free(&in->content);
    buf_free(&in->images);
}

static bool has(const PdfInfo* in, const char* s) { return count_str(&in->content, s) > 0; }

static bool file_has(const char* name, const char* s)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.pdf", outdir, name);
    Buf b;
    if (!read_file(path, &b)) return false;
    bool r = count_str(&b, s) > 0;
    buf_free(&b);
    return r;
}

static void rgn_rect(PB* p, int t, int l, int b, int r)
{
    pb_u16(p, 10);
    pb_rect(p, t, l, b, r);
}

// An L-shaped region: rows 10-20 span x 10-50, rows 20-40 span x 10-20
static void rgn_L(PB* p)
{
    static const int16_t d[] = { 10, 10, 50, 0x7FFF, 20, 20, 50, 0x7FFF, 40, 10, 20, 0x7FFF, 0x7FFF };
    pb_u16(p, 10 + sizeof d);
    pb_rect(p, 10, 10, 40, 50);
    for (size_t i = 0; i < sizeof d / 2; i++) pb_u16(p, (uint16_t)d[i]);
}

static void poly(PB* p, const int* pts, int n)
{
    pb_u16(p, 10 + 4 * n);
    pb_rect(p, 0, 0, 100, 100);
    for (int i = 0; i < n; i++) pb_pt(p, pts[2 * i + 1], pts[2 * i]);
}

// ---------------------------------------------------------------- pictures

static void pict_shapes(PB* p, int ver)
{
    pb_begin(p, ver, 0, 0, 200, 300);
    pb_op(p, 0x01); rgn_rect(p, 0, 0, 200, 300);
    pb_op(p, 0x07); pb_pt(p, 2, 3);                         // PnSize
    pb_op(p, 0x20); pb_pt(p, 10, 10); pb_pt(p, 100, 50);    // Line
    pb_op(p, 0x21); pb_pt(p, 120, 10);                      // LineFrom
    pb_op(p, 0x22); pb_pt(p, 5, 5); pb_u8(p, 20); pb_u8(p, 0xF6);  // ShortLine dh 20, dv -10
    pb_op(p, 0x23); pb_u8(p, 0); pb_u8(p, 30);              // ShortLineFrom
    pb_op(p, 0x30); pb_rect(p, 20, 20, 60, 100);            // frameRect
    pb_op(p, 0x0A); for (int i = 0; i < 8; i++) pb_u8(p, i & 1 ? 0x55 : 0xAA);  // FillPat 50% gray
    pb_op(p, 0x34); pb_rect(p, 70, 20, 90, 100);            // fillRect
    pb_op(p, 0x31); pb_rect(p, 95, 20, 100, 100);           // paintRect
    pb_op(p, 0x32); pb_rect(p, 96, 30, 99, 40);             // eraseRect
    pb_op(p, 0x33); pb_rect(p, 96, 30, 99, 40);             // invertRect (left out)
    pb_op(p, 0x38);                                         // frameSameRect
    pb_op(p, 0x0B); pb_pt(p, 16, 20);                       // OvSize
    pb_op(p, 0x40); pb_rect(p, 110, 20, 150, 100);          // frameRRect
    pb_op(p, 0x41); pb_rect(p, 155, 20, 190, 100);          // paintRRect
    pb_op(p, 0x50); pb_rect(p, 20, 120, 80, 200);           // frameOval
    pb_op(p, 0x51); pb_rect(p, 90, 120, 130, 200);          // paintOval
    pb_op(p, 0x59);                                         // paintSameOval
    pb_op(p, 0x61); pb_rect(p, 140, 120, 190, 200); pb_u16(p, 45); pb_u16(p, 90);   // paintArc
    pb_op(p, 0x60); pb_rect(p, 140, 120, 190, 200); pb_u16(p, 180); pb_u16(p, (uint16_t)-120); // frameArc
    pb_op(p, 0x68); pb_u16(p, 0); pb_u16(p, 400);           // frameSameArc (full circle)
    static const int tri[] = { 220, 20, 280, 60, 210, 70, 220, 20 };
    pb_op(p, 0x70); poly(p, tri, 4);                        // framePoly
    pb_op(p, 0x71); poly(p, tri, 4);                        // paintPoly
    pb_op(p, 0x7C);                                         // fillSamePoly
    pb_op(p, 0x81); rgn_L(p);                               // paintRgn
    pb_op(p, 0x84); rgn_L(p);                               // fillRgn
    pb_op(p, 0x80); rgn_L(p);                               // frameRgn (left out, noted)
    pb_op(p, 0x03); pb_u16(p, 20);                          // TxFont Times
    pb_op(p, 0x0D); pb_u16(p, 14);                          // TxSize
    pb_op(p, 0x04); pb_u8(p, 1);                            // TxFace bold
    pb_op(p, 0x28); pb_pt(p, 120, 220); pb_text(p, "Hello (QD) \\");
    pb_op(p, 0x29); pb_u8(p, 40); pb_text(p, "dh");
    pb_op(p, 0x2A); pb_u8(p, 16); pb_text(p, "dv");
    pb_op(p, 0x2B); pb_u8(p, 10); pb_u8(p, 16); pb_text(p, "dhdv");
    pb_end(p);
}

static void pict_text_color(PB* p)
{
    pb_begin(p, 2, 0, 0, 300, 400);
    pb_op(p, 0x001E);                                       // DefHilite
    pb_op(p, 0x001D); pb_u16(p, 1); pb_u16(p, 2); pb_u16(p, 3);  // HiliteColor
    pb_op(p, 0x001A); pb_u16(p, 0xFFFF); pb_u16(p, 0); pb_u16(p, 0);  // red
    pb_op(p, 0x002C); pb_u16(p, 2 + 1 + 8); pb_u16(p, 1000); pb_u8(p, 8);  // fontName
    buf_put(&p->b, "New York", 8);
    pb_op(p, 0x0003); pb_u16(p, 1000);
    pb_op(p, 0x000D); pb_u16(p, 18);
    pb_op(p, 0x0004); pb_u8(p, 0x04 | 0x02);                // underline, italic
    pb_op(p, 0x0028); pb_pt(p, 40, 20);
    pb_text(p, "Caf\x8E \xA5 \xD0 \xB9r\xB2 fi\xDE \xD2Q\xD3");  // é bullet endash pi <= fi-lig quotes
    pb_op(p, 0x0004); pb_u8(p, 0x08);                       // outline
    pb_op(p, 0x0003); pb_u16(p, 22);                        // Courier
    pb_op(p, 0x0028); pb_pt(p, 80, 20); pb_text(p, "Outline");
    pb_op(p, 0x0004); pb_u8(p, 0x10 | 0x01);                // shadow bold
    pb_op(p, 0x0003); pb_u16(p, 23);                        // Symbol
    pb_op(p, 0x0028); pb_pt(p, 120, 20); pb_text(p, "abg");
    pb_op(p, 0x0004); pb_u8(p, 0x20);                       // condense
    pb_op(p, 0x0003); pb_u16(p, 4);                         // Monaco
    pb_op(p, 0x0010); pb_pt(p, 2, 3); pb_pt(p, 1, 2);       // TxRatio 1.5 x 2
    pb_op(p, 0x0006); pb_u32(p, 0x00028000);                // SpExtra 2.5
    pb_op(p, 0x0016); pb_u16(p, 0x1000);                    // ChExtra 1.0
    pb_op(p, 0x0028); pb_pt(p, 160, 20); pb_text(p, "ratio x");
    pb_op(p, 0x0005); pb_u16(p, 3);                         // TxMode srcBic
    pb_op(p, 0x0028); pb_pt(p, 200, 20); pb_text(p, "bic");
    pb_op(p, 0x001B); pb_u16(p, 0); pb_u16(p, 0); pb_u16(p, 0x8000);  // RGBBkCol
    pb_op(p, 0x000E); pb_u32(p, 409);                       // FgColor blue
    pb_op(p, 0x0013); pb_u16(p, 2);                         // PnPixPat: dithered
    for (int i = 0; i < 8; i++) pb_u8(p, 0xFF);
    pb_u16(p, 0); pb_u16(p, 0x8000); pb_u16(p, 0);
    pb_op(p, 0x0031); pb_rect(p, 220, 20, 240, 120);
    // FillPixPat, full colour 8x8, 8-bit, 2 colours
    pb_op(p, 0x0014); pb_u16(p, 1);
    for (int i = 0; i < 8; i++) pb_u8(p, 0x0F);
    pb_pixmap(p, 8, 0, 0, 8, 8, 0, 8, 1, 8);
    pb_u32(p, 0); pb_u16(p, 0); pb_u16(p, 1);               // ctab, 2 entries
    pb_u16(p, 0); pb_u16(p, 0xFFFF); pb_u16(p, 0xFFFF); pb_u16(p, 0);
    pb_u16(p, 1); pb_u16(p, 0); pb_u16(p, 0); pb_u16(p, 0xFFFF);
    uint8_t pat[64];
    for (int i = 0; i < 64; i++) pat[i] = (uint8_t)(i & 1);
    pb_rows(p, pat, 8, 8, 8, true, 1);
    pb_op(p, 0x0034); pb_rect(p, 250, 20, 270, 120);
    pb_op(p, 0x000C); pb_u16(p, 10); pb_u16(p, 20);         // Origin
    pb_op(p, 0x0031); pb_rect(p, 250, 150, 270, 200);
    pb_op(p, 0x00A0); pb_u16(p, 130);                       // ShortComment
    pb_op(p, 0x00A1); pb_u16(p, 192); pb_u16(p, 5); buf_put(&p->b, "0 0 m", 5);  // PostScriptHandle
    pb_op(p, 0x0024); pb_u16(p, 3); pb_u8(p, 1); pb_u8(p, 2); pb_u8(p, 3);  // reserved, word length
    pb_op(p, 0x00D0); pb_u32(p, 6); pb_u32(p, 0); pb_u16(p, 0);    // reserved, long length
    pb_op(p, 0x0200); pb_u32(p, 0);                         // reserved, 4 bytes
    pb_op(p, 0x8000);                                       // reserved, 0 bytes
    pb_op(p, 0x8201); pb_u32(p, 4); pb_u32(p, 0);           // QuickTime, long length
    pb_op(p, 0x0015); pb_u16(p, 0x8000);                    // PnLocHFrac
    pb_op(p, 0x0031); pb_rect(p, 280, 20, 290, 30);
    pb_end(p);
}

static uint8_t px8(int x, int y) { return (uint8_t)((x * 7 + y * 3) & 0xFF); }

// Fills `rows` (h * w) with the 1/2/4/8-bit pattern px8 & mask
static void index_rows(uint8_t* rows, int w, int h, int bpp, int rowbytes)
{
    memset(rows, 0, (size_t)rowbytes * h);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) {
            unsigned v = px8(x, y) & ((1u << bpp) - 1);
            size_t bit = (size_t)x * bpp;
            rows[(size_t)y * rowbytes + (bit >> 3)] |= (uint8_t)(v << (8 - bpp - (bit & 7)));
        }
}

static void ctab_gray(PB* p, int bpp)
{
    int n = 1 << bpp;
    pb_u32(p, 0);
    pb_u16(p, 0x8000);      // device: index = position
    pb_u16(p, n - 1);
    for (int i = 0; i < n; i++) {
        unsigned v = (unsigned)(i * 65535 / (n - 1));
        pb_u16(p, 0); pb_u16(p, v); pb_u16(p, 65535 - v); pb_u16(p, v / 2);
    }
}

static int pict_bitmaps(PB* p)
{
    int images = 0;
    pb_begin(p, 2, 0, 0, 400, 500);
    // (a) 1-bit BitMap, packed (rowBytes 8), srcCopy
    {
        uint8_t rows[8 * 32];
        index_rows(rows, 64, 32, 1, 8);
        pb_op(p, 0x0098);
        pb_u16(p, 8); pb_rect(p, 0, 0, 32, 64);
        pb_rect(p, 0, 0, 32, 64); pb_rect(p, 10, 10, 42, 74); pb_u16(p, 0);
        pb_rows(p, rows, 32, 8, 8, true, 1);
        images++;
    }
    // (b) 1-bit BitMap, unpacked (rowBytes 4), srcOr: a stencil mask
    {
        uint8_t rows[4 * 20];
        index_rows(rows, 32, 20, 1, 4);
        pb_op(p, 0x0090);
        pb_u16(p, 4); pb_rect(p, 0, 0, 20, 32);
        pb_rect(p, 0, 0, 20, 32); pb_rect(p, 10, 100, 30, 132); pb_u16(p, 1);
        pb_rows(p, rows, 20, 4, 4, false, 1);
        images++;
    }
    // (c) 8-bit pixmap with colour table, cropped by srcRect
    {
        static uint8_t rows[40 * 30];
        for (int y = 0; y < 30; y++) for (int x = 0; x < 40; x++) rows[y * 40 + x] = px8(x, y);
        pb_op(p, 0x0098);
        pb_pixmap(p, 40, 0, 0, 30, 40, 0, 8, 1, 8);
        ctab_gray(p, 8);
        pb_rect(p, 5, 3, 25, 33); pb_rect(p, 50, 10, 90, 70); pb_u16(p, 0);
        pb_rows(p, rows, 30, 40, 40, true, 1);
        images++;
    }
    // (d) 4-bit and 2-bit pixmaps
    for (int bpp = 2; bpp <= 4; bpp += 2) {
        int w = 24, h = 10, rb = 12;
        uint8_t rows[12 * 10];
        index_rows(rows, w, h, bpp, rb);
        pb_op(p, 0x0098);
        pb_pixmap(p, rb, 0, 0, h, w, 0, bpp, 1, bpp);
        ctab_gray(p, bpp);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 50 + bpp * 10, 100, 60 + bpp * 10, 124); pb_u16(p, 0);
        pb_rows(p, rows, h, rb, rb, true, 1);
        images++;
    }
    // (e) 16-bit DirectBitsRect, word PackBits
    {
        int w = 20, h = 8;
        uint8_t rows[40 * 8];
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            unsigned v = (unsigned)(x & 31) << 10 | (unsigned)(y * 4 & 31) << 5 | 7;
            rows[y * 40 + 2 * x] = (uint8_t)(v >> 8);
            rows[y * 40 + 2 * x + 1] = (uint8_t)v;
        }
        pb_op(p, 0x009A);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 40, 0, 0, h, w, 0, 16, 3, 5);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 100, 10, 108, 30); pb_u16(p, 0);
        pb_rows(p, rows, h, 40, 40, true, 2);
        images++;
    }
    // (f) 32-bit DirectBitsRect, packType 4 planes, cmpCount 3, word counts (rowBytes 400)
    {
        int w = 100, h = 6;
        static uint8_t rows[300 * 6];
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            rows[y * 300 + x] = (uint8_t)(x * 2);
            rows[y * 300 + w + x] = (uint8_t)(y * 40);
            rows[y * 300 + 2 * w + x] = 0x80;
        }
        pb_op(p, 0x009A);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 400, 0, 0, h, w, 4, 32, 3, 8);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 120, 10, 126, 110); pb_u16(p, 0);
        pb_rows(p, rows, h, 400, 300, true, 1);
        images++;
    }
    // (g) 32-bit, packType 1 (unpacked xRGB)
    {
        int w = 4, h = 2;
        uint8_t rows[16 * 2];
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            uint8_t* q = rows + y * 16 + x * 4;
            q[0] = 0; q[1] = (uint8_t)(10 * x); q[2] = (uint8_t)(100 + y); q[3] = 200;
        }
        pb_op(p, 0x009A);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 16, 0, 0, h, w, 1, 32, 3, 8);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 130, 10, 140, 50); pb_u16(p, 0);
        pb_rows(p, rows, h, 16, 16, false, 1);
        images++;
    }
    // (h) PackBitsRgn: 8-bit with a mask region
    {
        static uint8_t rows[16 * 16];
        for (int i = 0; i < 256; i++) rows[i] = (uint8_t)i;
        pb_op(p, 0x0099);
        pb_pixmap(p, 16, 0, 0, 16, 16, 0, 8, 1, 8);
        ctab_gray(p, 8);
        pb_rect(p, 0, 0, 16, 16); pb_rect(p, 10, 10, 50, 50); pb_u16(p, 0);
        rgn_L(p);
        pb_rows(p, rows, 16, 16, 16, true, 1);
        images++;
    }
    // (i) DirectBitsRgn, 32-bit, cmpCount 4 (alpha plane first)
    {
        int w = 10, h = 3;
        uint8_t rows[40 * 3];
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
            rows[y * 40 + x] = 0xFF;
            rows[y * 40 + w + x] = 1;
            rows[y * 40 + 2 * w + x] = 2;
            rows[y * 40 + 3 * w + x] = 3;
        }
        pb_op(p, 0x009B);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 40, 0, 0, h, w, 4, 32, 4, 8);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 150, 10, 153, 20); pb_u16(p, 0);
        rgn_rect(p, 150, 10, 153, 20);
        pb_rows(p, rows, h, 40, 40, true, 1);
        images++;
    }
    // (j) 32-bit, packType 2 (RGB without pad byte)
    {
        int w = 5, h = 2;
        uint8_t rows[15 * 2];
        for (int i = 0; i < 30; i++) rows[i] = (uint8_t)(i * 8);
        pb_op(p, 0x009A);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 20, 0, 0, h, w, 2, 32, 3, 8);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 160, 10, 162, 15); pb_u16(p, 0);
        buf_put(&p->b, rows, 30);
        images++;
    }
    // (k) 1-bit pixmap with a large rowBytes (> 250: word counts), srcCopy
    {
        int w = 2100, h = 3, rb = 264;
        static uint8_t rows[264 * 3];
        index_rows(rows, w, h, 1, rb);
        pb_op(p, 0x0098);
        pb_pixmap(p, rb, 0, 0, h, w, 0, 1, 1, 1);
        ctab_gray(p, 1);
        pb_rect(p, 0, 0, h, w); pb_rect(p, 200, 0, 203, 500); pb_u16(p, 0);
        pb_rows(p, rows, h, rb, rb, true, 1);
        images++;
    }
    pb_end(p);
    return images;
}

// One image, to compare decoded pixels exactly
static void pict_one_image(PB* p, int kind)
{
    pb_begin(p, 2, 0, 0, 50, 50);
    if (kind == 0) {        // 32-bit packed planes 3x2
        uint8_t rows[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, /* row 2 */ 10, 11, 12, 13, 14, 15, 16, 17, 18 };
        pb_op(p, 0x009A);
        pb_u32(p, 0xFF);
        pb_pixmap(p, 12, 0, 0, 2, 3, 4, 32, 3, 8);
        pb_rect(p, 0, 0, 2, 3); pb_rect(p, 0, 0, 2, 3); pb_u16(p, 0);
        pb_rows(p, rows, 2, 12, 9, true, 1);
    } else if (kind == 1) { // 8-bit cropped: columns 2-4 of row 1
        uint8_t rows[2 * 8];
        for (int i = 0; i < 16; i++) rows[i] = (uint8_t)(i * 3);
        pb_op(p, 0x0098);
        pb_pixmap(p, 8, 0, 0, 2, 8, 0, 8, 1, 8);
        ctab_gray(p, 8);
        pb_rect(p, 1, 2, 2, 5); pb_rect(p, 0, 0, 1, 3); pb_u16(p, 0);
        pb_rows(p, rows, 2, 8, 8, true, 1);
    } else {                // 1-bit cropped at an odd bit offset
        uint8_t rows[8] = { 0xF0, 0x0F, 0xAA, 0x55, 0, 0, 0, 0 };
        pb_op(p, 0x0098);
        pb_u16(p, 8); pb_rect(p, 0, 0, 1, 64);
        pb_rect(p, 0, 3, 1, 19); pb_rect(p, 0, 0, 1, 16); pb_u16(p, 0);
        pb_rows(p, rows, 1, 8, 8, true, 1);
    }
    pb_end(p);
}

// ---------------------------------------------------------------- tests

static void test_deflate()
{
    struct Sink { Buf b; };
    auto sink = [](void* ctx, const uint8_t* p, size_t n) { buf_put(&((Sink*)ctx)->b, p, n); };
    uint32_t seed = 12345;
    for (int kind = 0; kind < 5; kind++) {
        size_t n = kind == 4 ? 0 : 300000;
        uint8_t* d = (uint8_t*)malloc(n + 1);
        for (size_t i = 0; i < n; i++) {
            seed = seed * 1103515245 + 12345;
            switch (kind) {
            case 0: d[i] = 0; break;
            case 1: d[i] = (uint8_t)(seed >> 16); break;                    // random
            case 2: d[i] = "0 0 m 10 20 l f\nBT /F4 12 Tf (Hello) Tj ET\n"[i % 42]; break;
            default: d[i] = (seed >> 16) % 7 == 0 ? (uint8_t)(seed >> 8) : (uint8_t)(i / 100); break;
            }
        }
        Sink s;
        buf_init(&s.b, 64 << 20);
        Deflater* z = deflate_new(sink, &s, 8);
        // feed in odd-sized pieces
        size_t at = 0, step = 1;
        while (at < n) {
            size_t k = step < n - at ? step : n - at;
            deflate_write(z, d + at, k);
            at += k;
            step = step * 3 + 1;
            if (step > 70000) step = 7;
        }
        deflate_finish(z);
        Buf out;
        buf_init(&out, 64 << 20);
        bool ok = inflate_zlib(s.b.p, s.b.n, &out);
        CHECK(ok && out.n == n && (n == 0 || !memcmp(out.p, d, n)), "deflate kind %d round trip", kind);
        if (kind == 0) CHECK(s.b.n < n / 100, "zeros compress (%zu bytes)", s.b.n);
        if (kind == 1) CHECK(s.b.n < n + n / 50, "random data stays near its size (%zu)", s.b.n);
        if (kind == 2) CHECK(s.b.n < n / 20, "repetitive text compresses (%zu)", s.b.n);
        buf_free(&out);
        buf_free(&s.b);
        free(d);
    }
}

static void test_shapes(int ver)
{
    PB p;
    pict_shapes(&p, ver);
    Buf* pg[1] = { &p.b };
    PdfInfo in;
    char note[512];
    const char* name = ver == 1 ? "shapes-v1" : "shapes-v2";
    if (convert(name, pg, 1, &in, note, sizeof note)) {
        CHECK(has(&in, " re\n"), "%s: rectangles", name);
        CHECK(has(&in, " c\n"), "%s: curves", name);
        CHECK(has(&in, "f*"), "%s: even-odd frames", name);
        CHECK(has(&in, "W n"), "%s: clip", name);
        CHECK(count_str(&in.content, "Tj") >= 4, "%s: four text runs", name);
        CHECK(has(&in, "(Hello \\(QD\\) \\\\) Tj"), "%s: escaped string", name);
        CHECK(has(&in, "0.5 0.5 0.5 rg"), "%s: 50%% gray fill", name);
        CHECK(has(&in, "\nS\n"), "%s: stroked arc", name);
        CHECK(has(&in, "1 0 0 -1 0 200 cm"), "%s: page matrix", name);
        CHECK(strstr(note, "FrameRgn") != 0, "%s: FrameRgn note (%s)", name, note);
        CHECK(file_has(name, "/BaseFont /Times-Bold"), "%s: Times-Bold", name);
        CHECK(file_has(name, "/MediaBox [0 0 300 200]"), "%s: page size from frame", name);
        free_info(&in);
    }
    buf_free(&p.b);
}

static void test_text_color()
{
    PB p;
    pict_text_color(&p);
    Buf* pg[1] = { &p.b };
    PdfInfo in;
    char note[512];
    if (convert("text-color", pg, 1, &in, note, sizeof note, 612, 792)) {
        CHECK(has(&in, "1 0 0 rg"), "red text");
        CHECK(has(&in, "/F12 18 Tf"), "Symbol font for pi");
        CHECK(has(&in, "(Caf\xE9 \x95 \x96 ) Tj"), "MacRoman to WinAnsi");
        CHECK(has(&in, "(p) Tj"), "pi in Symbol");
        CHECK(has(&in, "(\xA3) Tj"), "lessequal in Symbol");
        CHECK(has(&in, "( fi\x8D \x93Q\x94) Tj"), "fi ligature through Differences, quotes");
        CHECK(has(&in, "2 Tr"), "outline text");
        CHECK(has(&in, "1.5 0 0 -2 "), "TxRatio");
        CHECK(has(&in, "2.5 Tw"), "SpExtra");
        CHECK(has(&in, "0 0.5 0 rg"), "dithered pen pattern colour");
        CHECK(has(&in, "0.498 0.498 0.498 rg") || has(&in, "0.4980 0.4980 0.4980 rg") || has(&in, "0.498 0.498 0.498"),
              "colour pattern average");
        CHECK(has(&in, "140 230 50 20 re"), "Origin offsets the rectangle");
        CHECK(strstr(note, "PostScript") != 0, "PostScript note (%s)", note);
        CHECK(!strstr(note, "unhandled"), "reserved opcodes skipped (%s)", note);
        CHECK(file_has("text-color", "/BaseFont /Times-Italic"), "New York italic is Times-Italic");
        CHECK(file_has("text-color", "/BaseFont /Courier"), "Courier");
        CHECK(file_has("text-color", "/Differences"), "encoding differences");
        CHECK(file_has("text-color", "/Creator <FEFF0074"), "UTF-16 creator");
        CHECK(file_has("text-color", "/MediaBox [0 0 612 792]"), "page size from the job");
        free_info(&in);
    }
    buf_free(&p.b);
}

static void test_bitmaps()
{
    PB p;
    int n = pict_bitmaps(&p);
    Buf* pg[1] = { &p.b };
    PdfInfo in;
    char note[512];
    if (convert("bitmaps", pg, 1, &in, note, sizeof note)) {
        CHECK(in.nimages == n, "%d images, want %d (%s)", in.nimages, n, note);
        CHECK(count_str(&in.content, " Do Q") == n, "%d image draws", count_str(&in.content, " Do Q"));
        CHECK(note[0] == 0, "no notes (%s)", note);
        CHECK(file_has("bitmaps", "/ImageMask true /Decode [1 0]"), "srcOr bitmap as stencil mask");
        CHECK(file_has("bitmaps", "/ColorSpace [/Indexed /DeviceRGB 255 <"), "indexed 8-bit");
        CHECK(file_has("bitmaps", "/ColorSpace [/Indexed /DeviceRGB 3 <"), "indexed 2-bit");
        CHECK(file_has("bitmaps", "/ColorSpace [/Indexed /DeviceRGB 1 <FFFFFF000000>]"), "1-bit bitmap palette");
        CHECK(file_has("bitmaps", "/Width 30 /Height 20"), "cropped by srcRect");
        CHECK(file_has("bitmaps", "/Width 2100 /Height 3"), "wide 1-bit pixmap");
        free_info(&in);
    }
    buf_free(&p.b);
}

static void test_pixels()
{
    static const uint8_t want0[] = { 1, 4, 7, 2, 5, 8, 3, 6, 9, 10, 13, 16, 11, 14, 17, 12, 15, 18 };
    static const uint8_t want1[] = { 30, 33, 36 };              // indices of row 1, columns 2-4
    static const uint8_t want2[] = { 0x80, 0x7D };              // bits 3-18 of F0 0F AA
    const uint8_t* want[3] = { want0, want1, want2 };
    size_t wn[3] = { sizeof want0, sizeof want1, sizeof want2 };
    for (int k = 0; k < 3; k++) {
        PB p;
        pict_one_image(&p, k);
        Buf* pg[1] = { &p.b };
        PdfInfo in;
        char note[256], name[32];
        snprintf(name, sizeof name, "pixels-%d", k);
        if (convert(name, pg, 1, &in, note, sizeof note)) {
            CHECK(in.nimages == 1 && in.images.n == wn[k] && !memcmp(in.images.p, want[k], wn[k]),
                  "%s: decoded pixels (%zu bytes)", name, in.images.n);
            free_info(&in);
        }
        buf_free(&p.b);
    }
}

static void test_ext_header()
{
    PB p;
    pb_begin(&p, 2, 0, 0, 100, 100, 144);
    pb_op(&p, 0x0031); pb_rect(&p, 0, 0, 200, 200);
    pb_end(&p);
    Buf* pg[1] = { &p.b };
    PdfInfo in;
    char note[256];
    if (convert("ext-144dpi", pg, 1, &in, note, sizeof note)) {
        CHECK(has(&in, "0.5 0 0 -0.5 0 100 cm"), "144 dpi source scaled to 72");
        free_info(&in);
    }
    buf_free(&p.b);
    // a frame larger than the page is scaled to fit; a negative origin
    // (paper rectangle) maps to the page's corner
    pb_begin(&p, 2, -18, -18, 1566, 1206);
    pb_op(&p, 0x0031); pb_rect(&p, 0, 0, 10, 10);
    pb_end(&p);
    pg[0] = &p.b;
    if (convert("fit", pg, 1, &in, note, sizeof note, 612, 792)) {
        CHECK(has(&in, "0.5 0 0 -0.5 9 783 cm"), "fit to page");
        free_info(&in);
    }
    buf_free(&p.b);
}

// Pages recorded by the PDF Printer driver (macbox) from System 7.5.3
// applications, with only the text typed in the test: the frame is the
// whole paper, (-18,-18) at the top left, the printable area at (0,0).
static void test_real_apps()
{
    const char* dir = getenv("MP_TESTDATA");
    if (!dir) dir = "tests/data";
    struct { const char* file; int w, h; const char* cm; const char* text; } t[] = {
        { "simpletext-letter", 612, 792, "1 0 0 -1 18 774 cm", "(Hello from SimpleText on Copland. Printed to PDF via macbox.) Tj" },
        { "clarisworks-letter", 612, 792, "1 0 0 -1 18 774 cm", "ClarisWorks prints to PDF too" },
        { "simpletext-a4-landscape", 842, 595, "1 0 0 -1 18 577 cm", "(Hello from SimpleText" },
    };
    for (auto& c : t) {
        char path[512];
        snprintf(path, sizeof path, "%s/%s.pict", dir, c.file);
        Buf b;
        if (!read_file(path, &b)) { CHECK(false, "%s: cannot read", path); continue; }
        Buf* pg[1] = { &b };
        PdfInfo in;
        char note[256];
        if (convert(c.file, pg, 1, &in, note, sizeof note, c.w, c.h)) {
            CHECK(has(&in, c.cm), "%s: paper frame maps to the page 1:1", c.file);
            CHECK(has(&in, c.text), "%s: text", c.file);
            char mb[64];
            snprintf(mb, sizeof mb, "/MediaBox [0 0 %d %d]", c.w, c.h);
            CHECK(file_has(c.file, mb), "%s: %s", c.file, mb);
            free_info(&in);
        }
        buf_free(&b);
    }
}

static void test_multipage()
{
    PB a, b, c;
    pict_shapes(&a, 1);
    pict_shapes(&b, 2);
    Buf bad;
    buf_init(&bad, 1024);
    buf_puts(&bad, "this is not a picture at all");
    // a picture behind a 512-byte file header
    buf_init(&c.b, 1 << 20);
    uint8_t zero[512] = { 0 };
    buf_put(&c.b, zero, 512);
    buf_put(&c.b, b.b.p, b.b.n);
    Buf* pg[4] = { &a.b, &b.b, &bad, &c.b };
    PdfInfo in;
    char note[512];
    if (convert("multipage", pg, 4, &in, note, sizeof note)) {
        CHECK(strstr(note, "page 3: not a PICT") != 0, "note for the bad page (%s)", note);
        CHECK(count_str(&in.content, "Hello") == 3, "three pictures drawn");
        free_info(&in);
    }
    buf_free(&a.b);
    buf_free(&b.b);
    buf_free(&c.b);
    buf_free(&bad);
}

static void test_names()
{
    char out[64];
    mp_text_utf8("Caf\x8E \x01 x", 8, out, sizeof out);
    CHECK(!strcmp(out, "Caf\xC3\xA9   x"), "MacRoman to UTF-8: %s", out);
    mp_text_utf8("Caf\xC3\xA9", 6, out, sizeof out);
    CHECK(!strcmp(out, "Caf\xC3\xA9"), "UTF-8 kept: %s", out);
    mp_safe_filename("../etc/passwd", out, sizeof out);
    CHECK(!strcmp(out, "etc-passwd"), "safe name: %s", out);
    mp_safe_filename("..", out, sizeof out);
    CHECK(!strcmp(out, "Untitled"), "dots only: %s", out);
    mp_safe_filename("Report.pdf", out, sizeof out);
    CHECK(!strcmp(out, "Report"), "trailing .pdf: %s", out);
    mp_safe_filename("\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", out, 10);
    CHECK(!strcmp(out, "\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9"), "cut at a character: %s", out);
}

// ---------------------------------------------------------------- fuzz

static uint32_t rng_state;
static uint32_t rnd()
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 17;
    rng_state ^= rng_state << 5;
    return rng_state;
}

static void fuzz(int iters)
{
    Buf corpus[8];
    int nc = 0;
    PB p;
    pict_shapes(&p, 1); corpus[nc++] = p.b;
    pict_shapes(&p, 2); corpus[nc++] = p.b;
    pict_text_color(&p); corpus[nc++] = p.b;
    pict_bitmaps(&p); corpus[nc++] = p.b;
    for (int k = 0; k < 3; k++) { pict_one_image(&p, k); corpus[nc++] = p.b; }
    int devnull = open("/dev/null", O_WRONLY);
    Buf m;
    buf_init(&m, 64 << 20);
    double worst = 0;
    for (int it = 0; it < iters; it++) {
        const Buf* src = &corpus[rnd() % nc];
        m.n = 0;
        buf_put(&m, src->p, src->n);
        int nm = 1 + rnd() % 8;
        for (int k = 0; k < nm && m.n; k++) {
            size_t at = rnd() % m.n;
            switch (rnd() % 6) {
            case 0: m.p[at] = (uint8_t)rnd(); break;
            case 1: m.p[at] = "\x00\xFF\x7F\x80\x01\xFE"[rnd() % 6]; break;
            case 2: m.p[at] ^= (uint8_t)(1u << (rnd() % 8)); break;
            case 3: m.n = at; break;                                // truncate
            case 4: if (at + 1 < m.n) { m.p[at] = 0xFF; m.p[at + 1] = 0xFF; } break;
            default: {                                              // duplicate a slice
                size_t len = rnd() % 64;
                uint8_t tmp[64];
                if (at + len <= m.n) { memcpy(tmp, m.p + at, len); buf_put(&m, tmp, len); }
                break;
            }
            }
        }
        size_t offs[2] = { 0, m.n };
        char note[256];
        clock_t t0 = clock();
        convert_picts(devnull, m.p, offs, 1, it % 3 ? 0 : 612, it % 3 ? 0 : 792, "fuzz", "fuzz", 0, note, sizeof note);
        double dt = (double)(clock() - t0) / CLOCKS_PER_SEC;
        if (dt > worst) worst = dt;
        CHECK(dt < 10, "fuzz case %d took %.1f s", it, dt);
    }
    close(devnull);
    buf_free(&m);
    for (int i = 0; i < nc; i++) buf_free(&corpus[i]);
    printf("fuzz: %d mutated pictures, slowest %.3f s\n", iters, worst);
}

int main(int argc, char** argv)
{
    if (argc > 1) outdir = argv[1];
    mkdir(outdir, 0755);
    test_names();
    test_deflate();
    test_shapes(1);
    test_shapes(2);
    test_text_color();
    test_bitmaps();
    test_pixels();
    test_ext_header();
    test_multipage();
    test_real_apps();
    // the pictures as files, for macprint send and QEMU tests
    {
        PB p;
        const char* names[] = { "shapes-v1", "shapes-v2", "text-color", "bitmaps" };
        for (int k = 0; k < 4; k++) {
            if (k < 2) pict_shapes(&p, k + 1);
            else if (k == 2) pict_text_color(&p);
            else pict_bitmaps(&p);
            char path[512];
            snprintf(path, sizeof path, "%s/%s.pict", outdir, names[k]);
            int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd >= 0) { mp_write_all(fd, p.b.p, p.b.n); close(fd); }
            buf_free(&p.b);
        }
    }
    const char* it = getenv("MP_FUZZ_ITERS");
    const char* sd = getenv("MP_FUZZ_SEED");
    rng_state = sd ? (uint32_t)strtoul(sd, 0, 10) : 0x2545F491u;
    if (!rng_state) rng_state = 1;
    fuzz(it ? atoi(it) : 3000);
    printf("test_pict: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
