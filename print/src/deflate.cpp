#include "deflate.h"

#include <stdlib.h>
#include <string.h>

enum {
    WSIZE = 32768,
    WMASK = WSIZE - 1,
    WIN2 = 2 * WSIZE,
    MIN_MATCH = 3,
    MAX_MATCH = 258,
    MIN_LOOKAHEAD = MAX_MATCH + MIN_MATCH + 1,
    MAX_DIST = WSIZE - MIN_LOOKAHEAD,
    HBITS = 13,
    HSIZE = 1 << HBITS,
    NSYM = 8192,        // symbols per block
    CHUNK = 16384,      // input bytes per block (fits a stored block)
    NICE = 64,          // stop searching at this match length
    OUTSZ = 4096,
};

struct Deflater {
    DeflateSink sink;
    void* ctx;
    int max_chain;
    size_t strstart, lookahead, block_start;
    uint32_t adler_a, adler_b;
    uint32_t bitbuf;
    int bitcnt;
    size_t outn, nsym;
    unsigned long cost;     // fixed-Huffman bits of the pending block
    bool header_done;
    uint16_t sym_ll[NSYM];  // literal (d == 0) or match length
    uint16_t sym_d[NSYM];   // match distance, 0 for a literal
    uint16_t head[HSIZE];   // 0 = none (position 0 is never matched)
    uint16_t prev[WSIZE];
    uint8_t out[OUTSZ];
    uint8_t win[WIN2];
};

// Fixed Huffman tables, reversed for the LSB-first bit stream
static uint16_t lit_code[288];
static uint8_t lit_bits[288];
static uint8_t dist_code_rev[30];
static uint16_t len_base[29], dist_base[30];
static uint8_t len_extra[29], dist_extra[30];
static bool tables_done;

static unsigned rev(unsigned v, int n)
{
    unsigned r = 0;
    for (int i = 0; i < n; i++) { r = r << 1 | (v & 1); v >>= 1; }
    return r;
}

static void init_tables()
{
    if (tables_done) return;
    for (int s = 0; s < 288; s++) {
        unsigned code;
        int bits;
        if (s < 144) { code = 0x30 + s; bits = 8; }
        else if (s < 256) { code = 0x190 + (s - 144); bits = 9; }
        else if (s < 280) { code = s - 256; bits = 7; }
        else { code = 0xC0 + (s - 280); bits = 8; }
        lit_code[s] = (uint16_t)rev(code, bits);
        lit_bits[s] = (uint8_t)bits;
    }
    for (int i = 0; i < 30; i++) dist_code_rev[i] = (uint8_t)rev(i, 5);
    int base = 3;
    for (int i = 0; i < 28; i++) {
        int e = i < 8 ? 0 : (i - 4) / 4;
        len_extra[i] = (uint8_t)e;
        len_base[i] = (uint16_t)base;
        base += 1 << e;
    }
    len_extra[28] = 0;
    len_base[28] = 258;
    base = 1;
    for (int i = 0; i < 30; i++) {
        int e = i < 4 ? 0 : (i - 2) / 2;
        dist_extra[i] = (uint8_t)e;
        dist_base[i] = (uint16_t)base;
        base += 1 << e;
    }
    tables_done = true;
}

static int len_index(unsigned len)
{
    if (len == 258) return 28;
    int i = 0;
    while (i < 27 && len_base[i + 1] <= len) i++;
    return i;
}

static int dist_index(unsigned dist)
{
    int i = 0;
    while (i < 29 && dist_base[i + 1] <= dist) i++;
    return i;
}

static void out_flush(Deflater* d)
{
    if (d->outn) d->sink(d->ctx, d->out, d->outn);
    d->outn = 0;
}

static inline void out_byte(Deflater* d, uint8_t b)
{
    if (d->outn == OUTSZ) out_flush(d);
    d->out[d->outn++] = b;
}

static inline void put_bits(Deflater* d, uint32_t v, int n)
{
    d->bitbuf |= v << d->bitcnt;
    d->bitcnt += n;
    while (d->bitcnt >= 8) {
        out_byte(d, (uint8_t)d->bitbuf);
        d->bitbuf >>= 8;
        d->bitcnt -= 8;
    }
}

static void align_byte(Deflater* d)
{
    if (d->bitcnt) put_bits(d, 0, 8 - d->bitcnt);
}

static void header(Deflater* d)
{
    if (d->header_done) return;
    out_byte(d, 0x78);
    out_byte(d, 0x01);
    d->header_done = true;
}

// Emit the pending symbols as one non-final block, fixed or stored,
// whichever is smaller.
static void flush_block(Deflater* d)
{
    size_t raw = d->strstart - d->block_start;
    if (!raw) return;
    header(d);
    unsigned long fixed_bits = 3 + d->cost + 7;
    unsigned long stored_bits = 3 + 7 + 32 + (unsigned long)raw * 8;
    if (stored_bits < fixed_bits) {
        put_bits(d, 0, 3);  // BFINAL 0, BTYPE 00
        align_byte(d);
        out_byte(d, (uint8_t)raw);
        out_byte(d, (uint8_t)(raw >> 8));
        out_byte(d, (uint8_t)~raw);
        out_byte(d, (uint8_t)(~raw >> 8));
        const uint8_t* p = d->win + d->block_start;
        for (size_t i = 0; i < raw; i++) out_byte(d, p[i]);
    } else {
        put_bits(d, 2, 3);  // BFINAL 0, BTYPE 01
        for (size_t i = 0; i < d->nsym; i++) {
            unsigned dist = d->sym_d[i];
            if (!dist) {
                unsigned s = d->sym_ll[i];
                put_bits(d, lit_code[s], lit_bits[s]);
                continue;
            }
            unsigned len = d->sym_ll[i];
            int li = len_index(len);
            put_bits(d, lit_code[257 + li], lit_bits[257 + li]);
            if (len_extra[li]) put_bits(d, len - len_base[li], len_extra[li]);
            int di = dist_index(dist);
            put_bits(d, dist_code_rev[di], 5);
            if (dist_extra[di]) put_bits(d, dist - dist_base[di], dist_extra[di]);
        }
        put_bits(d, lit_code[256], lit_bits[256]);
    }
    d->nsym = 0;
    d->cost = 0;
    d->block_start = d->strstart;
}

static inline unsigned hash3(const uint8_t* p)
{
    return ((unsigned)p[0] << 10 ^ (unsigned)p[1] << 5 ^ p[2]) & (HSIZE - 1);
}

static inline void insert(Deflater* d, size_t s)
{
    unsigned h = hash3(d->win + s);
    d->prev[s & WMASK] = d->head[h];
    d->head[h] = (uint16_t)s;
}

static void process(Deflater* d, bool flush)
{
    while (d->lookahead >= MIN_LOOKAHEAD || (flush && d->lookahead)) {
        size_t s = d->strstart;
        unsigned best = 0, best_dist = 0;
        if (d->lookahead >= MIN_MATCH) {
            unsigned h = hash3(d->win + s);
            unsigned cand = d->head[h];
            d->prev[s & WMASK] = (uint16_t)cand;
            d->head[h] = (uint16_t)s;
            unsigned maxlen = d->lookahead < MAX_MATCH ? (unsigned)d->lookahead : MAX_MATCH;
            int chain = d->max_chain;
            const uint8_t* a = d->win + s;
            while (cand && cand < s && s - cand <= MAX_DIST && chain-- > 0) {
                const uint8_t* b = d->win + cand;
                if (b[best] == a[best] && b[0] == a[0] && b[1] == a[1]) {
                    unsigned l = 2;
                    while (l < maxlen && a[l] == b[l]) l++;
                    if (l > best) {
                        best = l;
                        best_dist = (unsigned)(s - cand);
                        if (l >= NICE || l >= maxlen) break;
                    }
                }
                unsigned nx = d->prev[cand & WMASK];
                if (nx >= cand) break;  // stale entry from before a slide
                cand = nx;
            }
        }
        if (best >= MIN_MATCH) {
            d->sym_ll[d->nsym] = (uint16_t)best;
            d->sym_d[d->nsym] = (uint16_t)best_dist;
            d->nsym++;
            int li = len_index(best), di = dist_index(best_dist);
            d->cost += lit_bits[257 + li] + len_extra[li] + 5 + dist_extra[di];
            // hash the positions inside the match
            for (unsigned i = 1; i < best; i++)
                if (d->lookahead - i >= MIN_MATCH) insert(d, s + i);
            d->strstart += best;
            d->lookahead -= best;
        } else {
            uint8_t c = d->win[s];
            d->sym_ll[d->nsym] = c;
            d->sym_d[d->nsym] = 0;
            d->nsym++;
            d->cost += lit_bits[c];
            d->strstart++;
            d->lookahead--;
        }
        if (d->nsym == NSYM || d->strstart - d->block_start >= CHUNK) flush_block(d);
    }
}

static void slide(Deflater* d)
{
    flush_block(d);
    size_t keep = d->strstart + d->lookahead - WSIZE;
    memmove(d->win, d->win + WSIZE, keep);
    d->strstart -= WSIZE;
    d->block_start = d->strstart;
    for (int i = 0; i < HSIZE; i++) d->head[i] = d->head[i] >= WSIZE ? (uint16_t)(d->head[i] - WSIZE) : 0;
    for (int i = 0; i < WSIZE; i++) d->prev[i] = d->prev[i] >= WSIZE ? (uint16_t)(d->prev[i] - WSIZE) : 0;
}

static void adler(Deflater* d, const uint8_t* p, size_t n)
{
    uint32_t a = d->adler_a, b = d->adler_b;
    while (n) {
        size_t k = n < 5552 ? n : 5552;
        n -= k;
        while (k--) { a += *p++; b += a; }
        a %= 65521;
        b %= 65521;
    }
    d->adler_a = a;
    d->adler_b = b;
}

Deflater* deflate_new(DeflateSink sink, void* ctx, int max_chain)
{
    init_tables();
    Deflater* d = (Deflater*)calloc(1, sizeof(Deflater));
    if (!d) return 0;
    d->sink = sink;
    d->ctx = ctx;
    d->max_chain = max_chain > 0 ? max_chain : 8;
    d->adler_a = 1;
    // position 0 can never be a match source ("none" in head/prev), so
    // start at 1: the first byte is still compressed normally
    d->strstart = d->block_start = 1;
    return d;
}

void deflate_write(Deflater* d, const void* p, size_t n)
{
    const uint8_t* s = (const uint8_t*)p;
    adler(d, s, n);
    while (n) {
        size_t end = d->strstart + d->lookahead;
        if (end == WIN2) {
            slide(d);
            end = d->strstart + d->lookahead;
        }
        size_t k = WIN2 - end;
        if (k > n) k = n;
        memcpy(d->win + end, s, k);
        d->lookahead += k;
        s += k;
        n -= k;
        process(d, false);
    }
}

void deflate_finish(Deflater* d)
{
    process(d, true);
    flush_block(d);
    header(d);
    put_bits(d, 3, 3);  // BFINAL 1, BTYPE 01
    put_bits(d, lit_code[256], lit_bits[256]);
    align_byte(d);
    uint32_t ad = d->adler_b << 16 | d->adler_a;
    out_byte(d, (uint8_t)(ad >> 24));
    out_byte(d, (uint8_t)(ad >> 16));
    out_byte(d, (uint8_t)(ad >> 8));
    out_byte(d, (uint8_t)ad);
    out_flush(d);
    free(d);
}

void deflate_free(Deflater* d) { free(d); }
