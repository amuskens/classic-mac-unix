/*
 * vt.c - VT100/ANSI terminal emulator core (see vt.h).
 *
 * Covers what a BusyBox system sends: cursor movement (CUP CUU CUD CUF CUB
 * CNL CPL CHA HPA VPA), erase (ED EL ECH), insert/delete (ICH DCH IL DL),
 * scrolling (IND RI NEL SU SD, DECSTBM regions), SGR (bold, underline,
 * blink, reverse, 8/16 colours), tabs (HT HTS TBC CBT), DECSC/DECRC, modes
 * (IRM LNM, DECCKM DECOM DECAWM DECTCEM, alternate screen 47/1047/1049),
 * device reports (DA, DSR 5/6), DEC special graphics (line drawing) and
 * UTF-8. Unknown sequences are parsed and ignored.
 */
#include "vt.h"
#include <stdlib.h>
#include <string.h>

enum { S_GROUND, S_ESC, S_ESC_INTER, S_CSI, S_OSC, S_OSC_ESC, S_STR, S_STR_ESC, S_CHARSET };

static const unsigned short macroman[128] = {
    0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1, 0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
    0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3, 0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
    0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF, 0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
    0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211, 0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
    0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB, 0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
    0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA, 0x00FF, 0x0178, 0x2044, 0x20AC, 0x2039, 0x203A, 0xFB01, 0xFB02,
    0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1, 0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
    0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC, 0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7
};

unsigned long vt_macroman_to_unicode(unsigned char c)
{
    return c < 0x80 ? c : macroman[c - 0x80];
}

int vt_utf8_encode(unsigned long u, char *o)
{
    if (u < 0x80) { o[0] = (char)u; return 1; }
    if (u < 0x800) { o[0] = (char)(0xC0 | (u >> 6)); o[1] = (char)(0x80 | (u & 0x3F)); return 2; }
    o[0] = (char)(0xE0 | (u >> 12)); o[1] = (char)(0x80 | ((u >> 6) & 0x3F)); o[2] = (char)(0x80 | (u & 0x3F));
    return 3;
}

static unsigned char unicode_to_mac(unsigned long u)
{
    int i;
    if (u < 0x80) return (unsigned char)u;
    for (i = 0; i < 128; i++)
        if (macroman[i] == u) return (unsigned char)(0x80 + i);
    if (u >= 0x2500 && u <= 0x257F) {           /* box drawing */
        if (u <= 0x2501 || (u >= 0x2504 && u <= 0x2505) || (u >= 0x2508 && u <= 0x2509) || u == 0x2550 || u == 0x254C || u == 0x254D) return '-';
        if (u <= 0x2503 || (u >= 0x2506 && u <= 0x2507) || (u >= 0x250A && u <= 0x250B) || u == 0x2551 || u == 0x254E || u == 0x254F) return '|';
        return '+';
    }
    switch (u) {
    case 0x2192: return '>';
    case 0x2190: return '<';
    case 0x2588: case 0x2593: case 0x2592: case 0x2591: return '#';
    case 0x00D7: return 'x';
    }
    return '?';
}

/* DEC special graphics ('0' charset) for 0x5f..0x7e */
static unsigned char dec_graphics(unsigned char c)
{
    switch (c) {
    case 'j': case 'k': case 'l': case 'm': case 'n': case 't': case 'u': case 'v': case 'w': return '+';
    case 'q': case 'o': case 'p': case 'r': case 's': return '-';
    case 'x': return '|';
    case 'a': return '#';
    case '`': return 0xD7;   /* lozenge */
    case 'f': return 0xA1;   /* degree */
    case 'g': return 0xB1;   /* plus/minus */
    case 'y': return 0xB2;   /* <= */
    case 'z': return 0xB3;   /* >= */
    case '{': return 0xB9;   /* pi */
    case '|': return 0xAD;   /* != */
    case '}': return 0xA3;   /* pound */
    case '~': return 0xA5;   /* bullet */
    case '_': return ' ';
    }
    return c;
}

/* ------------------------------------------------------------------ damage */

void vt_mark_all(VT *vt)
{
    vt->full_redraw = 1;
    vt->scroll_n = 0;
    memset(vt->dirty, 1, vt->rows);
}

void vt_clear_damage(VT *vt)
{
    memset(vt->dirty, 0, vt->rows);
    vt->full_redraw = 0;
    vt->scroll_n = 0;
}

static void mark(VT *vt, int y)
{
    if (y >= 0 && y < vt->rows) vt->dirty[y] = 1;
}

static void mark_range(VT *vt, int y0, int y1)
{
    for (; y0 <= y1; y0++) mark(vt, y0);
}

/* Record a scroll of rows top..bot by n (>0 up, <0 down); the dirty flags
   move with the text so rows that were not changed stay valid. */
static void note_scroll(VT *vt, int top, int bot, int n)
{
    int h = bot - top + 1, y;
    if (vt->full_redraw || n >= h || -n >= h) {
        mark_range(vt, top, bot);
        return;
    }
    if (vt->scroll_n == 0) {
        vt->scroll_top = top;
        vt->scroll_bot = bot;
        vt->scroll_n = n;
    } else if (vt->scroll_top == top && vt->scroll_bot == bot && (vt->scroll_n > 0) == (n > 0)) {
        vt->scroll_n += n;
    } else {
        vt_mark_all(vt);
        return;
    }
    if (vt->scroll_n >= h || -vt->scroll_n >= h) {
        /* everything in the region scrolled away: just draw it */
        vt->scroll_n = 0;
        mark_range(vt, top, bot);
        return;
    }
    if (n > 0) {
        for (y = top; y <= bot - n; y++) vt->dirty[y] = vt->dirty[y + n];
        mark_range(vt, bot - n + 1, bot);
    } else {
        for (y = bot; y >= top - n; y--) vt->dirty[y] = vt->dirty[y + n];
        mark_range(vt, top, top - n - 1);
    }
}

/* ------------------------------------------------------------------ cells */

static void blank(VT *vt, VTCell *c, long n)
{
    while (n-- > 0) {
        c->ch = ' ';
        c->attr = 0;
        c->fg = VT_DEFAULT_COLOR;
        c->bg = vt->bg;
        c++;
    }
}

static void clear_cells(VT *vt, int x0, int y0, int x1, int y1)  /* inclusive, row-major range */
{
    long a = (long)y0 * vt->cols + x0, b = (long)y1 * vt->cols + x1;
    if (b < a) return;
    blank(vt, &vt->cells[a], b - a + 1);
    mark_range(vt, y0, y1);
}

static void scroll_up(VT *vt, int top, int bot, int n)
{
    int h = bot - top + 1;
    if (n <= 0) return;
    if (n > h) n = h;
    if (vt->history && !vt->alt_active && !top && bot == vt->rows - 1) {
        int i;
        for (i = 0; i < n; i++) vt->history(vt->ctx, &VT_CELL(vt, 0, i), vt->cols);
    }
    if (n < h)
        memmove(&VT_CELL(vt, 0, top), &VT_CELL(vt, 0, top + n), (long)(h - n) * vt->cols * sizeof(VTCell));
    blank(vt, &VT_CELL(vt, 0, bot - n + 1), (long)n * vt->cols);
    note_scroll(vt, top, bot, n);
}

static void scroll_down(VT *vt, int top, int bot, int n)
{
    int h = bot - top + 1;
    if (n <= 0) return;
    if (n > h) n = h;
    if (n < h)
        memmove(&VT_CELL(vt, 0, top + n), &VT_CELL(vt, 0, top), (long)(h - n) * vt->cols * sizeof(VTCell));
    blank(vt, &VT_CELL(vt, 0, top), (long)n * vt->cols);
    note_scroll(vt, top, bot, -n);
}

/* ------------------------------------------------------------------ cursor */

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void move_to(VT *vt, int x, int y)
{
    int lo = 0, hi = vt->rows - 1;
    if (vt->origin) { lo = vt->top; hi = vt->bot; }
    vt->cx = clampi(x, 0, vt->cols - 1);
    vt->cy = clampi(y, lo, hi);
    vt->wrapnext = 0;
}

/* vertical moves stop at the scrolling region if the cursor is inside it */
static void move_rel_y(VT *vt, int dy)
{
    int lo = 0, hi = vt->rows - 1, y = vt->cy + dy;
    if (vt->cy >= vt->top && vt->cy <= vt->bot) { lo = vt->top; hi = vt->bot; }
    vt->cy = clampi(y, lo, hi);
    vt->wrapnext = 0;
}

static void index_down(VT *vt)  /* IND / LF */
{
    if (vt->cy == vt->bot) scroll_up(vt, vt->top, vt->bot, 1);
    else if (vt->cy < vt->rows - 1) vt->cy++;
}

static void reverse_index(VT *vt)
{
    if (vt->cy == vt->top) scroll_down(vt, vt->top, vt->bot, 1);
    else if (vt->cy > 0) vt->cy--;
}

static void save_cursor(VT *vt, VTSaved *s)
{
    s->cx = vt->cx; s->cy = vt->cy;
    s->attr = vt->attr; s->fg = vt->fg; s->bg = vt->bg;
    s->origin = vt->origin; s->autowrap = vt->autowrap;
    s->charset[0] = vt->charset[0]; s->charset[1] = vt->charset[1];
    s->gl = vt->gl;
    s->wrapnext = vt->wrapnext;
}

static void restore_cursor(VT *vt, VTSaved *s)
{
    vt->attr = s->attr; vt->fg = s->fg; vt->bg = s->bg;
    vt->origin = s->origin; vt->autowrap = s->autowrap;
    vt->charset[0] = s->charset[0]; vt->charset[1] = s->charset[1];
    vt->gl = s->gl;
    vt->cx = clampi(s->cx, 0, vt->cols - 1);
    vt->cy = clampi(s->cy, 0, vt->rows - 1);
    vt->wrapnext = s->wrapnext && vt->cx == vt->cols - 1;
}

static void default_tabs(VT *vt)
{
    int i;
    for (i = 0; i < VT_MAX_COLS; i++) vt->tabs[i] = (i % 8) == 0 && i;
}

/* ------------------------------------------------------------------ setup */

static void reset_state(VT *vt)
{
    vt->cx = vt->cy = 0;
    vt->wrapnext = 0;
    vt->attr = 0;
    vt->fg = vt->bg = VT_DEFAULT_COLOR;
    vt->top = 0;
    vt->bot = vt->rows - 1;
    vt->autowrap = 1;
    vt->origin = vt->insert = vt->lnm = 0;
    vt->appcursor = vt->appkeypad = 0;
    vt->cursor_visible = 1;
    vt->reverse_video = 0;
    vt->charset[0] = vt->charset[1] = 'B';
    vt->gl = 0;
    vt->state = S_GROUND;
    vt->ulen = 0;
    vt->last_ch = ' ';
    default_tabs(vt);
    save_cursor(vt, &vt->saved);
    save_cursor(vt, &vt->alt_saved);
}

int vt_init(VT *vt, int cols, int rows)
{
    {
        VTReplyProc r = vt->reply;
        VTBellProc b = vt->bell;
        void *ctx = vt->ctx;
        memset(vt, 0, sizeof *vt);
        vt->reply = r; vt->bell = b; vt->ctx = ctx;
    }
    if (cols < 2) cols = 2;
    if (rows < 2) rows = 2;
    if (cols > VT_MAX_COLS) cols = VT_MAX_COLS;
    if (rows > VT_MAX_ROWS) rows = VT_MAX_ROWS;
    vt->cols = cols;
    vt->rows = rows;
    vt->cells = (VTCell *)malloc((long)cols * rows * sizeof(VTCell));
    vt->alt = (VTCell *)malloc((long)cols * rows * sizeof(VTCell));
    vt->dirty = (unsigned char *)malloc(rows);
    if (!vt->cells || !vt->alt || !vt->dirty) {
        vt_free(vt);
        return -1;
    }
    reset_state(vt);
    blank(vt, vt->cells, (long)cols * rows);
    blank(vt, vt->alt, (long)cols * rows);
    vt_mark_all(vt);
    return 0;
}

void vt_free(VT *vt)
{
    free(vt->cells); vt->cells = 0;
    free(vt->alt); vt->alt = 0;
    free(vt->dirty); vt->dirty = 0;
}

void vt_reset(VT *vt)
{
    if (vt->alt_active) {
        VTCell *t = vt->cells; vt->cells = vt->alt; vt->alt = t;
        vt->alt_active = 0;
    }
    reset_state(vt);
    blank(vt, vt->cells, (long)vt->cols * vt->rows);
    vt_mark_all(vt);
}

static void copy_screen(VTCell *dst, int dcols, int drows, const VTCell *src, int scols, int srows, int shift)
{
    /* shift: source rows dropped from the top */
    int y, x;
    for (y = 0; y < drows; y++) {
        int sy = y + shift;
        for (x = 0; x < dcols; x++) {
            VTCell *d = &dst[(long)y * dcols + x];
            if (sy >= 0 && sy < srows && x < scols) *d = src[(long)sy * scols + x];
            else { d->ch = ' '; d->attr = 0; d->fg = d->bg = VT_DEFAULT_COLOR; }
        }
    }
}

int vt_resize(VT *vt, int cols, int rows)
{
    VTCell *nc, *na;
    unsigned char *nd;
    int shift = 0;
    if (cols < 2) cols = 2;
    if (rows < 2) rows = 2;
    if (cols > VT_MAX_COLS) cols = VT_MAX_COLS;
    if (rows > VT_MAX_ROWS) rows = VT_MAX_ROWS;
    if (cols == vt->cols && rows == vt->rows) return 0;
    nc = (VTCell *)malloc((long)cols * rows * sizeof(VTCell));
    na = (VTCell *)malloc((long)cols * rows * sizeof(VTCell));
    nd = (unsigned char *)malloc(rows);
    if (!nc || !na || !nd) { free(nc); free(na); free(nd); return -1; }
    /* keep the cursor row on screen: drop rows from the top if needed */
    if (vt->cy >= rows) shift = vt->cy - rows + 1;
    copy_screen(nc, cols, rows, vt->cells, vt->cols, vt->rows, shift);
    copy_screen(na, cols, rows, vt->alt, vt->cols, vt->rows, shift);
    free(vt->cells); free(vt->alt); free(vt->dirty);
    vt->cells = nc; vt->alt = na; vt->dirty = nd;
    vt->cols = cols;
    vt->rows = rows;
    vt->cy -= shift;
    vt->cx = clampi(vt->cx, 0, cols - 1);
    vt->cy = clampi(vt->cy, 0, rows - 1);
    vt->wrapnext = 0;
    vt->top = 0;
    vt->bot = rows - 1;
    vt->saved.cy = clampi(vt->saved.cy - shift, 0, rows - 1);
    vt->saved.cx = clampi(vt->saved.cx, 0, cols - 1);
    vt_mark_all(vt);
    return 0;
}

/* ------------------------------------------------------------------ output */

static void put_char(VT *vt, unsigned char c)
{
    VTCell *cell;
    if (vt->wrapnext) {
        if (vt->autowrap) {
            vt->cx = 0;
            index_down(vt);
        }
        vt->wrapnext = 0;
    }
    if (vt->insert && vt->cx < vt->cols - 1) {
        memmove(&VT_CELL(vt, vt->cx + 1, vt->cy), &VT_CELL(vt, vt->cx, vt->cy),
                (vt->cols - vt->cx - 1) * sizeof(VTCell));
    }
    cell = &VT_CELL(vt, vt->cx, vt->cy);
    cell->ch = c;
    cell->attr = vt->attr;
    cell->fg = vt->fg;
    cell->bg = vt->bg;
    mark(vt, vt->cy);
    vt->last_ch = c;
    if (vt->cx == vt->cols - 1) {
        if (vt->autowrap) vt->wrapnext = 1;
    } else
        vt->cx++;
}

static void print_unicode(VT *vt, unsigned long u)
{
    unsigned char c;
    if (u < 0x20 || (u >= 0x7F && u < 0xA0)) return;
    if (u < 0x80) {
        c = (unsigned char)u;
        if (vt->charset[vt->gl] == '0' && c >= 0x5F && c <= 0x7E) c = dec_graphics(c);
    } else
        c = unicode_to_mac(u);
    put_char(vt, c);
}

static void do_tab(VT *vt, int n)
{
    while (n-- > 0) {
        int x = vt->cx + 1;
        while (x < vt->cols - 1 && !vt->tabs[x]) x++;
        vt->cx = x < vt->cols ? x : vt->cols - 1;
    }
    vt->wrapnext = 0;
}

static void back_tab(VT *vt, int n)
{
    while (n-- > 0 && vt->cx > 0) {
        int x = vt->cx - 1;
        while (x > 0 && !vt->tabs[x]) x--;
        vt->cx = x;
    }
    vt->wrapnext = 0;
}

static void control(VT *vt, unsigned char c)
{
    switch (c) {
    case 7: if (vt->bell) vt->bell(vt->ctx); break;
    case 8:
        if (vt->wrapnext) vt->wrapnext = 0;
        else if (vt->cx > 0) vt->cx--;
        break;
    case 9: do_tab(vt, 1); break;
    case 10: case 11: case 12:
        index_down(vt);
        if (vt->lnm) vt->cx = 0;
        vt->wrapnext = 0;
        break;
    case 13: vt->cx = 0; vt->wrapnext = 0; break;
    case 14: vt->gl = 1; break;
    case 15: vt->gl = 0; break;
    }
}

static void reply(VT *vt, const char *s)
{
    if (vt->reply) vt->reply(vt->ctx, s, (int)strlen(s));
}

static void put_num(char **p, int v)
{
    char tmp[12];
    int n = 0;
    if (v < 0) v = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *(*p)++ = tmp[--n];
}

static int P(VT *vt, int i, int def)   /* parameter i, 0/missing -> def */
{
    if (i >= vt->nparams || vt->params[i] == 0) return def;
    return vt->params[i];
}

static void sgr(VT *vt)
{
    int i;
    if (vt->nparams == 0) { vt->attr = 0; vt->fg = vt->bg = VT_DEFAULT_COLOR; return; }
    for (i = 0; i < vt->nparams; i++) {
        int p = vt->params[i];
        if (p == 0) { vt->attr = 0; vt->fg = vt->bg = VT_DEFAULT_COLOR; }
        else if (p == 1) vt->attr |= VT_BOLD;
        else if (p == 4) vt->attr |= VT_UNDERLINE;
        else if (p == 5 || p == 6) vt->attr |= VT_BLINK;
        else if (p == 7) vt->attr |= VT_REVERSE;
        else if (p == 21 || p == 22) vt->attr &= ~VT_BOLD;
        else if (p == 24) vt->attr &= ~VT_UNDERLINE;
        else if (p == 25) vt->attr &= ~VT_BLINK;
        else if (p == 27) vt->attr &= ~VT_REVERSE;
        else if (p >= 30 && p <= 37) vt->fg = (unsigned char)(p - 30);
        else if (p == 39) vt->fg = VT_DEFAULT_COLOR;
        else if (p >= 40 && p <= 47) vt->bg = (unsigned char)(p - 40);
        else if (p == 49) vt->bg = VT_DEFAULT_COLOR;
        else if (p >= 90 && p <= 97) vt->fg = (unsigned char)(p - 90 + 8);
        else if (p >= 100 && p <= 107) vt->bg = (unsigned char)(p - 100 + 8);
        else if (p == 38 || p == 48) {
            /* 256-colour / RGB: 38;5;n or 38;2;r;g;b - map to the nearest of 16 */
            int col = -1;
            if (i + 2 < vt->nparams && vt->params[i + 1] == 5) {
                int n = vt->params[i + 2];
                col = n < 16 ? n : 7;
                i += 2;
            } else if (i + 4 < vt->nparams && vt->params[i + 1] == 2) {
                int r = vt->params[i + 2] > 127, g = vt->params[i + 3] > 127, b = vt->params[i + 4] > 127;
                col = r | (g << 1) | (b << 2);
                i += 4;
            }
            if (col >= 0) {
                if (p == 38) vt->fg = (unsigned char)col; else vt->bg = (unsigned char)col;
            }
        }
    }
}

static void swap_screen(VT *vt, int to_alt, int clear)
{
    VTCell *t;
    if (to_alt == vt->alt_active) {
        if (clear && to_alt) clear_cells(vt, 0, 0, vt->cols - 1, vt->rows - 1);
        return;
    }
    t = vt->cells; vt->cells = vt->alt; vt->alt = t;
    vt->alt_active = to_alt;
    if (clear && to_alt) blank(vt, vt->cells, (long)vt->cols * vt->rows);
    vt_mark_all(vt);
}

static void set_mode(VT *vt, int on)
{
    int i;
    for (i = 0; i < vt->nparams; i++) {
        int p = vt->params[i];
        if (vt->priv == '?') {
            switch (p) {
            case 1: vt->appcursor = (unsigned char)on; break;
            case 5: vt->reverse_video = (unsigned char)on; vt_mark_all(vt); break;
            case 6: vt->origin = (unsigned char)on; move_to(vt, 0, on ? vt->top : 0); break;
            case 7: vt->autowrap = (unsigned char)on; if (!on) vt->wrapnext = 0; break;
            case 25: vt->cursor_visible = (unsigned char)on; break;
            case 47: case 1047: swap_screen(vt, on, 0); break;
            case 1048: if (on) save_cursor(vt, &vt->saved); else restore_cursor(vt, &vt->saved); break;
            case 1049:
                if (on) { save_cursor(vt, &vt->alt_saved); swap_screen(vt, 1, 1); }
                else { swap_screen(vt, 0, 0); restore_cursor(vt, &vt->alt_saved); }
                break;
            }
        } else if (vt->priv == 0) {
            if (p == 4) vt->insert = (unsigned char)on;
            else if (p == 20) vt->lnm = (unsigned char)on;
        }
    }
}

static void csi_dispatch(VT *vt, unsigned char f)
{
    int n, i;
    char buf[32], *p;
    if (vt->inter) {
        /* CSI ! p (DECSTR soft reset) is the only one worth honouring */
        if (vt->inter == '!' && f == 'p') {
            vt->attr = 0; vt->fg = vt->bg = VT_DEFAULT_COLOR;
            vt->insert = vt->origin = vt->appcursor = 0;
            vt->autowrap = vt->cursor_visible = 1;
            vt->top = 0; vt->bot = vt->rows - 1;
        }
        return;
    }
    if (vt->priv == '?' && f != 'h' && f != 'l') {
        if (f == 'n' && P(vt, 0, 0) == 6) goto cpr;
        return;
    }
    if (vt->priv == '>') {
        if (f == 'c') reply(vt, "\033[>0;95;0c");
        return;
    }
    if (vt->priv == '=') return;
    switch (f) {
    case '@':   /* ICH */
        n = P(vt, 0, 1);
        if (n > vt->cols - vt->cx) n = vt->cols - vt->cx;
        memmove(&VT_CELL(vt, vt->cx + n, vt->cy), &VT_CELL(vt, vt->cx, vt->cy), (vt->cols - vt->cx - n) * sizeof(VTCell));
        blank(vt, &VT_CELL(vt, vt->cx, vt->cy), n);
        mark(vt, vt->cy);
        vt->wrapnext = 0;
        break;
    case 'A': move_rel_y(vt, -P(vt, 0, 1)); break;
    case 'B': case 'e': move_rel_y(vt, P(vt, 0, 1)); break;
    case 'C': case 'a':
        vt->cx = clampi(vt->cx + P(vt, 0, 1), 0, vt->cols - 1);
        vt->wrapnext = 0;
        break;
    case 'D':
        vt->cx = clampi(vt->cx - P(vt, 0, 1), 0, vt->cols - 1);
        vt->wrapnext = 0;
        break;
    case 'E': move_rel_y(vt, P(vt, 0, 1)); vt->cx = 0; break;
    case 'F': move_rel_y(vt, -P(vt, 0, 1)); vt->cx = 0; break;
    case 'G': case '`': vt->cx = clampi(P(vt, 0, 1) - 1, 0, vt->cols - 1); vt->wrapnext = 0; break;
    case 'H': case 'f':
        move_to(vt, P(vt, 1, 1) - 1, P(vt, 0, 1) - 1 + (vt->origin ? vt->top : 0));
        break;
    case 'I': do_tab(vt, P(vt, 0, 1)); break;
    case 'Z': back_tab(vt, P(vt, 0, 1)); break;
    case 'J':
        n = P(vt, 0, 0);
        if (n == 0) clear_cells(vt, vt->cx, vt->cy, vt->cols - 1, vt->rows - 1);
        else if (n == 1) clear_cells(vt, 0, 0, vt->cx, vt->cy);
        else if (n == 2 || n == 3) clear_cells(vt, 0, 0, vt->cols - 1, vt->rows - 1);
        vt->wrapnext = 0;
        break;
    case 'K':
        n = P(vt, 0, 0);
        if (n == 0) clear_cells(vt, vt->cx, vt->cy, vt->cols - 1, vt->cy);
        else if (n == 1) clear_cells(vt, 0, vt->cy, vt->cx, vt->cy);
        else if (n == 2) clear_cells(vt, 0, vt->cy, vt->cols - 1, vt->cy);
        vt->wrapnext = 0;
        break;
    case 'L':   /* IL */
        if (vt->cy >= vt->top && vt->cy <= vt->bot) {
            scroll_down(vt, vt->cy, vt->bot, P(vt, 0, 1));
            vt->cx = 0;
        }
        vt->wrapnext = 0;
        break;
    case 'M':   /* DL */
        if (vt->cy >= vt->top && vt->cy <= vt->bot) {
            scroll_up(vt, vt->cy, vt->bot, P(vt, 0, 1));
            vt->cx = 0;
        }
        vt->wrapnext = 0;
        break;
    case 'P':   /* DCH */
        n = P(vt, 0, 1);
        if (n > vt->cols - vt->cx) n = vt->cols - vt->cx;
        memmove(&VT_CELL(vt, vt->cx, vt->cy), &VT_CELL(vt, vt->cx + n, vt->cy), (vt->cols - vt->cx - n) * sizeof(VTCell));
        blank(vt, &VT_CELL(vt, vt->cols - n, vt->cy), n);
        mark(vt, vt->cy);
        vt->wrapnext = 0;
        break;
    case 'S': scroll_up(vt, vt->top, vt->bot, P(vt, 0, 1)); break;
    case 'T': if (vt->nparams <= 1) scroll_down(vt, vt->top, vt->bot, P(vt, 0, 1)); break;
    case 'X':   /* ECH */
        n = P(vt, 0, 1);
        if (n > vt->cols - vt->cx) n = vt->cols - vt->cx;
        blank(vt, &VT_CELL(vt, vt->cx, vt->cy), n);
        mark(vt, vt->cy);
        vt->wrapnext = 0;
        break;
    case 'b':   /* REP */
        n = P(vt, 0, 1);
        if (n > vt->cols * vt->rows) n = vt->cols * vt->rows;
        for (i = 0; i < n; i++) put_char(vt, vt->last_ch);
        break;
    case 'c': if (P(vt, 0, 0) == 0) reply(vt, "\033[?1;2c"); break;
    case 'd': move_to(vt, vt->cx, P(vt, 0, 1) - 1 + (vt->origin ? vt->top : 0)); break;
    case 'g':
        n = P(vt, 0, 0);
        if (n == 0) vt->tabs[vt->cx] = 0;
        else if (n == 3) memset(vt->tabs, 0, sizeof vt->tabs);
        break;
    case 'h': set_mode(vt, 1); break;
    case 'l': set_mode(vt, 0); break;
    case 'm': sgr(vt); break;
    case 'n':
        n = P(vt, 0, 0);
        if (n == 5) reply(vt, "\033[0n");
        else if (n == 6) {
cpr:
            p = buf;
            *p++ = '\033'; *p++ = '[';
            if (vt->priv == '?') *p++ = '?';
            put_num(&p, vt->cy + 1 - (vt->origin ? vt->top : 0));
            *p++ = ';';
            put_num(&p, vt->cx + 1);
            *p++ = 'R';
            *p = 0;
            reply(vt, buf);
        }
        break;
    case 'r': {
        int t = P(vt, 0, 1) - 1, b = P(vt, 1, vt->rows) - 1;
        if (b > vt->rows - 1) b = vt->rows - 1;
        if (t < b) {
            vt->top = t;
            vt->bot = b;
            move_to(vt, 0, vt->origin ? vt->top : 0);
        }
        break;
    }
    case 's': save_cursor(vt, &vt->saved); break;
    case 'u': restore_cursor(vt, &vt->saved); break;
    }
}

static void esc_dispatch(VT *vt, unsigned char c)
{
    int x, y;
    if (vt->inter) {
        if (vt->inter == '#' && c == '8') {   /* DECALN: fill with E */
            for (y = 0; y < vt->rows; y++)
                for (x = 0; x < vt->cols; x++) {
                    VTCell *cell = &VT_CELL(vt, x, y);
                    cell->ch = 'E'; cell->attr = 0; cell->fg = cell->bg = VT_DEFAULT_COLOR;
                }
            vt_mark_all(vt);
        }
        return;
    }
    switch (c) {
    case '7': save_cursor(vt, &vt->saved); break;
    case '8': restore_cursor(vt, &vt->saved); break;
    case 'D': index_down(vt); vt->wrapnext = 0; break;
    case 'E': index_down(vt); vt->cx = 0; vt->wrapnext = 0; break;
    case 'M': reverse_index(vt); vt->wrapnext = 0; break;
    case 'H': vt->tabs[vt->cx] = 1; break;
    case 'c': vt_reset(vt); break;
    case '=': vt->appkeypad = 1; break;
    case '>': vt->appkeypad = 0; break;
    case 'Z': reply(vt, "\033[?1;2c"); break;
    }
}

static void utf8_byte(VT *vt, unsigned char c)
{
    if (vt->ulen) {
        if ((c & 0xC0) == 0x80) {
            vt->ucs = (vt->ucs << 6) | (c & 0x3F);
            if (--vt->ulen == 0) print_unicode(vt, vt->ucs);
            return;
        }
        /* broken sequence: show a replacement and reprocess this byte */
        vt->ulen = 0;
        put_char(vt, '?');
    }
    if (c < 0x80) print_unicode(vt, c);
    else if ((c & 0xE0) == 0xC0) { vt->ucs = c & 0x1F; vt->ulen = 1; }
    else if ((c & 0xF0) == 0xE0) { vt->ucs = c & 0x0F; vt->ulen = 2; }
    else if ((c & 0xF8) == 0xF0) { vt->ucs = c & 0x07; vt->ulen = 3; }
    else print_unicode(vt, c);  /* stray byte: treat as Latin-1 */
}

void vt_feed(VT *vt, const unsigned char *buf, long n)
{
    long i;
    for (i = 0; i < n; i++) {
        unsigned char c = buf[i];

        /* string states swallow everything up to BEL or ST */
        if (vt->state == S_OSC || vt->state == S_STR) {
            if (c == 7 && vt->state == S_OSC) vt->state = S_GROUND;
            else if (c == 0x1B) vt->state = vt->state == S_OSC ? S_OSC_ESC : S_STR_ESC;
            else if (c == 0x18 || c == 0x1A) vt->state = S_GROUND;
            continue;
        }
        if (vt->state == S_OSC_ESC || vt->state == S_STR_ESC) {
            if (c == '\\') vt->state = S_GROUND;
            else vt->state = vt->state == S_OSC_ESC ? S_OSC : S_STR;
            continue;
        }

        if (c < 0x20 || c == 0x7F) {
            if (c == 0x1B) {
                vt->state = S_ESC;
                vt->inter = 0;
                vt->ulen = 0;
            } else if (c == 0x18 || c == 0x1A) {
                vt->state = S_GROUND;
            } else if (c != 0x7F) {
                control(vt, c);
            }
            continue;
        }

        switch (vt->state) {
        case S_GROUND:
            utf8_byte(vt, c);
            break;
        case S_ESC:
            if (c == '[') {
                vt->state = S_CSI;
                vt->nparams = 0;
                vt->param_started = 0;
                vt->priv = 0;
                vt->inter = 0;
                memset(vt->params, 0, sizeof vt->params);
            } else if (c == ']') vt->state = S_OSC;
            else if (c == 'P' || c == 'X' || c == '^' || c == '_') vt->state = S_STR;
            else if (c == '(' || c == ')') { vt->inter = (char)c; vt->state = S_CHARSET; }
            else if (c >= 0x20 && c <= 0x2F) { vt->inter = (char)c; vt->state = S_ESC_INTER; }
            else { esc_dispatch(vt, c); vt->state = S_GROUND; }
            break;
        case S_ESC_INTER:
            if (c >= 0x20 && c <= 0x2F) break;
            esc_dispatch(vt, c);
            vt->state = S_GROUND;
            break;
        case S_CHARSET:
            vt->charset[vt->inter == ')' ? 1 : 0] = c == '0' ? '0' : 'B';
            vt->state = S_GROUND;
            break;
        case S_CSI:
            if (c >= '0' && c <= '9') {
                if (vt->nparams == 0) vt->nparams = 1;
                if (vt->nparams <= VT_MAX_PARAMS) {
                    int *p = &vt->params[vt->nparams - 1];
                    if (*p < 10000) *p = *p * 10 + (c - '0');
                }
                vt->param_started = 1;
            } else if (c == ';' || c == ':') {
                if (vt->nparams == 0) vt->nparams = 1;
                if (vt->nparams < VT_MAX_PARAMS) vt->nparams++;
            } else if (c >= '<' && c <= '?') {
                if (vt->nparams == 0 && !vt->param_started) vt->priv = (char)c;
            } else if (c >= 0x20 && c <= 0x2F) {
                vt->inter = (char)c;
            } else if (c >= 0x40 && c <= 0x7E) {
                if (vt->nparams > VT_MAX_PARAMS) vt->nparams = VT_MAX_PARAMS;
                csi_dispatch(vt, c);
                vt->state = S_GROUND;
            } else
                vt->state = S_GROUND;
            break;
        }
    }
}
