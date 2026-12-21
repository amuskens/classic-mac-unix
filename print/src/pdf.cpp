#include "pdf.h"
#include "deflate.h"

#include <stdlib.h>

enum { MAX_OBJECTS = 1 << 22, PAGE_CONTENT_LIMIT = 16 << 20 };

static const char* const kFontNames[F_COUNT] = {
    "Times-Roman", "Times-Bold", "Times-Italic", "Times-BoldItalic",
    "Helvetica", "Helvetica-Bold", "Helvetica-Oblique", "Helvetica-BoldOblique",
    "Courier", "Courier-Bold", "Courier-Oblique", "Courier-BoldOblique",
    "Symbol", "ZapfDingbats",
};

const char* pdf_font_name(PdfFont f) { return (unsigned)f < F_COUNT ? kFontNames[f] : "Helvetica"; }

// Advance widths of ASCII 32..126 (1/1000 em), close to the metrics of the
// standard fonts; only used to place underlines.
static const uint16_t kHelvW[95] = {
    278, 278, 355, 556, 556, 889, 667, 191, 333, 333, 389, 584, 278, 333, 278, 278,
    556, 556, 556, 556, 556, 556, 556, 556, 556, 556, 278, 278, 584, 584, 584, 556,
    1015, 667, 667, 722, 722, 667, 611, 778, 722, 278, 500, 667, 556, 833, 722, 778,
    667, 778, 722, 667, 611, 722, 667, 944, 667, 667, 611, 278, 278, 278, 469, 556,
    333, 556, 556, 500, 556, 556, 278, 556, 556, 222, 222, 500, 222, 833, 556, 556,
    556, 556, 333, 500, 278, 556, 500, 722, 500, 500, 500, 334, 260, 334, 584,
};
static const uint16_t kTimesW[95] = {
    250, 333, 408, 500, 500, 833, 778, 180, 333, 333, 500, 564, 250, 333, 250, 278,
    500, 500, 500, 500, 500, 500, 500, 500, 500, 500, 278, 278, 564, 564, 564, 444,
    921, 722, 667, 667, 722, 611, 556, 722, 722, 333, 389, 722, 611, 889, 722, 722,
    556, 722, 667, 556, 611, 722, 722, 944, 722, 722, 611, 333, 278, 333, 469, 500,
    333, 444, 500, 444, 500, 444, 333, 500, 500, 278, 278, 500, 278, 778, 500, 500,
    500, 500, 333, 389, 278, 500, 500, 722, 500, 500, 444, 480, 200, 480, 541,
};

int pdf_char_width(PdfFont f, uint8_t c)
{
    if (f >= F_COUR && f <= F_COUR_BI) return 600;
    if (f == F_SYMBOL || f == F_DINGBATS) return 600;
    bool times = f <= F_TIMES_BI;
    if (c >= 32 && c <= 126) return times ? kTimesW[c - 32] : kHelvW[c - 32];
    return times ? 500 : 556;
}

static void raw(PdfWriter* w, const void* p, size_t n)
{
    if (w->err) return;
    const uint8_t* s = (const uint8_t*)p;
    w->off += n;
    while (n) {
        if (w->on == sizeof w->obuf) {
            if (!mp_write_all(w->fd, w->obuf, w->on)) { w->err = true; return; }
            w->on = 0;
        }
        size_t k = sizeof w->obuf - w->on;
        if (k > n) k = n;
        memcpy(w->obuf + w->on, s, k);
        w->on += k;
        s += k;
        n -= k;
    }
}

static void rawbuf(PdfWriter* w, Buf* b)
{
    if (b->err) { w->err = true; return; }
    raw(w, b->p, b->n);
}

static void rs(PdfWriter* w, const char* s) { raw(w, s, strlen(s)); }

static void rint(PdfWriter* w, unsigned long v)
{
    char t[24];
    int i = sizeof t;
    do { t[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    raw(w, t + i, sizeof t - i);
}

static uint32_t new_obj(PdfWriter* w)
{
    if (w->err) return 0;
    if (w->nobj + 1 >= w->xcap) {
        if (w->xcap >= MAX_OBJECTS) { w->err = true; return 0; }
        size_t cap = w->xcap ? w->xcap * 2 : 256;
        uint32_t* x = (uint32_t*)realloc(w->xref, cap * sizeof *x);
        if (!x) { w->err = true; return 0; }
        memset(x + w->xcap, 0, (cap - w->xcap) * sizeof *x);
        w->xref = x;
        w->xcap = cap;
    }
    return (uint32_t)++w->nobj;
}

static void begin_obj(PdfWriter* w, uint32_t n)
{
    if (w->err || !n || n > w->nobj) { w->err = true; return; }
    if (w->off > 0xFFFFFFF0ul) { w->err = true; return; }
    w->xref[n] = (uint32_t)w->off;
    rint(w, n);
    rs(w, " 0 obj\n");
}

static void end_obj(PdfWriter* w) { rs(w, "\nendobj\n"); }

static void zsink(void* ctx, const uint8_t* p, size_t n) { raw((PdfWriter*)ctx, p, n); }

// "<< dict /Length n 0 R /Filter /FlateDecode >>\nstream\n"
static void stream_begin(PdfWriter* w, uint32_t n, const char* dict_head, Buf* dict_extra)
{
    w->len_obj = new_obj(w);
    begin_obj(w, n);
    rs(w, "<<");
    rs(w, dict_head);
    if (dict_extra) rawbuf(w, dict_extra);
    rs(w, " /Length ");
    rint(w, w->len_obj);
    rs(w, " 0 R /Filter /FlateDecode >>\nstream\n");
    w->stream_start = w->off;
    w->z = w->err ? 0 : deflate_new(zsink, w, 8);
    if (!w->z) w->err = true;
}

static void stream_data(PdfWriter* w, const void* p, size_t n)
{
    if (w->z && !w->err) deflate_write(w->z, p, n);
}

static void stream_end(PdfWriter* w)
{
    if (w->z) {
        deflate_finish(w->z);
        w->z = 0;
    }
    unsigned long len = w->off - w->stream_start;
    rs(w, "\nendstream\nendobj\n");
    begin_obj(w, w->len_obj);
    rint(w, len);
    end_obj(w);
}

// A PDF text string: literal if plain ASCII, else UTF-16BE with a BOM
static void text_string(PdfWriter* w, const char* s)
{
    bool ascii = true;
    for (const char* p = s; *p; p++)
        if ((uint8_t)*p < 0x20 || (uint8_t)*p > 0x7E) ascii = false;
    if (ascii) {
        raw(w, "(", 1);
        for (const char* p = s; *p; p++) {
            if (*p == '(' || *p == ')' || *p == '\\') raw(w, "\\", 1);
            raw(w, p, 1);
        }
        raw(w, ")", 1);
        return;
    }
    static const char hx[] = "0123456789ABCDEF";
    rs(w, "<FEFF");
    const uint8_t* p = (const uint8_t*)s;
    while (*p) {
        uint32_t cp;
        if (*p < 0x80) cp = *p++;
        else if ((*p & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) { cp = (p[0] & 0x1F) << 6 | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            cp = (p[0] & 0x0F) << 12 | (p[1] & 0x3F) << 6 | (p[2] & 0x3F);
            p += 3;
        } else { cp = '?'; p++; while ((*p & 0xC0) == 0x80) p++; }
        char t[4] = { hx[cp >> 12 & 15], hx[cp >> 8 & 15], hx[cp >> 4 & 15], hx[cp & 15] };
        raw(w, t, 4);
    }
    rs(w, ">");
}

bool pdf_begin(PdfWriter* w, int fd, const char* title, const char* creator, long now)
{
    memset(w, 0, sizeof *w);
    w->fd = fd;
    buf_init(&w->pages, 1 << 20);
    buf_init(&w->content, PAGE_CONTENT_LIMIT);
    buf_init(&w->images, 1 << 20);
    mp_strlcpy_utf8(w->title, title ? title : "", sizeof w->title);
    mp_strlcpy_utf8(w->creator, creator ? creator : "", sizeof w->creator);
    // UTC from the Unix time, without libc's time zone code (the converter
    // runs under seccomp and glibc may open /etc/localtime on first use)
    if (now > 0) {
        long days = now / 86400, secs = now % 86400;
        long z = days + 719468, era = z / 146097, doe = z - era * 146097;
        long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
        long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
        long d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
        long y = yoe + era * 400 + (m <= 2);
        Buf b;
        buf_init(&b, 32);
        buf_puts(&b, "D:");
        long v[6] = { y, m, d, secs / 3600, secs / 60 % 60, secs % 60 };
        for (int i = 0; i < 6; i++) {
            if (i && v[i] < 10) buf_putc(&b, '0');
            buf_int(&b, v[i]);
        }
        buf_putc(&b, 'Z');
        if (!b.err && b.n < sizeof w->date) { memcpy(w->date, b.p, b.n); w->date[b.n] = 0; }
        buf_free(&b);
    }
    rs(w, "%PDF-1.4\n%\xE2\xE3\xCF\xD3\n");
    new_obj(w);  // 1: catalog
    new_obj(w);  // 2: pages
    return !w->err;
}

void pdf_page_begin(PdfWriter* w, int width, int height)
{
    if (w->in_page) pdf_page_end(w);
    w->in_page = true;
    w->page_w = width;
    w->page_h = height;
    w->content.n = 0;
    w->images.n = 0;
    w->fonts_used = 0;
}

void pdf_use_font(PdfWriter* w, PdfFont f)
{
    if ((unsigned)f >= F_COUNT) f = F_HELV;
    if (!w->font_obj[f]) w->font_obj[f] = new_obj(w);
    if (f < F_SYMBOL && !w->enc_obj) w->enc_obj = new_obj(w);
    w->fonts_used |= 1u << f;
    buf_puts(&w->content, "/F");
    buf_int(&w->content, f);
}

size_t pdf_image_row_bytes(const PdfImage* im)
{
    size_t bits, comps = im->cs == CS_RGB ? 3 : 1;
    if (im->w <= 0 || !mp_mul((size_t)im->w, comps * (size_t)im->bpc, &bits)) return 0;
    return (bits + 7) / 8;
}

uint32_t pdf_image_begin(PdfWriter* w, const PdfImage* im)
{
    if (w->err || w->z || !w->in_page) return 0;
    if (im->w <= 0 || im->h <= 0 || im->w > 32767 || im->h > 32767) return 0;
    if (im->bpc != 1 && im->bpc != 2 && im->bpc != 4 && im->bpc != 8) return 0;
    if (im->cs == CS_MASK && im->bpc != 1) return 0;
    if (im->cs == CS_INDEXED && (im->ncolors < 1 || im->ncolors > 256 || !im->palette)) return 0;
    uint32_t n = new_obj(w);
    if (!n) return 0;
    Buf d;
    buf_init(&d, 4096);
    buf_puts(&d, " /Type /XObject /Subtype /Image /Width ");
    buf_int(&d, im->w);
    buf_puts(&d, " /Height ");
    buf_int(&d, im->h);
    buf_puts(&d, " /BitsPerComponent ");
    buf_int(&d, im->bpc);
    switch (im->cs) {
    case CS_GRAY: buf_puts(&d, " /ColorSpace /DeviceGray"); break;
    case CS_RGB: buf_puts(&d, " /ColorSpace /DeviceRGB"); break;
    case CS_MASK: buf_puts(&d, im->invert ? " /ImageMask true /Decode [1 0]" : " /ImageMask true"); break;
    case CS_INDEXED: {
        static const char hx[] = "0123456789ABCDEF";
        buf_puts(&d, " /ColorSpace [/Indexed /DeviceRGB ");
        buf_int(&d, im->ncolors - 1);
        buf_puts(&d, " <");
        for (int i = 0; i < im->ncolors * 3; i++) {
            buf_putc(&d, hx[im->palette[i] >> 4]);
            buf_putc(&d, hx[im->palette[i] & 15]);
        }
        buf_puts(&d, ">]");
        break;
    }
    }
    stream_begin(w, n, "", &d);
    buf_free(&d);
    w->img_row_bytes = pdf_image_row_bytes(im);
    w->img_rows_left = im->h;
    uint32_t v = n;
    buf_put(&w->images, &v, sizeof v);
    return w->err ? 0 : n;
}

void pdf_image_row(PdfWriter* w, const uint8_t* row)
{
    if (!w->z || w->img_rows_left <= 0) return;
    stream_data(w, row, w->img_row_bytes);
    w->img_rows_left--;
}

void pdf_image_end(PdfWriter* w)
{
    if (!w->z) return;
    // short images are padded with zero rows
    static const uint8_t zero[256] = { 0 };
    while (w->img_rows_left > 0 && !w->err) {
        size_t left = w->img_row_bytes;
        while (left) {
            size_t k = left < sizeof zero ? left : sizeof zero;
            stream_data(w, zero, k);
            left -= k;
        }
        w->img_rows_left--;
    }
    stream_end(w);
}

void pdf_page_end(PdfWriter* w)
{
    if (!w->in_page) return;
    w->in_page = false;
    if (w->z) { w->err = true; return; }
    if (w->content.err) w->err = true;
    uint32_t c = new_obj(w);
    stream_begin(w, c, "", 0);
    stream_data(w, w->content.p, w->content.n);
    stream_end(w);
    uint32_t p = new_obj(w);
    begin_obj(w, p);
    rs(w, "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 ");
    rint(w, (unsigned long)w->page_w);
    rs(w, " ");
    rint(w, (unsigned long)w->page_h);
    rs(w, "] /Contents ");
    rint(w, c);
    rs(w, " 0 R /Resources << /ProcSet [/PDF /Text /ImageB /ImageC /ImageI]");
    if (w->fonts_used) {
        rs(w, " /Font <<");
        for (int f = 0; f < F_COUNT; f++)
            if (w->fonts_used & 1u << f) {
                rs(w, " /F");
                rint(w, f);
                rs(w, " ");
                rint(w, w->font_obj[f]);
                rs(w, " 0 R");
            }
        rs(w, " >>");
    }
    if (w->images.n) {
        rs(w, " /XObject <<");
        // an image may be used several times; list each object once
        uint32_t* im = (uint32_t*)w->images.p;
        size_t n = w->images.n / sizeof *im;
        for (size_t i = 0; i < n; i++) {
            rs(w, " /Im");
            rint(w, im[i]);
            rs(w, " ");
            rint(w, im[i]);
            rs(w, " 0 R");
        }
        rs(w, " >>");
    }
    rs(w, " >> >>");
    end_obj(w);
    buf_put(&w->pages, &p, sizeof p);
    if (w->pages.err) w->err = true;
}

bool pdf_end(PdfWriter* w)
{
    if (w->in_page) pdf_page_end(w);
    if (w->z) w->err = true;
    if (!w->pages.n && !w->err) {
        // a PDF needs at least one page
        pdf_page_begin(w, 612, 792);
        pdf_page_end(w);
    }
    if (w->enc_obj) {
        begin_obj(w, w->enc_obj);
        // MacRoman characters that WinAnsi lacks, in free code points
        rs(w, "<< /Type /Encoding /BaseEncoding /WinAnsiEncoding /Differences "
              "[24 /dotaccent /ring /hungarumlaut /ogonek /caron 129 /fraction "
              "141 /fi 143 /fl /dotlessi 157 /breve] >>");
        end_obj(w);
    }
    for (int f = 0; f < F_COUNT; f++) {
        if (!w->font_obj[f]) continue;
        begin_obj(w, w->font_obj[f]);
        rs(w, "<< /Type /Font /Subtype /Type1 /BaseFont /");
        rs(w, kFontNames[f]);
        if (f < F_SYMBOL) {
            rs(w, " /Encoding ");
            rint(w, w->enc_obj);
            rs(w, " 0 R");
        }
        rs(w, " >>");
        end_obj(w);
    }
    uint32_t* pg = (uint32_t*)w->pages.p;
    size_t np = w->pages.n / sizeof *pg;
    begin_obj(w, 2);
    rs(w, "<< /Type /Pages /Count ");
    rint(w, np);
    rs(w, " /Kids [");
    for (size_t i = 0; i < np; i++) {
        if (i) rs(w, " ");
        rint(w, pg[i]);
        rs(w, " 0 R");
    }
    rs(w, "] >>");
    end_obj(w);
    begin_obj(w, 1);
    rs(w, "<< /Type /Catalog /Pages 2 0 R >>");
    end_obj(w);
    uint32_t info = new_obj(w);
    begin_obj(w, info);
    rs(w, "<< /Producer (Copland macprintd)");
    if (w->title[0]) { rs(w, " /Title "); text_string(w, w->title); }
    if (w->creator[0]) { rs(w, " /Creator "); text_string(w, w->creator); }
    if (w->date[0]) { rs(w, " /CreationDate ("); rs(w, w->date); rs(w, ")"); }
    rs(w, " >>");
    end_obj(w);
    for (size_t i = 1; i <= w->nobj; i++)
        if (!w->xref[i]) w->err = true;  // allocated but never written
    unsigned long xref_off = w->off;
    rs(w, "xref\n0 ");
    rint(w, w->nobj + 1);
    rs(w, "\n0000000000 65535 f \n");
    for (size_t i = 1; i <= w->nobj && !w->err; i++) {
        char e[21];
        unsigned long v = w->xref[i];
        for (int k = 9; k >= 0; k--) { e[k] = (char)('0' + v % 10); v /= 10; }
        memcpy(e + 10, " 00000 n \n", 10);
        raw(w, e, 20);
    }
    rs(w, "trailer\n<< /Size ");
    rint(w, w->nobj + 1);
    rs(w, " /Root 1 0 R /Info ");
    rint(w, info);
    rs(w, " 0 R >>\nstartxref\n");
    rint(w, xref_off);
    rs(w, "\n%%EOF\n");
    if (!w->err && w->on && !mp_write_all(w->fd, w->obuf, w->on)) w->err = true;
    w->on = 0;
    bool ok = !w->err;
    pdf_abort(w);
    return ok;
}

void pdf_abort(PdfWriter* w)
{
    if (w->z) deflate_free(w->z);
    w->z = 0;
    free(w->xref);
    w->xref = 0;
    buf_free(&w->pages);
    buf_free(&w->content);
    buf_free(&w->images);
}
