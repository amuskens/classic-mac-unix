// A tiny PDF structure checker for the tests: header, xref table offsets,
// trailer, every stream's /Length (direct or indirect) and Flate data
// (stored and fixed-Huffman blocks, Adler-32), page count. Independent of
// the writer's code; python3's zlib and qpdf check the same files again
// from the Makefile when they are installed.
#ifndef MP_PDFCHECK_H
#define MP_PDFCHECK_H

#include "../src/util.h"
#include <stdio.h>
#include <stdlib.h>

struct Inflate {
    const uint8_t* p;
    size_t n, pos;
    uint32_t bits;
    int nb;
    bool bad;
};

static int inf_bit(Inflate* z)
{
    if (!z->nb) {
        if (z->pos >= z->n) { z->bad = true; return 0; }
        z->bits = z->p[z->pos++];
        z->nb = 8;
    }
    int b = z->bits & 1;
    z->bits >>= 1;
    z->nb--;
    return b;
}
static unsigned inf_bits(Inflate* z, int n)
{
    unsigned v = 0;
    for (int i = 0; i < n; i++) v |= (unsigned)inf_bit(z) << i;
    return v;
}
// fixed Huffman literal/length symbol (codes are MSB first)
static int inf_fixed_sym(Inflate* z)
{
    unsigned c = 0;
    for (int i = 0; i < 7; i++) c = c << 1 | inf_bit(z);
    if (c <= 0x17) return 256 + c;
    c = c << 1 | inf_bit(z);
    if (c >= 0x30 && c <= 0xBF) return c - 0x30;
    if (c >= 0xC0 && c <= 0xC7) return 280 + c - 0xC0;
    c = c << 1 | inf_bit(z);
    if (c >= 0x190 && c <= 0x1FF) return 144 + c - 0x190;
    z->bad = true;
    return -1;
}

// zlib stream -> out; false on any error
static bool inflate_zlib(const uint8_t* p, size_t n, Buf* out)
{
    static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
                                        35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258 };
    static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
                                      3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0 };
    static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385,
                                        513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
    static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7,
                                      8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
    if (n < 6 || (p[0] & 0x0F) != 8 || ((p[0] << 8) | p[1]) % 31) return false;
    Inflate z = { p, n - 4, 2, 0, 0, false };
    for (;;) {
        int final = inf_bit(&z);
        int type = (int)inf_bits(&z, 2);
        if (z.bad) return false;
        if (type == 0) {
            z.nb = 0;
            if (z.pos + 4 > z.n) return false;
            unsigned len = z.p[z.pos] | z.p[z.pos + 1] << 8, nlen = z.p[z.pos + 2] | z.p[z.pos + 3] << 8;
            if ((len ^ 0xFFFF) != nlen) return false;
            z.pos += 4;
            if (z.pos + len > z.n) return false;
            buf_put(out, z.p + z.pos, len);
            z.pos += len;
        } else if (type == 1) {
            for (;;) {
                int s = inf_fixed_sym(&z);
                if (z.bad) return false;
                if (s < 256) { buf_putc(out, (char)s); continue; }
                if (s == 256) break;
                s -= 257;
                if (s >= 29) return false;
                unsigned len = lbase[s] + inf_bits(&z, lext[s]);
                unsigned dc = 0;
                for (int i = 0; i < 5; i++) dc = dc << 1 | inf_bit(&z);
                if (dc >= 30) return false;
                unsigned dist = dbase[dc] + inf_bits(&z, dext[dc]);
                if (z.bad || dist > out->n) return false;
                for (unsigned i = 0; i < len; i++) buf_putc(out, (char)out->p[out->n - dist]);
            }
        } else {
            return false;   // our writer never makes dynamic blocks
        }
        if (final) break;
    }
    if (out->err) return false;
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < out->n; i++) { a = (a + out->p[i]) % 65521; b = (b + a) % 65521; }
    const uint8_t* t = p + n - 4;
    uint32_t want = (uint32_t)t[0] << 24 | t[1] << 16 | t[2] << 8 | t[3];
    return want == (b << 16 | a) && z.pos <= z.n;
}

struct PdfInfo {
    int pages;
    int objects;
    int streams;
    Buf content;    // all content streams' decoded data, concatenated
    Buf images;     // all image streams' decoded data, concatenated
    int nimages;
    char err[200];
};

static const char* memfind(const char* h, size_t hn, const char* needle)
{
    size_t k = strlen(needle);
    if (k > hn) return 0;
    for (size_t i = 0; i + k <= hn; i++)
        if (!memcmp(h + i, needle, k)) return h + i;
    return 0;
}

static bool pdf_fail(PdfInfo* in, const char* m, long v = -1)
{
    if (v >= 0) snprintf(in->err, sizeof in->err, "%s %ld", m, v);
    else snprintf(in->err, sizeof in->err, "%s", m);
    return false;
}

static bool pdf_check(const uint8_t* d, size_t n, PdfInfo* in)
{
    memset(in, 0, sizeof *in);
    buf_init(&in->content, 256 << 20);
    buf_init(&in->images, 256 << 20);
    const char* s = (const char*)d;
    if (n < 32 || memcmp(s, "%PDF-1.", 7)) return pdf_fail(in, "no header");
    const char* sx = 0;
    for (size_t i = n - 9; i > 0 && i + 30 > n - 64; i--)
        if (!memcmp(s + i, "startxref", 9)) { sx = s + i; break; }
    if (!sx) return pdf_fail(in, "no startxref");
    unsigned long xo = strtoul(sx + 10, 0, 10);
    if (!memfind(sx, n - (sx - s), "%%EOF")) return pdf_fail(in, "no %%EOF");
    if (xo >= n || memcmp(s + xo, "xref\n0 ", 7)) return pdf_fail(in, "bad xref offset", (long)xo);
    char* e;
    long cnt = strtol(s + xo + 7, &e, 10);
    if (cnt < 2 || *e != '\n') return pdf_fail(in, "bad xref count");
    const char* ent = e + 1;
    if ((size_t)(ent - s) + (size_t)cnt * 20 > n) return pdf_fail(in, "xref truncated");
    unsigned long* off = (unsigned long*)calloc(cnt, sizeof *off);
    for (long i = 0; i < cnt; i++) {
        const char* l = ent + i * 20;
        if (l[18] != ' ' && l[18] != '\r') { free(off); return pdf_fail(in, "bad xref entry", i); }
        if (l[17] == 'f') continue;
        if (l[17] != 'n') { free(off); return pdf_fail(in, "bad xref type", i); }
        off[i] = strtoul(l, 0, 10);
        char want[32];
        int wl = snprintf(want, sizeof want, "%ld 0 obj", i);
        if (off[i] + wl > n || memcmp(s + off[i], want, wl)) { free(off); return pdf_fail(in, "xref offset does not point at object", i); }
        in->objects++;
    }
    const char* tr = ent + cnt * 20;
    if (memcmp(tr, "trailer", 7) || !memfind(tr, n - (tr - s), "/Root")) { free(off); return pdf_fail(in, "bad trailer"); }
    // streams
    for (long i = 1; i < cnt; i++) {
        if (!off[i]) continue;
        const char* o = s + off[i];
        size_t rest = n - off[i];
        const char* eo = memfind(o, rest, "endobj");
        if (!eo) { free(off); return pdf_fail(in, "object without endobj", i); }
        const char* st = memfind(o, eo - o, "stream\n");
        if (!st) continue;
        const char* L = memfind(o, st - o, "/Length ");
        if (!L) { free(off); return pdf_fail(in, "stream without Length", i); }
        long ln = strtol(L + 8, &e, 10);
        if (!strncmp(e, " 0 R", 4)) {
            if (ln <= 0 || ln >= cnt || !off[ln]) { free(off); return pdf_fail(in, "bad Length ref", i); }
            const char* lo = s + off[ln];
            lo = strstr(lo, "obj\n");
            if (!lo) { free(off); return pdf_fail(in, "bad Length object", i); }
            ln = strtol(lo + 4, 0, 10);
        }
        const char* data = st + 7;
        if (ln < 0 || (size_t)(data - s) + ln + 10 > n || memcmp(data + ln, "\nendstream", 10)) {
            free(off);
            return pdf_fail(in, "stream Length wrong in object", i);
        }
        in->streams++;
        if (memfind(o, st - o, "/FlateDecode")) {
            Buf out;
            buf_init(&out, 256 << 20);
            if (!inflate_zlib((const uint8_t*)data, ln, &out)) {
                buf_free(&out);
                free(off);
                return pdf_fail(in, "Flate data damaged in object", i);
            }
            // keep only content streams (not images) for the operator checks
            if (!memfind(o, st - o, "/Subtype /Image")) {
                buf_put(&in->content, out.p, out.n);
                buf_putc(&in->content, '\n');
            } else {
                buf_put(&in->images, out.p, out.n);
                in->nimages++;
            }
            buf_free(&out);
        }
    }
    free(off);
    const char* pc = memfind(s, n, "/Type /Pages /Count ");
    if (!pc) return pdf_fail(in, "no page tree");
    in->pages = atoi(pc + 20);
    return true;
}

static int count_str(const Buf* b, const char* needle)
{
    int c = 0;
    size_t k = strlen(needle);
    for (size_t i = 0; i + k <= b->n; i++)
        if (!memcmp(b->p + i, needle, k)) c++;
    return c;
}

#endif
