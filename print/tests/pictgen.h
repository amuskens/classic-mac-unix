// Synthetic QuickDraw pictures for the tests (big-endian writer, PackBits)
#ifndef MP_PICTGEN_H
#define MP_PICTGEN_H

#include "../src/util.h"

struct PB {
    Buf b;
    int ver;
};

static inline void pb_u8(PB* p, unsigned v) { buf_putc(&p->b, (char)v); }
static inline void pb_u16(PB* p, unsigned v) { pb_u8(p, v >> 8 & 255); pb_u8(p, v & 255); }
static inline void pb_u32(PB* p, uint32_t v) { pb_u16(p, v >> 16); pb_u16(p, v & 0xFFFF); }
static inline void pb_rect(PB* p, int t, int l, int b, int r) { pb_u16(p, t); pb_u16(p, l); pb_u16(p, b); pb_u16(p, r); }
static inline void pb_pt(PB* p, int v, int h) { pb_u16(p, v); pb_u16(p, h); }

static inline void pb_op(PB* p, unsigned op)
{
    if (p->ver == 2) {
        if (p->b.n & 1) pb_u8(p, 0);
        pb_u16(p, op);
    } else {
        pb_u8(p, op);
    }
}

// ext_dpi: 0 for a plain version 2 header, else an extended (-2) header
// at that resolution with srcRect = frame * dpi / 72
static inline void pb_begin(PB* p, int ver, int t, int l, int b, int r, int ext_dpi = 0)
{
    buf_init(&p->b, 64 << 20);
    p->ver = ver;
    pb_u16(p, 0);
    pb_rect(p, t, l, b, r);
    if (ver == 1) {
        pb_u8(p, 0x11);
        pb_u8(p, 0x01);
        return;
    }
    pb_u16(p, 0x0011);
    pb_u16(p, 0x02FF);
    pb_op(p, 0x0C00);
    if (ext_dpi) {
        pb_u16(p, 0xFFFE);
        pb_u16(p, 0);
        pb_u32(p, (uint32_t)ext_dpi << 16);
        pb_u32(p, (uint32_t)ext_dpi << 16);
        pb_rect(p, t * ext_dpi / 72, l * ext_dpi / 72, b * ext_dpi / 72, r * ext_dpi / 72);
        pb_u32(p, 0);
    } else {
        pb_u16(p, 0xFFFF);
        pb_u16(p, 0xFFFF);
        pb_u32(p, (uint32_t)l << 16);
        pb_u32(p, (uint32_t)t << 16);
        pb_u32(p, (uint32_t)r << 16);
        pb_u32(p, (uint32_t)b << 16);
        pb_u32(p, 0);
    }
}

static inline void pb_end(PB* p)
{
    pb_op(p, p->ver == 2 ? 0x00FF : 0xFF);
    if (p->b.n >= 2) {
        p->b.p[0] = (uint8_t)(p->b.n >> 8);
        p->b.p[1] = (uint8_t)p->b.n;
    }
}

// PackBits with `unit`-byte items
static inline void packbits(Buf* o, const uint8_t* s, size_t n, int unit)
{
    size_t items = n / unit, i = 0;
    while (i < items) {
        size_t run = 1;
        while (i + run < items && run < 128 && !memcmp(s + (i + run) * unit, s + i * unit, unit)) run++;
        if (run >= 2) {
            buf_putc(o, (char)(257 - run));
            buf_put(o, s + i * unit, unit);
            i += run;
            continue;
        }
        size_t lit = 1;
        while (i + lit < items && lit < 128) {
            if (i + lit + 1 < items && !memcmp(s + (i + lit) * unit, s + (i + lit + 1) * unit, unit)) break;
            lit++;
        }
        buf_putc(o, (char)(lit - 1));
        buf_put(o, s + i * unit, lit * unit);
        i += lit;
    }
}

// Row data for a bitmap: unpacked if rowBytes < 8 or !packed, else a
// count byte (word if rowBytes > 250) and PackBits per row.
static inline void pb_rows(PB* p, const uint8_t* rows, int h, int rowbytes, size_t unpacked_len,
                           bool packed, int unit)
{
    for (int y = 0; y < h; y++) {
        const uint8_t* row = rows + (size_t)y * unpacked_len;
        if (rowbytes < 8 || !packed) {
            buf_put(&p->b, row, unpacked_len);
            continue;
        }
        Buf t;
        buf_init(&t, 1 << 20);
        packbits(&t, row, unpacked_len, unit);
        if (rowbytes > 250) pb_u16(p, (unsigned)t.n);
        else pb_u8(p, (unsigned)t.n);
        buf_put(&p->b, t.p, t.n);
        buf_free(&t);
    }
}

static inline void pb_pixmap(PB* p, int rowbytes, int t, int l, int b, int r, int packType, int pixelSize,
                             int cmpCount, int cmpSize)
{
    pb_u16(p, 0x8000 | rowbytes);
    pb_rect(p, t, l, b, r);
    pb_u16(p, 0);           // pmVersion
    pb_u16(p, packType);
    pb_u32(p, 0);           // packSize
    pb_u32(p, 72 << 16);
    pb_u32(p, 72 << 16);
    pb_u16(p, pixelSize <= 8 ? 0 : 16);
    pb_u16(p, pixelSize);
    pb_u16(p, cmpCount);
    pb_u16(p, cmpSize);
    pb_u32(p, 0);
    pb_u32(p, 0);
    pb_u32(p, 0);
}

static inline void pb_text(PB* p, const char* s)
{
    size_t n = strlen(s);
    pb_u8(p, (unsigned)n);
    buf_put(&p->b, s, n);
}

#endif
