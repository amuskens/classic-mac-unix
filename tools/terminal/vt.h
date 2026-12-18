/*
 * vt.h - a small VT100/ANSI terminal emulator core for Linux Terminal.
 *
 * Plain C with no Mac Toolbox calls, so it builds and is unit-tested on
 * the host (tools/terminal/test_vt.c) as well as in the 68k app.
 *
 * The screen is a grid of cells holding Mac Roman characters: UTF-8 from
 * Linux is decoded and mapped to Mac Roman (anything that has no Mac
 * Roman glyph becomes '?', box drawing becomes - | +).
 *
 * The front end draws from vt->cells. vt_feed() marks changed rows in
 * vt->dirty and records whole-region scrolls in vt->scroll_n (rows moved
 * up; negative = down) for [scroll_top, scroll_bot], so the front end can
 * move the pixels (ScrollRect) and only draw the rows the scroll exposed.
 * If vt->full_redraw is set the front end must ignore scroll_n and draw
 * every row.
 */
#ifndef VT_H
#define VT_H

#define VT_MAX_COLS 250
#define VT_MAX_ROWS 100
#define VT_MAX_PARAMS 16

/* cell attributes */
#define VT_BOLD      0x01
#define VT_UNDERLINE 0x02
#define VT_REVERSE   0x04
#define VT_BLINK     0x08

#define VT_DEFAULT_COLOR 0xFF   /* fg/bg: 0-7 ANSI colours, 8-15 bright, 0xFF default */

typedef struct {
    unsigned char ch;       /* Mac Roman */
    unsigned char attr;
    unsigned char fg, bg;
} VTCell;

typedef struct VT VT;
typedef void (*VTReplyProc)(void *ctx, const char *s, int n);
typedef void (*VTBellProc)(void *ctx);

typedef struct {
    int cx, cy;
    unsigned char attr, fg, bg;
    unsigned char origin, autowrap;
    unsigned char charset[2];
    int gl;
    int wrapnext;
} VTSaved;

struct VT {
    int cols, rows;
    VTCell *cells;              /* rows * cols */
    VTCell *alt;                /* the other screen (alternate or main) */
    int alt_active;
    unsigned char *dirty;       /* per row */
    int full_redraw;
    int scroll_n, scroll_top, scroll_bot;

    int cx, cy;                 /* cursor, 0-based */
    int wrapnext;               /* the last column was written: wrap before the next char */
    unsigned char attr, fg, bg; /* current rendition */
    int top, bot;               /* scrolling region, inclusive */

    /* modes */
    unsigned char autowrap, origin, insert, lnm;
    unsigned char appcursor, appkeypad, cursor_visible, reverse_video;
    unsigned char tabs[VT_MAX_COLS];
    unsigned char charset[2];   /* 'B' ASCII or '0' DEC special graphics */
    int gl;                     /* 0 = G0, 1 = G1 (SO/SI) */

    VTSaved saved, alt_saved;
    unsigned char last_ch;      /* for REP */

    /* parser */
    int state;
    int params[VT_MAX_PARAMS];
    int nparams;
    int param_started;
    char priv;                  /* '?', '>', '=' or 0 */
    char inter;                 /* intermediate byte or 0 */
    unsigned long ucs;          /* UTF-8 decoder */
    int ulen;

    /* Optional history sink for rows leaving the primary screen. */
    void (*history)(void *ctx, const VTCell *row, int cols);
    VTReplyProc reply;
    VTBellProc bell;
    void *ctx;
};

int  vt_init(VT *vt, int cols, int rows);     /* 0 = ok, -1 = no memory */
void vt_free(VT *vt);
int  vt_resize(VT *vt, int cols, int rows);   /* keeps the text around the cursor */
void vt_reset(VT *vt);                        /* RIS */
void vt_feed(VT *vt, const unsigned char *buf, long n);
void vt_clear_damage(VT *vt);                 /* after the front end has drawn */
void vt_mark_all(VT *vt);

#define VT_CELL(vt, x, y) ((vt)->cells[(long)(y) * (vt)->cols + (x)])

/* Keyboard helpers: Mac Roman <-> Unicode */
unsigned long vt_macroman_to_unicode(unsigned char c);
int  vt_utf8_encode(unsigned long u, char *out);   /* returns length */

#endif
