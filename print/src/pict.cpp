// QuickDraw pictures to PDF. Coordinates: the page content starts with a
// matrix that maps picture coordinates (y down, 72 dpi, or the extended
// version 2 header's resolution) to PDF points (y up), so every QuickDraw
// coordinate is written as it is. Paths use 1/64 point units internally
// (buf_fix64) for half-pen insets and Bezier control points.
#include "pict.h"

#include <stdlib.h>

namespace {

enum {
    MAX_DIM = 16384,            // bitmap width/height
    MAX_OPS = 4000000,          // opcodes per page
    CONTENT_SOFT_LIMIT = 15 << 20,
    MAX_REGION_RECTS = 20000,
    MAX_SPANS = 1024,           // inversion points per region row
};

struct Rd {
    const uint8_t* p;
    size_t n, pos;
    bool bad;
};

static inline bool have(Rd* r, size_t k)
{
    if (r->bad || k > r->n - r->pos) {
        r->bad = true;
        r->pos = r->n;
        return false;
    }
    return true;
}
static unsigned u8(Rd* r) { return have(r, 1) ? r->p[r->pos++] : 0; }
static unsigned u16(Rd* r)
{
    if (!have(r, 2)) return 0;
    unsigned v = (unsigned)r->p[r->pos] << 8 | r->p[r->pos + 1];
    r->pos += 2;
    return v;
}
static int s16(Rd* r) { return (int16_t)u16(r); }
static uint32_t u32(Rd* r)
{
    uint32_t hi = u16(r);
    return hi << 16 | u16(r);
}
static void skip(Rd* r, size_t k)
{
    if (have(r, k)) r->pos += k;
}
static const uint8_t* bytes(Rd* r, size_t k)
{
    if (!have(r, k)) return 0;
    const uint8_t* q = r->p + r->pos;
    r->pos += k;
    return q;
}

struct Rect { int t, l, b, r; };
struct Rgb { uint16_t r, g, b; };
struct Pat {
    bool color;
    Rgb rgb;
    uint8_t bits[8];
};

static Rect rd_rect(Rd* r)
{
    Rect x;
    x.t = s16(r);
    x.l = s16(r);
    x.b = s16(r);
    x.r = s16(r);
    return x;
}
static bool empty(const Rect& r) { return r.r <= r.l || r.b <= r.t; }

enum { FAM_TIMES, FAM_HELV, FAM_COUR, FAM_SYMBOL, FAM_DING };
enum { V_FRAME, V_PAINT, V_ERASE, V_INVERT, V_FILL };

struct FontName { int id, fam; };

struct St {
    PdfWriter* pdf;
    Buf* c;
    Rd rd;
    int ver;
    int ox, oy;                 // Origin opcode offsets
    int pnx, pny, pnw, pnh, pnMode;
    Pat pnPat, fillPat, bkPat;
    Rgb fg, bg;
    int ovw, ovh;
    int txFont, txFace, txSize, txMode, txx, txy;
    long spExtra;               // Fixed
    int chExtra;                // 4.12
    int rnh, rnv, rdh, rdv;     // TxRatio
    FontName fonts[64];
    int nfonts;
    Rect last;
    const uint8_t* lastPoly;
    size_t lastPolyLen;
    const uint8_t* lastRgn;
    size_t lastRgnLen;
    // PDF graphics state cache
    bool clipq;
    bool fillValid, strokeValid;
    Rgb fillCur, strokeCur;
    long lwCur, tcCur, twCur;
    int trCur;
    // notes
    char* note;
    size_t notesz;
    bool psNoted, rgnFrameNoted, xorNoted;
};

static void add_note(St* s, const char* msg, long v = -1)
{
    if (!s->note || !s->notesz) return;
    size_t n = strlen(s->note);
    Buf b;
    buf_init(&b, 256);
    if (n) buf_puts(&b, "; ");
    buf_puts(&b, msg);
    if (v >= 0) { buf_putc(&b, ' '); buf_int(&b, v); }
    if (!b.err && n + b.n < s->notesz) {
        memcpy(s->note + n, b.p, b.n);
        s->note[n + b.n] = 0;
    }
    buf_free(&b);
}

// ---------------------------------------------------------------- output

static inline void sp(St* s) { buf_putc(s->c, ' '); }
static void f64(St* s, long v) { buf_fix64(s->c, v); sp(s); }
static void op(St* s, const char* o) { buf_puts(s->c, o); buf_putc(s->c, '\n'); }
static inline long X(St* s, int x) { return ((long)x - s->ox) * 64; }
static inline long Y(St* s, int y) { return ((long)y - s->oy) * 64; }

static void comp(St* s, uint16_t v)
{
    buf_ratio(s->c, v, 65535);
    sp(s);
}
static bool same(const Rgb& a, const Rgb& b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

static void set_fill(St* s, Rgb c)
{
    if (s->fillValid && same(c, s->fillCur)) return;
    comp(s, c.r); comp(s, c.g); comp(s, c.b);
    op(s, "rg");
    s->fillValid = true;
    s->fillCur = c;
}
static void set_stroke(St* s, Rgb c)
{
    if (s->strokeValid && same(c, s->strokeCur)) return;
    comp(s, c.r); comp(s, c.g); comp(s, c.b);
    op(s, "RG");
    s->strokeValid = true;
    s->strokeCur = c;
}
static void set_lw(St* s, long w64)
{
    if (s->lwCur == w64) return;
    f64(s, w64);
    op(s, "w");
    s->lwCur = w64;
}
static void invalidate(St* s)
{
    s->fillValid = s->strokeValid = false;
    s->lwCur = s->tcCur = s->twCur = -1;
    s->trCur = -1;
}

static void pm(St* s, long x, long y) { f64(s, x); f64(s, y); op(s, "m"); }
static void pl(St* s, long x, long y) { f64(s, x); f64(s, y); op(s, "l"); }
static void pc(St* s, long x1, long y1, long x2, long y2, long x3, long y3)
{
    f64(s, x1); f64(s, y1); f64(s, x2); f64(s, y2); f64(s, x3); f64(s, y3);
    op(s, "c");
}
static void pre(St* s, long l, long t, long r, long b)
{
    f64(s, l); f64(s, t); f64(s, r - l); f64(s, b - t);
    op(s, "re");
}

// ---------------------------------------------------------------- colour

static Rgb rgb(unsigned r, unsigned g, unsigned b)
{
    Rgb c = { (uint16_t)r, (uint16_t)g, (uint16_t)b };
    return c;
}

static Rgb old_color(uint32_t v)
{
    switch (v) {
    case 30: return rgb(0xFFFF, 0xFFFF, 0xFFFF);   // whiteColor
    case 69: return rgb(0xFFFF, 0xFFFF, 0);        // yellowColor
    case 137: return rgb(0xFFFF, 0, 0xFFFF);       // magentaColor
    case 205: return rgb(0xFFFF, 0, 0);            // redColor
    case 273: return rgb(0, 0xFFFF, 0xFFFF);       // cyanColor
    case 341: return rgb(0, 0x8000, 0);            // greenColor
    case 409: return rgb(0, 0, 0xFFFF);            // blueColor
    default: return rgb(0, 0, 0);                  // blackColor (33)
    }
}

static int coverage(const Pat& p)
{
    int n = 0;
    for (int i = 0; i < 8; i++) n += __builtin_popcount(p.bits[i]);
    return n;
}

static Rgb mix(Rgb a, Rgb b, int cov)
{
    Rgb c;
    c.r = (uint16_t)(((uint32_t)a.r * cov + (uint32_t)b.r * (64 - cov)) / 64);
    c.g = (uint16_t)(((uint32_t)a.g * cov + (uint32_t)b.g * (64 - cov)) / 64);
    c.b = (uint16_t)(((uint32_t)a.b * cov + (uint32_t)b.b * (64 - cov)) / 64);
    return c;
}

// The colour a pattern and transfer mode paint with; false if nothing is
// drawn (xor and invert modes, transparent patterns).
static bool pat_color(St* s, const Pat& p, int mode, Rgb* out)
{
    if (mode >= 32) mode = 8;           // arithmetic modes: as copy
    if (mode < 8) mode += 8;            // source modes used as pattern modes
    if ((mode & 3) == 2) {              // patXor, notPatXor
        if (!s->xorNoted) add_note(s, "xor drawing left out");
        s->xorNoted = true;
        return false;
    }
    if (p.color) {
        *out = (mode & 3) == 3 ? s->bg : p.rgb;
        return true;
    }
    int cov = coverage(p);
    if (mode & 4) cov = 64 - cov;
    switch (mode & 3) {
    case 0: *out = mix(s->fg, s->bg, cov); return true;
    case 1: if (!cov) return false; *out = mix(s->fg, s->bg, cov); return true;
    default: if (!cov) return false; *out = s->bg; return true;
    }
}

static bool verb_color(St* s, int verb, Rgb* out)
{
    switch (verb) {
    case V_FRAME:
    case V_PAINT: return pat_color(s, s->pnPat, s->pnMode, out);
    case V_ERASE: return pat_color(s, s->bkPat, 8, out);
    case V_FILL: return pat_color(s, s->fillPat, 8, out);
    default: return false;  // invert: no equivalent on paper
    }
}

// ---------------------------------------------------------------- shapes

static int32_t sin_deg(int a)
{
    static const int32_t kSin[91] = {
        0, 1144, 2287, 3430, 4572, 5712, 6850, 7987, 9121, 10252,
        11380, 12505, 13626, 14742, 15855, 16962, 18064, 19161, 20252, 21336,
        22415, 23486, 24550, 25607, 26656, 27697, 28729, 29753, 30767, 31772,
        32768, 33754, 34729, 35693, 36647, 37590, 38521, 39441, 40348, 41243,
        42126, 42995, 43852, 44695, 45525, 46341, 47143, 47930, 48703, 49461,
        50203, 50931, 51643, 52339, 53020, 53684, 54332, 54963, 55578, 56175,
        56756, 57319, 57865, 58393, 58903, 59396, 59870, 60326, 60764, 61183,
        61584, 61966, 62328, 62672, 62997, 63303, 63589, 63856, 64104, 64332,
        64540, 64729, 64898, 65048, 65177, 65287, 65376, 65446, 65496, 65526,
        65536,
    };
    a %= 360;
    if (a < 0) a += 360;
    if (a <= 90) return kSin[a];
    if (a <= 180) return kSin[180 - a];
    if (a <= 270) return -kSin[a - 180];
    return -kSin[360 - a];
}

// 4/3 tan(theta/4) * 65536 for theta = 0..90 degrees
static const int32_t kArcK[91] = {
    0, 381, 763, 1144, 1525, 1907, 2288, 2670, 3051, 3433,
    3815, 4197, 4579, 4962, 5344, 5727, 6110, 6494, 6877, 7261,
    7645, 8029, 8414, 8799, 9184, 9570, 9956, 10342, 10729, 11116,
    11504, 11892, 12281, 12670, 13059, 13449, 13840, 14231, 14623, 15015,
    15408, 15801, 16195, 16590, 16985, 17381, 17778, 18175, 18573, 18972,
    19372, 19772, 20174, 20576, 20978, 21382, 21787, 22192, 22598, 23006,
    23414, 23823, 24233, 24644, 25056, 25469, 25884, 26299, 26715, 27133,
    27551, 27971, 28392, 28814, 29237, 29662, 30088, 30515, 30943, 31373,
    31804, 32237, 32671, 33106, 33543, 33981, 34420, 34862, 35304, 35749,
    36195,
};

// Elliptical arc inside (l,t,r,b) (1/64 units). QuickDraw angles: degrees
// clockwise from 12 o'clock, measured as if the rectangle were square.
static void arc_path(St* s, long l, long t, long r, long b, int start, int sweep, bool move)
{
    long long cx = ((long long)l + r) / 2, cy = ((long long)t + b) / 2;
    long long rx = ((long long)r - l) / 2, ry = ((long long)b - t) / 2;
    long long x0 = cx + rx * sin_deg(start) / 65536, y0 = cy - ry * sin_deg(start + 90) / 65536;
    if (move) pm(s, (long)x0, (long)y0);
    else pl(s, (long)x0, (long)y0);
    int a = start;
    int left = sweep;
    while (left) {
        int step = left > 90 ? 90 : left < -90 ? -90 : left;
        int b2 = a + step;
        long long k = step > 0 ? kArcK[step] : -kArcK[-step];
        long long sa = sin_deg(a), ca = sin_deg(a + 90), sb = sin_deg(b2), cb = sin_deg(b2 + 90);
        long long x3 = cx + rx * sb / 65536, y3 = cy - ry * cb / 65536;
        long long x1 = x0 + (k * (rx * ca / 65536)) / 65536;
        long long y1 = y0 + (k * (ry * sa / 65536)) / 65536;
        long long x2 = x3 - (k * (rx * cb / 65536)) / 65536;
        long long y2 = y3 - (k * (ry * sb / 65536)) / 65536;
        pc(s, (long)x1, (long)y1, (long)x2, (long)y2, (long)x3, (long)y3);
        x0 = x3;
        y0 = y3;
        a = b2;
        left -= step;
    }
}

static void oval_path(St* s, long l, long t, long r, long b)
{
    arc_path(s, l, t, r, b, 0, 360, true);
    op(s, "h");
}

static void rrect_path(St* s, long l, long t, long r, long b, long ow, long oh)
{
    long w = r - l, h = b - t;
    long rx = (ow < w ? ow : w) / 2, ry = (oh < h ? oh : h) / 2;
    if (rx <= 0 || ry <= 0) {
        pre(s, l, t, r, b);
        return;
    }
    const long long K = 36195;  // 0.5523 * 65536
    long kx = (long)(rx * K / 65536), ky = (long)(ry * K / 65536);
    pm(s, l + rx, t);
    pl(s, r - rx, t);
    pc(s, r - rx + kx, t, r, t + ry - ky, r, t + ry);
    pl(s, r, b - ry);
    pc(s, r, b - ry + ky, r - rx + kx, b, r - rx, b);
    pl(s, l + rx, b);
    pc(s, l + rx - kx, b, l, b - ry + ky, l, b - ry);
    pl(s, l, t + ry);
    pc(s, l, t + ry - ky, l + rx - kx, t, l + rx, t);
    op(s, "h");
}

enum { SH_RECT, SH_RRECT, SH_OVAL };

static void do_shape(St* s, int verb, int shape, Rect rc)
{
    Rgb col;
    if (empty(rc) || !verb_color(s, verb, &col)) return;
    long l = X(s, rc.l), t = Y(s, rc.t), r = X(s, rc.r), b = Y(s, rc.b);
    long ow = (long)s->ovw * 64, oh = (long)s->ovh * 64;
    set_fill(s, col);
    bool ring = false;
    long pw = (long)s->pnw * 64, ph = (long)s->pnh * 64;
    if (verb == V_FRAME) {
        if (pw <= 0 || ph <= 0) return;
        ring = 2 * pw < r - l && 2 * ph < b - t;
    }
    for (int pass = 0; pass < (ring ? 2 : 1); pass++) {
        long in = pass ? 1 : 0;
        long L = l + in * pw, T = t + in * ph, R = r - in * pw, B = b - in * ph;
        if (shape == SH_RECT) pre(s, L, T, R, B);
        else if (shape == SH_OVAL) oval_path(s, L, T, R, B);
        else rrect_path(s, L, T, R, B, ow - 2 * in * pw, oh - 2 * in * ph);
    }
    op(s, ring ? "f*" : "f");
}

static void do_arc(St* s, int verb, Rect rc, int start, int sweep)
{
    Rgb col;
    if (empty(rc) || !sweep || !verb_color(s, verb, &col)) return;
    if (sweep > 360) sweep = 360;
    if (sweep < -360) sweep = -360;
    long l = X(s, rc.l), t = Y(s, rc.t), r = X(s, rc.r), b = Y(s, rc.b);
    if (verb == V_FRAME) {
        long pw = (long)s->pnw * 64, ph = (long)s->pnh * 64;
        if (pw <= 0 || ph <= 0) return;
        // the pen runs inside the oval: stroke the curve half a pen in
        set_stroke(s, col);
        set_lw(s, (pw + ph) / 2);
        arc_path(s, l + pw / 2, t + ph / 2, r - pw / 2, b - ph / 2, start, sweep, true);
        op(s, "S");
        return;
    }
    set_fill(s, col);
    pm(s, (l + r) / 2, (t + b) / 2);
    arc_path(s, l, t, r, b, start, sweep, false);
    op(s, "h f");
}

// The area the pen rectangle sweeps from (x1,y1) to (x2,y2): the convex
// hull of the pen at both ends. 1/64 units in, path out (no paint).
static void pen_hull(St* s, long x1, long y1, long x2, long y2, long pw, long ph)
{
    long px[8] = { x1, x1 + pw, x1 + pw, x1, x2, x2 + pw, x2 + pw, x2 };
    long py[8] = { y1, y1, y1 + ph, y1 + ph, y2, y2, y2 + ph, y2 + ph };
    // sort by x, then y
    int idx[8];
    for (int i = 0; i < 8; i++) idx[i] = i;
    for (int i = 1; i < 8; i++)
        for (int j = i; j > 0; j--) {
            int a = idx[j - 1], b = idx[j];
            if (px[a] > px[b] || (px[a] == px[b] && py[a] > py[b])) { idx[j - 1] = b; idx[j] = a; }
            else break;
        }
    int h[16], k = 0;
    // monotone chain
    for (int pass = 0; pass < 2; pass++) {
        int start = k;
        for (int ii = 0; ii < 8; ii++) {
            int i = pass ? idx[7 - ii] : idx[ii];
            while (k >= start + 2) {
                int a = h[k - 2], b = h[k - 1];
                long long cr = (long long)(px[b] - px[a]) * (py[i] - py[a]) -
                               (long long)(py[b] - py[a]) * (px[i] - px[a]);
                if (cr > 0) break;
                k--;
            }
            h[k++] = i;
        }
        k--;  // last point is the first of the other chain
    }
    if (k < 3) {
        // degenerate (cannot happen with pw, ph > 0); draw the pen box
        pre(s, x1, y1, x1 + pw, y1 + ph);
        return;
    }
    pm(s, px[h[0]], py[h[0]]);
    for (int i = 1; i < k; i++) pl(s, px[h[i]], py[h[i]]);
    op(s, "h");
}

static void do_line(St* s, int x1, int y1, int x2, int y2)
{
    Rgb col;
    if (s->pnw <= 0 || s->pnh <= 0 || !pat_color(s, s->pnPat, s->pnMode, &col)) return;
    set_fill(s, col);
    pen_hull(s, X(s, x1), Y(s, y1), X(s, x2), Y(s, y2), (long)s->pnw * 64, (long)s->pnh * 64);
    op(s, "f");
}

// Polygon: size word (including itself), bounding box, points (v, h)
static void do_poly(St* s, int verb, const uint8_t* p, size_t len)
{
    Rgb col;
    if (!p || len < 10 || !verb_color(s, verb, &col)) return;
    size_t np = (len - 10) / 4;
    if (np < 2) return;
    const uint8_t* q = p + 10;
    #define PV(i) ((int)(int16_t)(q[(i) * 4] << 8 | q[(i) * 4 + 1]))
    #define PH(i) ((int)(int16_t)(q[(i) * 4 + 2] << 8 | q[(i) * 4 + 3]))
    set_fill(s, col);
    if (verb == V_FRAME) {
        if (s->pnw <= 0 || s->pnh <= 0) return;
        long pw = (long)s->pnw * 64, ph = (long)s->pnh * 64;
        for (size_t i = 0; i + 1 < np; i++)
            pen_hull(s, X(s, PH(i)), Y(s, PV(i)), X(s, PH(i + 1)), Y(s, PV(i + 1)), pw, ph);
        op(s, "f");
        return;
    }
    pm(s, X(s, PH(0)), Y(s, PV(0)));
    for (size_t i = 1; i < np; i++) pl(s, X(s, PH(i)), Y(s, PV(i)));
    op(s, "h f*");
    #undef PV
    #undef PH
}

// Regions: size word, bounding box, then rows of inversion points:
// y, x1, x2, ..., 0x7FFF, ..., 0x7FFF. A row's spans are the running
// XOR of all inversion x's so far, paired up. Writes "re" paths for the
// spans; falls back to the bounding box past MAX_REGION_RECTS.
static bool region_path(St* s, const uint8_t* p, size_t len)
{
    if (!p || len < 10) return false;
    Rd r = { p, len, 2, false };
    Rect bb = rd_rect(&r);
    if (empty(bb)) return false;
    if (len < 12) {
        pre(s, X(s, bb.l), Y(s, bb.t), X(s, bb.r), Y(s, bb.b));
        return true;
    }
    int16_t* cur = (int16_t*)malloc(2 * MAX_SPANS * sizeof(int16_t));
    if (!cur) return false;
    int16_t* row = cur + MAX_SPANS;
    int16_t* tmp = (int16_t*)malloc(MAX_SPANS * sizeof(int16_t));
    if (!tmp) { free(cur); return false; }
    int ncur = 0;
    long rects = 0;
    bool have_prev = false, ok = true;
    int prev_y = 0;
    size_t mark = s->c->n;
    while (ok) {
        if (r.pos + 2 > r.n) break;     // unterminated: use what we have
        int y = s16(&r);
        if (y == 0x7FFF) break;
        if (have_prev && y < prev_y) break;
        if (have_prev && y > prev_y)
            for (int i = 0; i + 1 < ncur; i += 2) {
                if (++rects > MAX_REGION_RECTS) { ok = false; break; }
                pre(s, X(s, cur[i]), Y(s, prev_y), X(s, cur[i + 1]), Y(s, y));
            }
        int nrow = 0;
        for (;;) {
            if (r.pos + 2 > r.n) { r.bad = true; break; }
            int x = s16(&r);
            if (x == 0x7FFF) break;
            if (nrow == MAX_SPANS) { ok = false; break; }
            // insertion sort
            int j = nrow++;
            while (j > 0 && row[j - 1] > x) { row[j] = row[j - 1]; j--; }
            row[j] = (int16_t)x;
        }
        if (r.bad) break;
        // cur ^= row (both sorted; equal points cancel)
        int a = 0, b = 0, n = 0;
        while (a < ncur || b < nrow) {
            int v;
            if (b >= nrow || (a < ncur && cur[a] < row[b])) v = cur[a++];
            else if (a >= ncur || row[b] < cur[a]) v = row[b++];
            else { a++; b++; continue; }
            if (n > 0 && tmp[n - 1] == v) { n--; continue; }
            if (n == MAX_SPANS) { ok = false; break; }
            tmp[n++] = (int16_t)v;
        }
        memcpy(cur, tmp, n * sizeof *cur);
        ncur = n;
        prev_y = y;
        have_prev = true;
    }
    free(cur);
    free(tmp);
    if (!ok) {
        s->c->n = mark;     // too complex: the bounding box instead
        pre(s, X(s, bb.l), Y(s, bb.t), X(s, bb.r), Y(s, bb.b));
        add_note(s, "complex region drawn as its bounding box");
    }
    return true;
}

static void do_region(St* s, int verb, const uint8_t* p, size_t len)
{
    Rgb col;
    if (verb == V_FRAME) {
        if (!s->rgnFrameNoted) add_note(s, "FrameRgn left out");
        s->rgnFrameNoted = true;
        return;
    }
    if (!verb_color(s, verb, &col)) return;
    set_fill(s, col);
    if (region_path(s, p, len)) op(s, "f");
}

static void set_clip(St* s, const uint8_t* p, size_t len)
{
    if (s->clipq) op(s, "Q");
    op(s, "q");
    invalidate(s);
    s->clipq = true;
    if (!region_path(s, p, len)) op(s, "0 0 0 0 re");
    op(s, "W n");
}

// Reads a region or polygon (size word first); returns its bytes
static const uint8_t* rd_sized(Rd* r, size_t* len, size_t min)
{
    size_t at = r->pos;
    size_t n = u16(r);
    if (r->bad || n < min || n < 2) {
        r->bad = true;
        return 0;
    }
    skip(r, n - 2);
    if (r->bad) return 0;
    *len = n;
    return r->p + at;
}

// ---------------------------------------------------------------- text

static int fam_from_name(const uint8_t* nm, size_t n)
{
    static const struct { const char* name; int fam; } map[] = {
        { "times", FAM_TIMES }, { "new york", FAM_TIMES },
        { "helvetica", FAM_HELV }, { "geneva", FAM_HELV }, { "chicago", FAM_HELV }, { "arial", FAM_HELV },
        { "courier", FAM_COUR }, { "monaco", FAM_COUR },
        { "symbol", FAM_SYMBOL },
        { "zapf dingbats", FAM_DING }, { "zapfdingbats", FAM_DING },
    };
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++) {
        size_t k = strlen(map[i].name);
        if (n < k) continue;
        size_t j = 0;
        while (j < k && (nm[j] | 0x20) == map[i].name[j]) j++;
        if (j == k) return map[i].fam;
    }
    return FAM_HELV;
}

static int font_family(St* s)
{
    for (int i = 0; i < s->nfonts; i++)
        if (s->fonts[i].id == s->txFont) return s->fonts[i].fam;
    switch (s->txFont) {
    case 2: case 20: return FAM_TIMES;     // New York, Times
    case 4: case 22: return FAM_COUR;      // Monaco, Courier
    case 23: return FAM_SYMBOL;
    default: return FAM_HELV;              // Chicago, Geneva, Helvetica, others
    }
}

static PdfFont pdf_font(int fam, int face)
{
    int v = (face & 1 ? 1 : 0) + (face & 2 ? 2 : 0);
    switch (fam) {
    case FAM_TIMES: return (PdfFont)(F_TIMES + v);
    case FAM_COUR: return (PdfFont)(F_COUR + v);
    case FAM_SYMBOL: return F_SYMBOL;
    case FAM_DING: return F_DINGBATS;
    default: return (PdfFont)(F_HELV + v);
    }
}

// A MacRoman byte in a Latin font: its code in our WinAnsi-based encoding
// (pdf.cpp's Differences), or 0 with *sym set for a Symbol font glyph.
static uint8_t mac_to_font(uint8_t c, uint8_t* sym)
{
    *sym = 0;
    if (c < 0x20 || c == 0x7F) return ' ';
    if (c < 0x80) return c;
    uint8_t w = kMacToWin[c - 0x80];
    if (w) return w;
    switch (c) {
    case 0xDA: return 0x81;     // fraction
    case 0xDE: return 0x8D;     // fi
    case 0xDF: return 0x8F;     // fl
    case 0xF5: return 0x90;     // dotlessi
    case 0xF9: return 0x9D;     // breve
    case 0xFA: return 0x18;     // dotaccent
    case 0xFB: return 0x19;     // ring
    case 0xFD: return 0x1A;     // hungarumlaut
    case 0xFE: return 0x1B;     // ogonek
    case 0xFF: return 0x1C;     // caron
    case 0xAD: *sym = 0xB9; return 0;   // notequal
    case 0xB0: *sym = 0xA5; return 0;   // infinity
    case 0xB2: *sym = 0xA3; return 0;   // lessequal
    case 0xB3: *sym = 0xB3; return 0;   // greaterequal
    case 0xB6: *sym = 0xB6; return 0;   // partialdiff
    case 0xB7: *sym = 0xE5; return 0;   // summation
    case 0xB8: *sym = 0xD5; return 0;   // product
    case 0xB9: *sym = 0x70; return 0;   // pi
    case 0xBA: *sym = 0xF2; return 0;   // integral
    case 0xBD: *sym = 0x57; return 0;   // Omega
    case 0xC3: *sym = 0xD6; return 0;   // radical
    case 0xC5: *sym = 0xBB; return 0;   // approxequal
    case 0xC6: *sym = 0x44; return 0;   // Delta
    case 0xD7: *sym = 0xE0; return 0;   // lozenge
    case 0xF0: *sym = 0xF0; return 0;   // apple
    default: return '?';
    }
}

static void pdf_str_byte(Buf* b, uint8_t c)
{
    if (c == '(' || c == ')' || c == '\\') buf_putc(b, '\\');
    if (c == '\r') { buf_puts(b, "\\r"); return; }
    if (c == '\n') { buf_puts(b, "\\n"); return; }
    buf_putc(b, (char)c);
}

static void text_run(St* s, const uint8_t* t, int n, PdfFont base, int size, long x, long y, int render)
{
    op(s, "BT");
    pdf_use_font(s->pdf, base);
    sp(s);
    buf_int(s->c, size);
    op(s, " Tf");
    long tc = (s->txFace & 0x20 ? -64 : 0) + (s->txFace & 0x40 ? 64 : 0) + (long)s->chExtra * 64 / 4096;
    if (tc != s->tcCur) { f64(s, tc); op(s, "Tc"); s->tcCur = tc; }
    long tw = s->spExtra;
    if (tw != s->twCur) { buf_fix16(s->c, tw); op(s, " Tw"); s->twCur = tw; }
    if (render != s->trCur) { buf_int(s->c, render); op(s, " Tr"); s->trCur = render; }
    // horizontal and vertical text scale (TxRatio)
    long nh = 1, dh = 1, nv = 1, dv = 1;
    if (s->rnh > 0 && s->rdh > 0 && s->rnh <= 16 * s->rdh && 16 * s->rnh >= s->rdh) { nh = s->rnh; dh = s->rdh; }
    if (s->rnv > 0 && s->rdv > 0 && s->rnv <= 16 * s->rdv && 16 * s->rnv >= s->rdv) { nv = s->rnv; dv = s->rdv; }
    buf_ratio(s->c, nh, dh);
    buf_puts(s->c, " 0 0 ");
    buf_ratio(s->c, -nv, dv);
    sp(s);
    f64(s, x);
    f64(s, y);
    op(s, "Tm");
    bool latin = base < F_SYMBOL;
    bool in_sym = false, open = false;
    for (int i = 0; i < n; i++) {
        uint8_t code = t[i], sym = 0;
        if (latin) code = mac_to_font(t[i], &sym);
        else if (code < 0x20) code = ' ';
        bool want_sym = latin && sym;
        if (want_sym != in_sym) {
            if (open) op(s, ") Tj");
            open = false;
            pdf_use_font(s->pdf, want_sym ? F_SYMBOL : base);
            sp(s);
            buf_int(s->c, size);
            op(s, " Tf");
            in_sym = want_sym;
        }
        if (!open) { buf_putc(s->c, '('); open = true; }
        pdf_str_byte(s->c, want_sym ? sym : code);
    }
    if (open) op(s, ") Tj");
    op(s, "ET");
}

static void draw_text(St* s, const uint8_t* t, int n)
{
    if (!t || n <= 0) return;
    if ((s->txMode & 3) == 2) {     // srcXor text
        if (!s->xorNoted) add_note(s, "xor drawing left out");
        s->xorNoted = true;
        return;
    }
    int size = s->txSize > 0 ? s->txSize : s->txSize < 0 ? -s->txSize : 12;
    if (size > 2000) size = 2000;
    PdfFont base = pdf_font(font_family(s), s->txFace);
    Rgb col = (s->txMode & 3) == 3 ? s->bg : s->fg;
    long x = X(s, s->txx), y = Y(s, s->txy);
    bool outline = s->txFace & 0x08, shadow = s->txFace & 0x10;
    if (shadow) {
        set_fill(s, col);
        text_run(s, t, n, base, size, x + 64, y + 64, 0);
    }
    if (outline || shadow) {
        set_fill(s, s->bg);
        set_stroke(s, col);
        set_lw(s, size * 64 / 30 > 16 ? size * 64 / 30 : 16);
        text_run(s, t, n, base, size, x, y, 2);
    } else {
        set_fill(s, col);
        text_run(s, t, n, base, size, x, y, 0);
    }
    if (s->txFace & 0x04) {        // underline, from approximate widths
        long w = 0;
        for (int i = 0; i < n; i++) {
            uint8_t sym = 0, code = base < F_SYMBOL ? mac_to_font(t[i], &sym) : t[i];
            w += (long)pdf_char_width(sym ? F_SYMBOL : base, sym ? sym : code) * size * 64 / 1000;
        }
        if (s->rnh > 0 && s->rdh > 0 && s->rnh <= 16 * s->rdh) w = w * s->rnh / s->rdh;
        long th = size <= 18 ? 64 : (long)size * 64 / 18;
        set_fill(s, col);
        pre(s, x, y + 64, x + w, y + 64 + th);
        op(s, "f");
    }
}

// ---------------------------------------------------------------- bitmaps

struct Pix {
    bool pixmap;
    int rowBytes;           // flags removed
    Rect bounds;
    int packType, pixelSize, cmpCount;
    uint8_t pal[256 * 3];
    int npal;
};

static void rd_pixmap(Rd* r, Pix* x)
{
    x->pixmap = true;
    x->rowBytes = u16(r) & 0x3FFF;
    x->bounds = rd_rect(r);
    u16(r);                 // pmVersion
    x->packType = u16(r);
    skip(r, 12);            // packSize, hRes, vRes
    u16(r);                 // pixelType
    x->pixelSize = u16(r);
    x->cmpCount = u16(r);
    u16(r);                 // cmpSize
    skip(r, 12);            // planeBytes, pmTable, pmReserved
}

static bool rd_ctab(Rd* r, Pix* x)
{
    skip(r, 4);             // ctSeed
    unsigned flags = u16(r);
    unsigned n = u16(r) + 1u;
    if (r->bad || n > 256) return false;
    int max = x->pixelSize >= 1 && x->pixelSize <= 8 ? (1 << x->pixelSize) : 256;
    // default: white to black
    for (int i = 0; i < max; i++) {
        uint8_t v = (uint8_t)(max > 1 ? 255 - i * 255 / (max - 1) : 0);
        x->pal[i * 3] = x->pal[i * 3 + 1] = x->pal[i * 3 + 2] = v;
    }
    x->npal = max;
    for (unsigned i = 0; i < n; i++) {
        unsigned v = u16(r);
        unsigned cr = u16(r), cg = u16(r), cb = u16(r);
        unsigned idx = (flags & 0x8000) ? i : v;
        if ((int)idx < max) {
            x->pal[idx * 3] = (uint8_t)(cr >> 8);
            x->pal[idx * 3 + 1] = (uint8_t)(cg >> 8);
            x->pal[idx * 3 + 2] = (uint8_t)(cb >> 8);
        }
    }
    return !r->bad;
}

// Row layout of a bitmap's pixel data
struct Layout {
    size_t raw;             // unpacked bytes per row
    bool packed;
    int unit;               // PackBits unit (2 for 16-bit pixels)
    int kind;               // 0 indexed, 1 16-bit, 2 32 planar, 3 32 RGB, 4 32 xRGB
};

static bool layout(const Pix* x, Layout* L)
{
    int w = x->bounds.r - x->bounds.l, h = x->bounds.b - x->bounds.t;
    if (w <= 0 || h < 0 || w > MAX_DIM || h > MAX_DIM) return false;
    int ps = x->pixelSize;
    if (ps != 1 && ps != 2 && ps != 4 && ps != 8 && ps != 16 && ps != 32) return false;
    if (x->rowBytes <= 0 || (size_t)x->rowBytes * 8 < (size_t)w * ps) {
        // a packed 32-bit row without the pad byte may be narrower
        if (!(ps == 32 && x->rowBytes >= 8 && (size_t)x->rowBytes * 8 >= (size_t)w * 24)) return false;
    }
    L->unit = 1;
    L->raw = (size_t)x->rowBytes;
    L->packed = x->rowBytes >= 8 && x->packType != 1;
    L->kind = ps <= 8 ? 0 : ps == 16 ? 1 : 4;
    if (ps == 16) L->unit = 2;
    if (ps == 32 && L->packed) {
        if (x->packType == 2) {
            L->packed = false;
            L->kind = 3;
            L->raw = (size_t)w * 3;
        } else {
            if (x->cmpCount != 3 && x->cmpCount != 4) return false;
            L->kind = 2;
            L->raw = (size_t)w * x->cmpCount;
        }
    }
    if (L->kind == 4 && (size_t)x->rowBytes < (size_t)w * 4) return false;
    return true;
}

static size_t unpackbits(const uint8_t* in, size_t n, uint8_t* out, size_t outlen, int unit)
{
    size_t i = 0, o = 0;
    while (i < n && o < outlen) {
        unsigned c = in[i++];
        if (c < 128) {
            size_t k = (c + 1) * (size_t)unit;
            if (k > n - i) k = n - i;
            size_t m = k < outlen - o ? k : outlen - o;
            memcpy(out + o, in + i, m);
            i += k;
            o += m;
        } else if (c > 128) {
            size_t rep = 257 - c;
            if ((size_t)unit > n - i) break;
            for (size_t j = 0; j < rep && o < outlen; j++)
                for (int u = 0; u < unit && o < outlen; u++) out[o++] = in[i + u];
            i += unit;
        }
    }
    return o;
}

static bool read_row(Rd* r, const Pix* x, const Layout* L, uint8_t* raw)
{
    if (!L->packed) {
        const uint8_t* q = bytes(r, L->raw);
        if (!q) return false;
        memcpy(raw, q, L->raw);
        return true;
    }
    size_t n = x->rowBytes > 250 ? u16(r) : u8(r);
    const uint8_t* q = bytes(r, n);
    if (!q) return false;
    size_t got = unpackbits(q, n, raw, L->raw, L->unit);
    if (got < L->raw) memset(raw + got, 0, L->raw - got);
    return true;
}

static inline unsigned getbits(const uint8_t* row, size_t bit, int bpp)
{
    return (row[bit >> 3] >> (8 - bpp - (bit & 7))) & ((1u << bpp) - 1);
}

static void pixel_rgb(const Pix* x, const Layout* L, const uint8_t* raw, int px, uint8_t* o)
{
    int w = x->bounds.r - x->bounds.l;
    switch (L->kind) {
    case 0: {
        unsigned v = getbits(raw, (size_t)px * x->pixelSize, x->pixelSize);
        if (x->pixmap) memcpy(o, x->pal + v * 3, 3);
        else o[0] = o[1] = o[2] = v ? 0 : 255;
        break;
    }
    case 1: {
        unsigned v = (unsigned)raw[px * 2] << 8 | raw[px * 2 + 1];
        unsigned cr = v >> 10 & 31, cg = v >> 5 & 31, cb = v & 31;
        o[0] = (uint8_t)(cr << 3 | cr >> 2);
        o[1] = (uint8_t)(cg << 3 | cg >> 2);
        o[2] = (uint8_t)(cb << 3 | cb >> 2);
        break;
    }
    case 2: {
        int a = x->cmpCount == 4 ? w : 0;
        o[0] = raw[a + px];
        o[1] = raw[a + w + px];
        o[2] = raw[a + 2 * w + px];
        break;
    }
    case 3: memcpy(o, raw + px * 3, 3); break;
    default: memcpy(o, raw + px * 4 + 1, 3); break;
    }
}

static uint16_t c16(uint8_t v) { return (uint16_t)(v * 257); }

// BitsRect, BitsRgn, PackBitsRect, PackBitsRgn, DirectBitsRect, DirectBitsRgn
static bool do_bits(St* s, unsigned opc)
{
    Rd* r = &s->rd;
    bool direct = opc == 0x9A || opc == 0x9B;
    bool rgn = opc == 0x91 || opc == 0x99 || opc == 0x9B;
    Pix* x = (Pix*)calloc(1, sizeof(Pix));
    if (!x) return false;
    if (direct) {
        skip(r, 4);         // baseAddr
        rd_pixmap(r, x);
    } else {
        if (!have(r, 2)) { free(x); return false; }
        bool ispm = s->ver == 2 && (r->p[r->pos] & 0x80);
        if (ispm) {
            rd_pixmap(r, x);
            if (!rd_ctab(r, x)) { free(x); return false; }
        } else {
            x->rowBytes = u16(r) & 0x7FFF;
            x->bounds = rd_rect(r);
            x->pixelSize = 1;
        }
    }
    Rect src = rd_rect(r), dst = rd_rect(r);
    int mode = s16(r);
    const uint8_t* mrg = 0;
    size_t mlen = 0;
    if (rgn) mrg = rd_sized(r, &mlen, 10);
    Layout L;
    if (r->bad || !layout(x, &L)) {
        add_note(s, "bad bitmap header at offset", (long)r->pos);
        free(x);
        return false;
    }
    int w = x->bounds.r - x->bounds.l, h = x->bounds.b - x->bounds.t;
    int sx0 = src.l - x->bounds.l, sx1 = src.r - x->bounds.l;
    int sy0 = src.t - x->bounds.t, sy1 = src.b - x->bounds.t;
    if (sx0 < 0) sx0 = 0;
    if (sy0 < 0) sy0 = 0;
    if (sx1 > w) sx1 = w;
    if (sy1 > h) sy1 = h;
    int ow = sx1 - sx0, oh = sy1 - sy0;

    PdfImage im;
    memset(&im, 0, sizeof im);
    im.w = ow;
    im.h = oh;
    bool mask = false;
    Rgb maskcol = s->fg;
    int m = mode & 0x3F;
    if (x->pixelSize == 1 && L.kind == 0 && (m == 1 || m == 2 || m == 3 || m == 5 || m == 36)) {
        mask = true;
        im.cs = CS_MASK;
        im.bpc = 1;
        im.invert = m != 5;     // notSrcOr paints the 0 bits
        if (m == 3) maskcol = s->bg;
    } else if (L.kind == 0) {
        im.cs = CS_INDEXED;
        im.bpc = x->pixelSize;
        if (!x->pixmap) {
            Rgb a = m == 4 ? s->fg : s->bg, b = m == 4 ? s->bg : s->fg;
            uint8_t* p = x->pal;
            p[0] = (uint8_t)(a.r >> 8); p[1] = (uint8_t)(a.g >> 8); p[2] = (uint8_t)(a.b >> 8);
            p[3] = (uint8_t)(b.r >> 8); p[4] = (uint8_t)(b.g >> 8); p[5] = (uint8_t)(b.b >> 8);
            x->npal = 2;
        }
        im.palette = x->pal;
        im.ncolors = x->npal;
    } else {
        im.cs = CS_RGB;
        im.bpc = 8;
    }
    bool draw = ow > 0 && oh > 0 && !empty(dst);
    uint32_t obj = draw ? pdf_image_begin(s->pdf, &im) : 0;
    uint8_t* raw = (uint8_t*)malloc(L.raw + 8);
    size_t outlen = pdf_image_row_bytes(&im);
    uint8_t* out = (uint8_t*)malloc(outlen + 8);
    bool ok = raw && out;
    for (int y = 0; ok && y < h; y++) {
        if (!read_row(r, x, &L, raw)) { ok = false; break; }
        if (!obj || y < sy0 || y >= sy1) continue;
        if (L.kind == 0) {
            int bpp = x->pixelSize;
            if (sx0 == 0) memcpy(out, raw, outlen);
            else {
                memset(out, 0, outlen);
                for (int i = 0; i < ow; i++) {
                    unsigned v = getbits(raw, (size_t)(sx0 + i) * bpp, bpp);
                    size_t bit = (size_t)i * bpp;
                    out[bit >> 3] |= (uint8_t)(v << (8 - bpp - (bit & 7)));
                }
            }
        } else {
            for (int i = 0; i < ow; i++) pixel_rgb(x, &L, raw, sx0 + i, out + i * 3);
        }
        pdf_image_row(s->pdf, out);
    }
    free(raw);
    free(out);
    if (obj) {
        pdf_image_end(s->pdf);
        op(s, "q");
        if (mrg && region_path(s, mrg, mlen)) op(s, "W n");
        if (mask) {
            // inside q/Q: do not touch the colour cache
            comp(s, maskcol.r); comp(s, maskcol.g); comp(s, maskcol.b);
            op(s, "rg");
        }
        long l = X(s, dst.l), t = Y(s, dst.t), dw = (long)(dst.r - dst.l) * 64, dh = (long)(dst.b - dst.t) * 64;
        f64(s, dw);
        buf_puts(s->c, "0 0 ");
        f64(s, -dh);
        f64(s, l);
        f64(s, t + dh);
        op(s, "cm");
        buf_puts(s->c, "/Im");
        buf_int(s->c, obj);
        op(s, " Do Q");
    } else if (draw) {
        add_note(s, "image left out");
    }
    free(x);
    if (!ok) add_note(s, "bitmap data damaged at offset", (long)r->pos);
    return ok && !r->bad;
}

// BkPixPat, PnPixPat, FillPixPat: the colour pattern's average colour
static bool rd_pixpat(St* s, Pat* out)
{
    Rd* r = &s->rd;
    unsigned type = u16(r);
    Pat p;
    memset(&p, 0, sizeof p);
    const uint8_t* b = bytes(r, 8);
    if (!b) return false;
    memcpy(p.bits, b, 8);
    if (type == 2) {            // dithered RGB
        p.color = true;
        p.rgb.r = (uint16_t)u16(r);
        p.rgb.g = (uint16_t)u16(r);
        p.rgb.b = (uint16_t)u16(r);
    } else if (type == 1) {     // full colour pattern
        Pix* x = (Pix*)calloc(1, sizeof(Pix));
        if (!x) return false;
        rd_pixmap(r, x);
        Layout L;
        if (r->bad || !rd_ctab(r, x) || !layout(x, &L)) { free(x); r->bad = true; return false; }
        int w = x->bounds.r - x->bounds.l, h = x->bounds.b - x->bounds.t;
        uint8_t* raw = (uint8_t*)malloc(L.raw + 8);
        unsigned long sr = 0, sg = 0, sb = 0, cnt = 0;
        bool ok = raw != 0;
        for (int y = 0; ok && y < h; y++) {
            if (!read_row(r, x, &L, raw)) { ok = false; break; }
            if (y >= 64) continue;
            for (int i = 0; i < w && i < 64; i++) {
                uint8_t c[3];
                pixel_rgb(x, &L, raw, i, c);
                sr += c[0]; sg += c[1]; sb += c[2];
                cnt++;
            }
        }
        free(raw);
        free(x);
        if (!ok) return false;
        if (cnt) {
            p.color = true;
            p.rgb = rgb(c16((uint8_t)(sr / cnt)), c16((uint8_t)(sg / cnt)), c16((uint8_t)(sb / cnt)));
        }
    }
    if (r->bad) return false;
    *out = p;
    return true;
}

// ---------------------------------------------------------------- opcodes

// Bytes of data for opcodes with fixed or self-described sizes.
// -1: handled specially, -2: word length follows, -4: long length follows.
static int fixed_size(St* s, unsigned o)
{
    static const int8_t t[0x30] = {
        0, -1, 8, 2, 1, 2, 4, 4, 2, 8, 8, 4, 4, 2, 4, 4,       // 00-0F
        8, 0, -1, -1, -1, 2, 2, 0, 0, 0, 6, 6, 0, 6, 0, 6,     // 10-1F (11: version)
        8, 4, 6, 2, -2, -2, -2, -2, -1, -1, -1, -1, -2, -2, -2, -2,  // 20-2F
    };
    if (o < 0x30) return o == 0x11 ? (s->ver == 1 ? 1 : 2) : t[o];
    if (o < 0x70) {
        static const int8_t g[8] = { 8, 0, 8, 0, 8, 0, 12, 4 };  // per 8 opcodes from 0x30
        return g[(o - 0x30) >> 3];
    }
    if (o < 0x78) return -1;            // polygons
    if (o < 0x80) return 0;
    if (o < 0x88) return -1;            // regions
    if (o < 0x90) return 0;
    if (o == 0x90 || o == 0x91 || (o >= 0x98 && o <= 0x9B)) return -1;
    if (o < 0xA0) return -2;
    if (o == 0xA0) return 2;
    if (o == 0xA1) return -1;
    if (o < 0xB0) return -2;
    if (o < 0xD0) return 0;
    if (o < 0xFF) return -4;
    if (o == 0xFF) return 0;
    if (o < 0x8000) return (int)((o >> 8) * 2);
    if (o < 0x8100) return 0;
    return -4;
}

static Pat rd_pat(Rd* r)
{
    Pat p;
    memset(&p, 0, sizeof p);
    const uint8_t* b = bytes(r, 8);
    if (b) memcpy(p.bits, b, 8);
    return p;
}

static void text_op(St* s, unsigned o)
{
    Rd* r = &s->rd;
    if (o == 0x28) {
        s->txy = s16(r);
        s->txx = s16(r);
    } else if (o == 0x29) {
        s->txx += (int)u8(r);
    } else if (o == 0x2A) {
        s->txy += (int)u8(r);
    } else {
        s->txx += (int)u8(r);
        s->txy += (int)u8(r);
    }
    unsigned n = u8(r);
    const uint8_t* t = bytes(r, n);
    if (t) draw_text(s, t, (int)n);
}

static void font_name(St* s)
{
    Rd* r = &s->rd;
    unsigned len = u16(r);
    const uint8_t* d = bytes(r, len);
    if (!d || len < 3) return;
    int id = (int16_t)(d[0] << 8 | d[1]);
    unsigned nl = d[2];
    if (nl > len - 3) nl = len - 3;
    int fam = fam_from_name(d + 3, nl);
    for (int i = 0; i < s->nfonts; i++)
        if (s->fonts[i].id == id) { s->fonts[i].fam = fam; return; }
    if (s->nfonts < 64) {
        s->fonts[s->nfonts].id = id;
        s->fonts[s->nfonts].fam = fam;
        s->nfonts++;
    }
}

// One opcode; false ends the page
static bool do_op(St* s, unsigned o)
{
    Rd* r = &s->rd;
    switch (o) {
    case 0x01: {
        size_t len;
        const uint8_t* g = rd_sized(r, &len, 10);
        if (g) set_clip(s, g, len);
        return !r->bad;
    }
    case 0x02: s->bkPat = rd_pat(r); return true;
    case 0x03: s->txFont = s16(r); return true;
    case 0x04: s->txFace = (int)u8(r); return true;
    case 0x05: s->txMode = s16(r); return true;
    case 0x06: s->spExtra = (long)(int32_t)u32(r); return true;
    case 0x07: s->pnh = s16(r); s->pnw = s16(r); return true;
    case 0x08: s->pnMode = s16(r); return true;
    case 0x09: s->pnPat = rd_pat(r); return true;
    case 0x0A: s->fillPat = rd_pat(r); return true;
    case 0x0B: s->ovh = s16(r); s->ovw = s16(r); return true;
    case 0x0C: {
        int dh = s16(r), dv = s16(r);
        s->ox += dh;
        s->oy += dv;
        return true;
    }
    case 0x0D: s->txSize = s16(r); return true;
    case 0x0E: s->fg = old_color(u32(r)); return true;
    case 0x0F: s->bg = old_color(u32(r)); return true;
    case 0x10:
        s->rnv = s16(r); s->rnh = s16(r);
        s->rdv = s16(r); s->rdh = s16(r);
        return true;
    case 0x12: case 0x13: case 0x14: {
        Pat p;
        if (!rd_pixpat(s, &p)) {
            add_note(s, "bad pixel pattern at offset", (long)r->pos);
            return false;
        }
        if (o == 0x12) s->bkPat = p;
        else if (o == 0x13) s->pnPat = p;
        else s->fillPat = p;
        return true;
    }
    case 0x16: s->chExtra = s16(r); return true;
    case 0x1A: s->fg.r = (uint16_t)u16(r); s->fg.g = (uint16_t)u16(r); s->fg.b = (uint16_t)u16(r); return true;
    case 0x1B: s->bg.r = (uint16_t)u16(r); s->bg.g = (uint16_t)u16(r); s->bg.b = (uint16_t)u16(r); return true;
    case 0x20: {
        int y1 = s16(r), x1 = s16(r), y2 = s16(r), x2 = s16(r);
        do_line(s, x1, y1, x2, y2);
        s->pnx = x2;
        s->pny = y2;
        return true;
    }
    case 0x21: {
        int y2 = s16(r), x2 = s16(r);
        do_line(s, s->pnx, s->pny, x2, y2);
        s->pnx = x2;
        s->pny = y2;
        return true;
    }
    case 0x22: {
        int y1 = s16(r), x1 = s16(r);
        int dh = (int8_t)u8(r), dv = (int8_t)u8(r);
        do_line(s, x1, y1, x1 + dh, y1 + dv);
        s->pnx = x1 + dh;
        s->pny = y1 + dv;
        return true;
    }
    case 0x23: {
        int dh = (int8_t)u8(r), dv = (int8_t)u8(r);
        do_line(s, s->pnx, s->pny, s->pnx + dh, s->pny + dv);
        s->pnx += dh;
        s->pny += dv;
        return true;
    }
    case 0x28: case 0x29: case 0x2A: case 0x2B: text_op(s, o); return !r->bad;
    case 0x2C: font_name(s); return !r->bad;
    case 0xA1: {
        unsigned kind = u16(r), len = u16(r);
        skip(r, len);
        if (kind >= 190 && kind <= 196 && !s->psNoted) {
            add_note(s, "PostScript picture comments dropped");
            s->psNoted = true;
        }
        return !r->bad;
    }
    case 0x90: case 0x91: case 0x98: case 0x99: case 0x9A: case 0x9B:
        return do_bits(s, o);
    }
    if (o >= 0x30 && o < 0x70) {
        int verb = o & 7;
        int group = (o - 0x30) >> 3;   // rect, same, rrect, same, oval, same, arc, same
        bool samec = group & 1;
        Rect rc = s->last;
        if (!samec || group == 6) {
            if (group != 7) rc = rd_rect(r);
        }
        if (group == 7) rc = s->last;
        int start = 0, sweep = 0;
        if (group >= 6) {
            start = s16(r);
            sweep = s16(r);
        }
        if (r->bad) return false;
        if (!samec) s->last = rc;
        if (verb > 4) return true;
        switch (group >> 1) {
        case 0: do_shape(s, verb, SH_RECT, rc); break;
        case 1: do_shape(s, verb, SH_RRECT, rc); break;
        case 2: do_shape(s, verb, SH_OVAL, rc); break;
        default: do_arc(s, verb, rc, start, sweep); break;
        }
        return true;
    }
    if (o >= 0x70 && o < 0x80) {
        const uint8_t* p = s->lastPoly;
        size_t len = s->lastPolyLen;
        if (o < 0x78) {
            p = rd_sized(r, &len, 10);
            if (!p) return false;
            s->lastPoly = p;
            s->lastPolyLen = len;
        }
        if ((o & 7) <= 4) do_poly(s, o & 7, p, len);
        return true;
    }
    if (o >= 0x80 && o < 0x90) {
        const uint8_t* p = s->lastRgn;
        size_t len = s->lastRgnLen;
        if (o < 0x88) {
            p = rd_sized(r, &len, 10);
            if (!p) return false;
            s->lastRgn = p;
            s->lastRgnLen = len;
        }
        if ((o & 7) <= 4 && p) do_region(s, o & 7, p, len);
        return true;
    }
    // everything else is skipped by its size
    int fs = fixed_size(s, o);
    if (fs >= 0) skip(r, (size_t)fs);
    else if (fs == -2) skip(r, u16(r));
    else if (fs == -4) skip(r, u32(r));
    else {
        add_note(s, "unhandled opcode", (long)o);
        return false;
    }
    return !r->bad;
}

} // namespace

bool pict_probe(const uint8_t* p, size_t n, PictInfo* info)
{
    memset(info, 0, sizeof *info);
    for (size_t start = 0; start <= 512; start += 512) {
        if (n < start + 12) break;
        const uint8_t* b = p + start;
        int v = 0;
        if (b[10] == 0x11 && b[11] == 0x01) v = 1;
        else if (n >= start + 14 && b[10] == 0 && b[11] == 0x11 && b[12] == 0x02 && b[13] == 0xFF) v = 2;
        if (!v) continue;
        info->version = v;
        info->start = start;
        info->top = (int16_t)(b[2] << 8 | b[3]);
        info->left = (int16_t)(b[4] << 8 | b[5]);
        info->bottom = (int16_t)(b[6] << 8 | b[7]);
        info->right = (int16_t)(b[8] << 8 | b[9]);
        return true;
    }
    return false;
}

bool pict_render(PdfWriter* pdf, const uint8_t* p, size_t n, int page_w, int page_h,
                 char* note, size_t notesz)
{
    if (note && notesz) note[0] = 0;
    PictInfo pi;
    bool ok = pict_probe(p, n, &pi);
    Rect frame = { 0, 0, 792, 612 };
    if (ok) {
        frame.t = pi.top; frame.l = pi.left; frame.b = pi.bottom; frame.r = pi.right;
        if (empty(frame)) { frame.t = 0; frame.l = 0; frame.b = 792; frame.r = 612; }
    }
    long fw = frame.r - frame.l, fh = frame.b - frame.t;
    long PW = page_w > 0 ? page_w : fw, PH = page_h > 0 ? page_h : fh;
    if (PW > 14400) PW = 14400;
    if (PH > 14400) PH = 14400;
    if (PW < 1) PW = 1;
    if (PH < 1) PH = 1;
    pdf_page_begin(pdf, (int)PW, (int)PH);

    St* s = (St*)calloc(1, sizeof(St));
    if (!s) {
        pdf_page_end(pdf);
        return false;
    }
    s->note = note;
    s->notesz = notesz;
    if (!ok) {
        add_note(s, "not a PICT");
        free(s);
        pdf_page_end(pdf);
        return false;
    }
    s->pdf = pdf;
    s->c = pdf_content(pdf);
    s->ver = pi.version;
    s->rd.p = p + pi.start;
    s->rd.n = n - pi.start;
    s->rd.pos = pi.version == 1 ? 12 : 14;
    s->pnw = s->pnh = 1;
    s->pnMode = 8;
    memset(s->pnPat.bits, 0xFF, 8);
    memset(s->fillPat.bits, 0xFF, 8);
    s->fg = rgb(0, 0, 0);
    s->bg = rgb(0xFFFF, 0xFFFF, 0xFFFF);
    s->txMode = 1;
    invalidate(s);

    // Source rectangle: the extended version 2 header's, at its own
    // resolution, else the frame.
    Rect S = frame;
    if (s->ver == 2) {
        Rd h = s->rd;
        if (u16(&h) == 0x0C00 && s16(&h) == -2) {
            skip(&h, 2 + 8);
            Rect hr = rd_rect(&h);
            if (!h.bad && !empty(hr)) S = hr;
        }
    }
    long sw = S.r - S.l, sh = S.b - S.t;
    long long fit = 65536;
    if (fw > PW || fh > PH) {
        long long fx = (long long)PW * 65536 / fw, fy = (long long)PH * 65536 / fh;
        fit = fx < fy ? fx : fy;
    }
    long long sx = (long long)fw * 65536 / sw * fit / 65536;
    long long sy = (long long)fh * 65536 / sh * fit / 65536;
    if (sx < 1) sx = 1;
    if (sy < 1) sy = 1;
    buf_fix16(s->c, sx);
    buf_puts(s->c, " 0 0 ");
    buf_fix16(s->c, -sy);
    sp(s);
    buf_fix16(s->c, -sx * S.l);
    sp(s);
    buf_fix16(s->c, (long long)PH * 65536 + sy * S.t);
    op(s, " cm");

    Rd* r = &s->rd;
    unsigned long nops = 0;
    for (;;) {
        if (s->ver == 2 && (r->pos & 1)) r->pos++;
        if (r->pos >= r->n) {
            add_note(s, "picture ends without EndPic");
            break;
        }
        unsigned o = s->ver == 2 ? u16(r) : u8(r);
        if (r->bad) break;
        if (o == 0xFF) break;
        if (++nops > MAX_OPS) {
            add_note(s, "too many opcodes");
            break;
        }
        if (!do_op(s, o) || r->bad) {
            if (r->bad) add_note(s, "picture damaged near offset", (long)r->pos);
            break;
        }
        if (s->c->n > CONTENT_SOFT_LIMIT) {
            add_note(s, "page too complex, rest left out");
            break;
        }
    }
    if (s->clipq) op(s, "Q");
    free(s);
    pdf_page_end(pdf);
    return true;
}
