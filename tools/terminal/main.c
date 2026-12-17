/*
 * Linux Terminal - a VT100 terminal window onto the Linux system that
 * macbox (apple-linux) runs on. Retro68, 68k, classic Toolbox.
 *
 * Each window is one Linux shell on a pseudo-terminal, reached through
 * macbox's .LinuxPTY driver (pty.c, macbox/basilisk/pty_macbox.cpp). The
 * terminal emulation itself is vt.c. See docs/linux-terminal.md.
 *
 * Event-loop, menu, Apple-event and SIZE patterns follow the author's
 * retro-writer classic apps (set-clock/src/main.c, main.r): real key
 * fields in MENU resources, a Quit Apple-event handler so Shut Down does
 * not stall, Toolbox_EnsureStack (mac-shared/mac_toolbox.h).
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Menus.h>
#include <Fonts.h>
#include <Dialogs.h>
#include <Events.h>
#include <AppleEvents.h>
#include <Gestalt.h>
#include <OSUtils.h>
#include <Memory.h>
#include <Resources.h>
#include <ToolUtils.h>
#include <TextUtils.h>
#include <Devices.h>
#include <SegLoad.h>
#include <LowMem.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include "vt.h"
#include "pty.h"

#define kCreator 'LTRM'
#ifndef suspendResumeMessage
#define suspendResumeMessage 0x01
#endif
#ifndef controlKey
#define controlKey 4096
#endif
#ifndef zoomDocProc
#define zoomDocProc 8
#endif
#ifndef resumeFlag
#define resumeFlag 1
#endif

enum { mApple = 128, mFile, mEdit, mTerminal };
enum { iAbout = 1 };
enum { iNewWindow = 1, iCloseWindow, iFileSep, iQuit };
enum { iUndo = 1, iEditSep1, iCut, iCopy, iPaste, iClear, iEditSep2, iSelectAll };
enum { iInterrupt = 1, iSendEOF, iTermSep1, iDeleteBS, iTermSep2, iResetTerm, iStdSize };
enum { kMsgAlert = 128, kAboutAlert = 129 };

#define kMargin 3
#define kGutter 15          /* right-hand strip with the grow box */
#define kOutQSize 16384
#define kReadChunk 2048

typedef struct Term {
    WindowPtr win;
    VT vt;
    short sid;              /* .LinuxPTY session, -1 = none */
    long pid;
    Boolean ended;          /* the shell exited; Return starts a new one */
    unsigned char *outq;    /* bytes waiting for the pty */
    long outlen;
    Boolean cursor_drawn;
    short dcx, dcy;         /* where the cursor block was drawn */
    Boolean cursor_hollow;  /* drawn as a frame (inactive window) */
    long sel_lo, sel_hi;    /* selection, linear cell indices [lo, hi) */
    struct Term *next;
} Term;

static Term *gTerms;
static Boolean gDone;
static Boolean gHasColor;
static Boolean gInBackground;
static Boolean gDelIsBS;
static short gCharW = 6, gLineH = 11, gAscent = 9;
static long gLastActivity;  /* TickCount of the last I/O */
static short gWindowCount;
static unsigned char gReadBuf[kReadChunk];

/* ANSI colours, a little darker than full intensity so yellow and cyan
   stay readable on the white Mac background */
static const RGBColor kPalette[16] = {
    {0x0000, 0x0000, 0x0000}, {0xC000, 0x0000, 0x0000}, {0x0000, 0x9000, 0x0000}, {0x9000, 0x7000, 0x0000},
    {0x0000, 0x0000, 0xD000}, {0xB000, 0x0000, 0xB000}, {0x0000, 0x8000, 0x9000}, {0xC000, 0xC000, 0xC000},
    {0x6000, 0x6000, 0x6000}, {0xFFFF, 0x3000, 0x3000}, {0x0000, 0xC000, 0x0000}, {0xC000, 0xA000, 0x0000},
    {0x3000, 0x3000, 0xFFFF}, {0xFFFF, 0x3000, 0xFFFF}, {0x0000, 0xB000, 0xC000}, {0xFFFF, 0xFFFF, 0xFFFF}
};
static const long kOldColors[8] = { blackColor, redColor, greenColor, yellowColor, blueColor, magentaColor, cyanColor, whiteColor };

static void PStr(Str255 out, const char *s)
{
    size_t n = strlen(s);
    if (n > 255) n = 255;
    out[0] = (unsigned char)n;
    memcpy(out + 1, s, n);
}

static void Message(const char *s)
{
    Str255 p;
    PStr(p, s);
    ParamText(p, (ConstStringPtr)"\p", (ConstStringPtr)"\p", (ConstStringPtr)"\p");
    InitCursor();
    Alert(kMsgAlert, NULL);
}

/* ------------------------------------------------------------ geometry */

static void CellRect(short x, short y, Rect *r)
{
    r->left = kMargin + x * gCharW;
    r->top = kMargin + y * gLineH;
    r->right = r->left + gCharW;
    r->bottom = r->top + gLineH;
}

static short WinWidth(short cols) { return kMargin * 2 + cols * gCharW + kGutter; }
static short WinHeight(short rows) { return kMargin * 2 + rows * gLineH; }

static Term *TermOf(WindowPtr w)
{
    Term *t;
    for (t = gTerms; t; t = t->next)
        if (t->win == w) return t;
    return NULL;
}

static Term *FrontTerm(void) { return TermOf(FrontWindow()); }

/* ------------------------------------------------------------ drawing */

static void SetColors(short fg, short bg)
{
    if (gHasColor) {
        RGBForeColor((RGBColor *)&kPalette[fg]);
        RGBBackColor((RGBColor *)&kPalette[bg]);
    } else {
        ForeColor(kOldColors[fg & 7]);
        BackColor(kOldColors[bg & 7]);
    }
}

static void DefaultColors(void)
{
    ForeColor(blackColor);
    BackColor(whiteColor);
}

static Boolean Selected(Term *t, short x, short y)
{
    long i = (long)y * t->vt.cols + x;
    return i >= t->sel_lo && i < t->sel_hi;
}

static void DrawRow(Term *t, short y)
{
    VT *vt = &t->vt;
    short x = 0;
    char buf[VT_MAX_COLS];
    while (x < vt->cols) {
        VTCell *c = &VT_CELL(vt, x, y);
        unsigned char attr = c->attr, fg = c->fg, bg = c->bg;
        Boolean sel = Selected(t, x, y);
        short x2 = x + 1, n = 0, efg, ebg, tmp;
        Rect r;
        buf[n++] = (char)c->ch;
        while (x2 < vt->cols) {
            VTCell *d = &VT_CELL(vt, x2, y);
            if (d->attr != attr || d->fg != fg || d->bg != bg || Selected(t, x2, y) != sel) break;
            buf[n++] = (char)d->ch;
            x2++;
        }
        efg = fg == VT_DEFAULT_COLOR ? 0 : fg;
        ebg = bg == VT_DEFAULT_COLOR ? 15 : bg;
        if (fg == VT_DEFAULT_COLOR && bg != VT_DEFAULT_COLOR && (bg & 7) == 0) efg = 15;
        if (((attr & VT_REVERSE) != 0) ^ sel ^ (vt->reverse_video != 0)) {
            tmp = efg; efg = ebg; ebg = tmp;
        }
        SetColors(efg, ebg);
        r.left = kMargin + x * gCharW;
        r.right = kMargin + x2 * gCharW;
        r.top = kMargin + y * gLineH;
        r.bottom = r.top + gLineH;
        EraseRect(&r);
        /* skip runs of blanks: nothing to draw */
        {
            short k = 0;
            while (k < n && buf[k] == ' ') k++;
            if (k < n || (attr & VT_UNDERLINE)) {
                MoveTo(r.left, r.top + gAscent);
                DrawText(buf, 0, n);
                if (attr & (VT_BOLD | VT_BLINK)) {
                    /* overstrike one pixel right: real bold would widen Monaco */
                    MoveTo(r.left + 1, r.top + gAscent);
                    DrawText(buf, 0, n);
                }
                if (attr & VT_UNDERLINE) {
                    MoveTo(r.left, r.top + gAscent + 1);
                    LineTo(r.right - 1, r.top + gAscent + 1);
                }
            }
        }
        x = x2;
    }
    DefaultColors();
}

static void ToggleCursor(Term *t, short x, short y, Boolean hollow)
{
    Rect r;
    CellRect(x, y, &r);
    DefaultColors();
    if (hollow) {
        PenMode(patXor);
        FrameRect(&r);
        PenNormal();
    } else
        InvertRect(&r);
}

static void HideTermCursor(Term *t)
{
    if (t->cursor_drawn) {
        ToggleCursor(t, t->dcx, t->dcy, t->cursor_hollow);
        t->cursor_drawn = false;
    }
}

static void ShowTermCursor(Term *t)
{
    VT *vt = &t->vt;
    if (t->cursor_drawn || !vt->cursor_visible || t->ended) return;
    t->dcx = vt->cx;
    t->dcy = vt->cy;
    t->cursor_hollow = !(t->win == FrontWindow() && !gInBackground);
    ToggleCursor(t, t->dcx, t->dcy, t->cursor_hollow);
    t->cursor_drawn = true;
}

/* Bring the window up to date with the terminal: scroll, redraw the
   damaged rows, move the cursor. */
static void Flush(Term *t)
{
    VT *vt = &t->vt;
    GrafPtr old;
    short y;
    GetPort(&old);
    SetPort(t->win);
    TextFont(kFontIDMonaco);
    TextSize(9);
    HideTermCursor(t);
    if (!vt->full_redraw && vt->scroll_n) {
        Rect r, exposed;
        RgnHandle upd = NewRgn(), exp = NewRgn();
        short n = vt->scroll_n;
        r.left = kMargin;
        r.right = kMargin + vt->cols * gCharW;
        r.top = kMargin + vt->scroll_top * gLineH;
        r.bottom = kMargin + (vt->scroll_bot + 1) * gLineH;
        DefaultColors();
        ScrollRect(&r, 0, -n * gLineH, upd);
        exposed = r;
        if (n > 0) exposed.top = r.bottom - n * gLineH;
        else exposed.bottom = r.top - n * gLineH;
        /* parts of the window that were covered come back as an update */
        RectRgn(exp, &exposed);
        DiffRgn(upd, exp, upd);
        if (!EmptyRgn(upd)) InvalRgn(upd);
        DisposeRgn(upd);
        DisposeRgn(exp);
    }
    for (y = 0; y < vt->rows; y++)
        if (vt->full_redraw || vt->dirty[y]) DrawRow(t, y);
    vt_clear_damage(vt);
    ShowTermCursor(t);
    SetPort(old);
}

static void DrawGrow(Term *t)
{
    Rect r = t->win->portRect;
    RgnHandle clip = NewRgn();
    GetClip(clip);
    r.left = r.right - kGutter;
    EraseRect(&r);
    ClipRect(&r);
    DrawGrowIcon(t->win);
    SetClip(clip);
    DisposeRgn(clip);
}

static void Update(Term *t)
{
    Rect r;
    Flush(t);   /* outside BeginUpdate: the cursor state must match the screen */
    BeginUpdate(t->win);
    SetPort(t->win);
    TextFont(kFontIDMonaco);
    TextSize(9);
    DefaultColors();
    /* margins */
    r = t->win->portRect;
    r.right -= kGutter;
    EraseRect(&r);
    DrawGrow(t);
    t->cursor_drawn = false;
    vt_mark_all(&t->vt);
    {
        short y;
        for (y = 0; y < t->vt.rows; y++) DrawRow(t, y);
    }
    vt_clear_damage(&t->vt);
    ShowTermCursor(t);
    EndUpdate(t->win);
}

static void Activate(Term *t, Boolean on)
{
    SetPort(t->win);
    HideTermCursor(t);
    ShowTermCursor(t);
    DrawGrow(t);
}

/* ------------------------------------------------------------ I/O */

static void SendBytes(Term *t, const void *p, long n)
{
    if (t->sid < 0 || n <= 0) return;
    if (t->outlen + n > kOutQSize) {
        n = kOutQSize - t->outlen;
        SysBeep(1);
        if (n <= 0) return;
    }
    memcpy(t->outq + t->outlen, p, n);
    t->outlen += n;
}

static void SendStr(Term *t, const char *s) { SendBytes(t, s, (long)strlen(s)); }

static void TermReply(void *ctx, const char *s, int n) { SendBytes((Term *)ctx, s, n); }
static void TermBell(void *ctx) { SysBeep(1); }

static void ClearSelection(Term *t)
{
    if (t->sel_lo < t->sel_hi) {
        short y0 = (short)(t->sel_lo / t->vt.cols), y1 = (short)((t->sel_hi - 1) / t->vt.cols), y;
        for (y = y0; y <= y1 && y < t->vt.rows; y++) t->vt.dirty[y] = 1;
    }
    t->sel_lo = t->sel_hi = 0;
}

static void FeedText(Term *t, const char *s)
{
    vt_feed(&t->vt, (const unsigned char *)s, (long)strlen(s));
}

static Boolean StartShell(Term *t)
{
    OSErr err = Pty_NewSession(t->vt.rows, t->vt.cols, kCreator, &t->sid, &t->pid);
    if (err != noErr) {
        char msg[120];
        t->sid = -1;
        t->ended = true;
        sprintf(msg, "\033[0m[Linux could not start a shell (error %d; see /var/log/macbox.log). "
                     "Press Return to try again.]\r\n", err);
        FeedText(t, msg);
        return false;
    }
    t->ended = false;
    t->outlen = 0;
    return true;
}

static void EndSession(Term *t)
{
    if (t->sid >= 0) Pty_CloseSession(t->sid);
    t->sid = -1;
}

/* Move data both ways; returns true if anything happened */
static Boolean PollTerm(Term *t)
{
    Boolean busy = false;
    long total = 0;
    if (t->sid < 0) return false;
    if (t->outlen > 0) {
        long n = Pty_Write(t->sid, t->outq, t->outlen);
        if (n > 0) {
            memmove(t->outq, t->outq + n, t->outlen - n);
            t->outlen -= n;
            busy = true;
        }
    }
    for (;;) {
        unsigned short flags = 0;
        long n = Pty_Read(t->sid, gReadBuf, kReadChunk, &flags);
        if (n > 0) {
            if (t->sel_lo < t->sel_hi) ClearSelection(t);
            vt_feed(&t->vt, gReadBuf, n);
            total += n;
            busy = true;
        }
        if (n < 0 || (flags & kPtyEOF)) {
            EndSession(t);
            t->ended = true;
            t->outlen = 0;
            FeedText(t, "\r\n\033[0m[Process completed. Press Return for a new shell.]");
            busy = true;
            break;
        }
        /* keep the Mac responsive: at most 8K per pass */
        if (n < kReadChunk || total >= 4 * kReadChunk) break;
    }
    if (busy) Flush(t);
    return busy;
}

/* ------------------------------------------------------------ windows */

static void SetWindowTitle(Term *t)
{
    char s[64];
    Str255 p;
    if (gWindowCount <= 1 && t == gTerms && !t->next)
        sprintf(s, "Linux Terminal");
    else
        sprintf(s, "Linux Terminal %d", (int)GetWRefCon(t->win));
    PStr(p, s);
    SetWTitle(t->win, p);
}

static void ResizeTerm(Term *t, short cols, short rows)
{
    if (vt_resize(&t->vt, cols, rows) != 0) { SysBeep(1); return; }
    t->sel_lo = t->sel_hi = 0;
    t->cursor_drawn = false;
    SizeWindow(t->win, WinWidth(t->vt.cols), WinHeight(t->vt.rows), true);
    SetPort(t->win);
    InvalRect(&t->win->portRect);
    if (t->sid >= 0) Pty_SetSize(t->sid, t->vt.rows, t->vt.cols);
}

static void NewTerm(void)
{
    Term *t = (Term *)NewPtrClear(sizeof(Term));
    Rect r, scr = qd.screenBits.bounds;
    short cols = 80, rows = 24, off;
    static short serial;
    if (!t) { SysBeep(1); return; }
    t->outq = (unsigned char *)NewPtr(kOutQSize);
    t->sid = -1;
    t->vt.reply = TermReply;
    t->vt.bell = TermBell;
    t->vt.ctx = t;
    /* fit small screens */
    while (rows > 5 && WinHeight(rows) + 60 > scr.bottom - scr.top) rows--;
    while (cols > 20 && WinWidth(cols) + 10 > scr.right - scr.left) cols--;
    if (!t->outq || vt_init(&t->vt, cols, rows) != 0) {
        if (t->outq) DisposePtr((Ptr)t->outq);
        DisposePtr((Ptr)t);
        Message("Not enough memory for another terminal window.");
        return;
    }
    off = (gWindowCount % 6) * 20;
    r.left = scr.left + 12 + off;
    r.top = scr.top + 44 + off;
    r.right = r.left + WinWidth(cols);
    r.bottom = r.top + WinHeight(rows);
    if (gHasColor)
        t->win = NewCWindow(NULL, &r, (ConstStringPtr)"\pLinux Terminal", true, zoomDocProc, (WindowPtr)-1, true, 0);
    else
        t->win = NewWindow(NULL, &r, (ConstStringPtr)"\pLinux Terminal", true, zoomDocProc, (WindowPtr)-1, true, 0);
    if (!t->win) {
        vt_free(&t->vt);
        DisposePtr((Ptr)t->outq);
        DisposePtr((Ptr)t);
        SysBeep(1);
        return;
    }
    SetWRefCon(t->win, ++serial);
    t->next = gTerms;
    gTerms = t;
    gWindowCount++;
    SetWindowTitle(t);
    SetPort(t->win);
    TextFont(kFontIDMonaco);
    TextSize(9);
    StartShell(t);
}

static void CloseTerm(Term *t)
{
    Term **pp;
    EndSession(t);
    for (pp = &gTerms; *pp; pp = &(*pp)->next)
        if (*pp == t) { *pp = t->next; break; }
    DisposeWindow(t->win);
    vt_free(&t->vt);
    DisposePtr((Ptr)t->outq);
    DisposePtr((Ptr)t);
    gWindowCount--;
}

/* Biggest grid that fits the screen (zoom box) */
static void ZoomTerm(Term *t, short part)
{
    Rect scr = qd.screenBits.bounds;
    short cols, rows;
    if (part == inZoomOut) {
        cols = (scr.right - scr.left - 8 - kMargin * 2 - kGutter) / gCharW;
        rows = (scr.bottom - scr.top - 46 - kMargin * 2) / gLineH;
        if (cols > VT_MAX_COLS) cols = VT_MAX_COLS;
        if (rows > VT_MAX_ROWS) rows = VT_MAX_ROWS;
        MoveWindow(t->win, scr.left + 4, scr.top + 42, false);
    } else {
        cols = 80;
        rows = 24;
    }
    ResizeTerm(t, cols, rows);
}

/* ------------------------------------------------------------ clipboard */

static void DoCopy(Term *t)
{
    VT *vt = &t->vt;
    long i, n = 0, len = t->sel_hi - t->sel_lo;
    char *buf;
    short lastrow;
    if (len <= 0) { SysBeep(1); return; }
    buf = NewPtr(len + vt->rows + 1);
    if (!buf) { SysBeep(1); return; }
    lastrow = (short)(t->sel_lo / vt->cols);
    for (i = t->sel_lo; i < t->sel_hi; i++) {
        short y = (short)(i / vt->cols), x = (short)(i % vt->cols);
        if (y != lastrow) {
            while (n > 0 && buf[n - 1] == ' ') n--;
            buf[n++] = '\r';
            lastrow = y;
        }
        buf[n++] = (char)VT_CELL(vt, x, y).ch;
    }
    while (n > 0 && buf[n - 1] == ' ') n--;
    ZeroScrap();
    PutScrap(n, 'TEXT', buf);
    DisposePtr(buf);
}

static void DoPaste(Term *t)
{
    Handle h = NewHandle(0);
    long off = 0, len, i;
    if (!h || t->sid < 0) { if (h) DisposeHandle(h); return; }
    len = GetScrap(h, 'TEXT', &off);
    if (len > 0) {
        HLock(h);
        for (i = 0; i < len; i++) {
            unsigned char c = (unsigned char)(*h)[i];
            char u[4];
            int k;
            if (c == '\n') c = '\r';
            k = vt_utf8_encode(vt_macroman_to_unicode(c), u);
            SendBytes(t, u, k);
        }
        HUnlock(h);
    }
    DisposeHandle(h);
}

static void SelectAll(Term *t)
{
    short y;
    t->sel_lo = 0;
    t->sel_hi = (long)t->vt.rows * t->vt.cols;
    for (y = 0; y < t->vt.rows; y++) t->vt.dirty[y] = 1;
    Flush(t);
}

/* ------------------------------------------------------------ mouse */

static long CellAt(Term *t, Point p)
{
    short x = (p.h - kMargin + gCharW / 2) / gCharW, y = (p.v - kMargin) / gLineH;
    if (p.v < kMargin) y = 0;
    if (y < 0) y = 0;
    if (y >= t->vt.rows) { y = t->vt.rows - 1; x = t->vt.cols; }
    if (x < 0) x = 0;
    if (x > t->vt.cols) x = t->vt.cols;
    return (long)y * t->vt.cols + x;
}

static void SetSel(Term *t, long a, long b)
{
    long lo = a < b ? a : b, hi = a < b ? b : a;
    long olo = t->sel_lo, ohi = t->sel_hi, y0, y1, y;
    if (lo == olo && hi == ohi) return;
    /* redraw the rows whose selection state changed */
    y0 = (lo < olo ? lo : olo) / t->vt.cols;
    y1 = ((hi > ohi ? hi : ohi) - 1) / t->vt.cols;
    if (ohi <= olo) { y0 = lo / t->vt.cols; y1 = (hi - 1) / t->vt.cols; }
    if (hi <= lo && ohi > olo) { y0 = olo / t->vt.cols; y1 = (ohi - 1) / t->vt.cols; }
    for (y = y0; y <= y1 && y < t->vt.rows; y++) if (y >= 0) t->vt.dirty[y] = 1;
    t->sel_lo = lo;
    t->sel_hi = hi;
    Flush(t);
}

static void ContentClick(Term *t, EventRecord *ev)
{
    Point p = ev->where;
    long anchor, cur;
    SetPort(t->win);
    GlobalToLocal(&p);
    if (p.h >= t->win->portRect.right - kGutter) return;
    anchor = CellAt(t, p);
    SetSel(t, anchor, anchor);
    while (StillDown()) {
        GetMouse(&p);
        cur = CellAt(t, p);
        SetSel(t, anchor, cur);
    }
}

/* ------------------------------------------------------------ keyboard */

static void DoKey(Term *t, EventRecord *ev)
{
    unsigned char ch = ev->message & charCodeMask;
    short key = (ev->message & keyCodeMask) >> 8;
    Boolean ctrl = (ev->modifiers & controlKey) != 0;
    const char *seq = NULL;
    VT *vt = &t->vt;
    char u[4];
    int k;

    if (t->ended) {
        if (ch == '\r' || ch == 3) {
            FeedText(t, "\r\n");
            StartShell(t);
            Flush(t);
        }
        return;
    }
    if (t->sid < 0) return;
    ObscureCursor();
    if (t->sel_lo < t->sel_hi) { ClearSelection(t); Flush(t); }

    switch (ch) {
    case 0x1C: seq = vt->appcursor ? "\033OD" : "\033[D"; break;
    case 0x1D: seq = vt->appcursor ? "\033OC" : "\033[C"; break;
    case 0x1E: seq = vt->appcursor ? "\033OA" : "\033[A"; break;
    case 0x1F: seq = vt->appcursor ? "\033OB" : "\033[B"; break;
    }
    if (!seq) switch (key) {
    case 0x33: seq = gDelIsBS ? "\b" : "\177"; break;   /* Delete (backspace) */
    case 0x75: seq = "\033[3~"; break;                  /* forward delete */
    case 0x73: seq = "\033[1~"; break;                  /* Home */
    case 0x77: seq = "\033[4~"; break;                  /* End */
    case 0x74: seq = "\033[5~"; break;                  /* Page Up */
    case 0x79: seq = "\033[6~"; break;                  /* Page Down */
    case 0x72: seq = "\033[2~"; break;                  /* Help = Insert */
    case 0x7A: seq = "\033OP"; break;                   /* F1 */
    case 0x78: seq = "\033OQ"; break;
    case 0x63: seq = "\033OR"; break;
    case 0x76: seq = "\033OS"; break;
    case 0x60: seq = "\033[15~"; break;                 /* F5 */
    case 0x61: seq = "\033[17~"; break;
    case 0x62: seq = "\033[18~"; break;
    case 0x64: seq = "\033[19~"; break;
    case 0x65: seq = "\033[20~"; break;
    case 0x6D: seq = "\033[21~"; break;
    case 0x67: seq = "\033[23~"; break;
    case 0x6F: seq = "\033[24~"; break;                 /* F12 */
    case 0x4C: case 0x34: if (!ctrl) seq = "\r"; break; /* Enter */
    case 0x47: seq = "\033"; break;                     /* Clear */
    }
    if (seq) { SendStr(t, seq); return; }

    if (ctrl) {
        /* most keyboard layouts already give control codes; cover the rest */
        if (ch >= 'a' && ch <= 'z') ch -= 0x60;
        else if (ch >= '@' && ch <= '_') ch &= 0x1F;
        else if (ch == ' ' || ch == '2') ch = 0;
        else if (ch == '/') ch = 0x1F;
        SendBytes(t, &ch, 1);
        return;
    }
    k = vt_utf8_encode(vt_macroman_to_unicode(ch), u);
    SendBytes(t, u, k);
}

/* ------------------------------------------------------------ menus */

static void AdjustMenus(void)
{
    Term *t = FrontTerm();
    MenuHandle file = GetMenuHandle(mFile), edit = GetMenuHandle(mEdit), term = GetMenuHandle(mTerminal);
    Boolean live = t && t->sid >= 0;
    if (t) EnableItem(file, iCloseWindow); else DisableItem(file, iCloseWindow);
    if (!t) {
        /* a desk accessory may be in front */
        EnableItem(edit, iUndo); EnableItem(edit, iCut); EnableItem(edit, iCopy);
        EnableItem(edit, iPaste); EnableItem(edit, iClear);
        DisableItem(edit, iSelectAll);
    } else {
        DisableItem(edit, iUndo); DisableItem(edit, iCut); DisableItem(edit, iClear);
        if (t->sel_lo < t->sel_hi) EnableItem(edit, iCopy); else DisableItem(edit, iCopy);
        if (live) EnableItem(edit, iPaste); else DisableItem(edit, iPaste);
        EnableItem(edit, iSelectAll);
    }
    if (live) { EnableItem(term, iInterrupt); EnableItem(term, iSendEOF); }
    else { DisableItem(term, iInterrupt); DisableItem(term, iSendEOF); }
    if (t) { EnableItem(term, iResetTerm); EnableItem(term, iStdSize); }
    else { DisableItem(term, iResetTerm); DisableItem(term, iStdSize); }
    CheckItem(term, iDeleteBS, gDelIsBS);
}

static void DoAbout(void)
{
    char s[200];
    Str255 p;
    sprintf(s, "Linux shells in Mac windows, through macbox's .LinuxPTY driver (refNum %d). "
               "Shells run as root.", Pty_RefNum());
    PStr(p, s);
    ParamText(p, (ConstStringPtr)"\p", (ConstStringPtr)"\p", (ConstStringPtr)"\p");
    Alert(kAboutAlert, NULL);
}

static void DoMenu(long mr)
{
    short menu = HiWord(mr), item = LoWord(mr);
    Term *t = FrontTerm();
    switch (menu) {
    case mApple:
        if (item == iAbout) DoAbout();
        else {
            Str255 name;
            GetMenuItemText(GetMenuHandle(mApple), item, name);
            OpenDeskAcc(name);
        }
        break;
    case mFile:
        if (item == iNewWindow) NewTerm();
        else if (item == iCloseWindow) {
            WindowPtr w = FrontWindow();
            if (t) CloseTerm(t);
            else if (w && ((WindowPeek)w)->windowKind < 0) CloseDeskAcc(((WindowPeek)w)->windowKind);
        } else if (item == iQuit) gDone = true;
        break;
    case mEdit:
        if (SystemEdit(item - 1)) break;
        if (!t) break;
        if (item == iCopy) DoCopy(t);
        else if (item == iPaste) DoPaste(t);
        else if (item == iSelectAll) SelectAll(t);
        break;
    case mTerminal:
        if (!t) break;
        if (item == iInterrupt) SendStr(t, "\003");
        else if (item == iSendEOF) SendStr(t, "\004");
        else if (item == iDeleteBS) gDelIsBS = !gDelIsBS;
        else if (item == iResetTerm) { vt_reset(&t->vt); t->sel_lo = t->sel_hi = 0; Flush(t); }
        else if (item == iStdSize) ResizeTerm(t, 80, 24);
        break;
    }
    HiliteMenu(0);
}

/* ------------------------------------------------------------ events */

static void DoMouseDown(EventRecord *ev)
{
    WindowPtr w;
    short part = FindWindow(ev->where, &w);
    Term *t = TermOf(w);
    switch (part) {
    case inMenuBar:
        AdjustMenus();
        DoMenu(MenuSelect(ev->where));
        break;
    case inSysWindow:
        SystemClick(ev, w);
        break;
    case inDrag:
        DragWindow(w, ev->where, &qd.screenBits.bounds);
        break;
    case inGoAway:
        if (t && TrackGoAway(w, ev->where)) CloseTerm(t);
        break;
    case inGrow:
        if (t) {
            Rect lim;
            long sz;
            lim.left = WinWidth(20);
            lim.top = WinHeight(5);
            lim.right = WinWidth(VT_MAX_COLS) + 1;
            lim.bottom = WinHeight(VT_MAX_ROWS) + 1;
            sz = GrowWindow(w, ev->where, &lim);
            if (sz) ResizeTerm(t, (LoWord(sz) - kMargin * 2 - kGutter) / gCharW, (HiWord(sz) - kMargin * 2) / gLineH);
        }
        break;
    case inZoomIn:
    case inZoomOut:
        if (t && TrackBox(w, ev->where, part)) ZoomTerm(t, part);
        break;
    case inContent:
        if (w != FrontWindow()) SelectWindow(w);
        else if (t) ContentClick(t, ev);
        break;
    }
}

static void DoEvent(EventRecord *ev)
{
    Term *t;
    switch (ev->what) {
    case mouseDown:
        DoMouseDown(ev);
        break;
    case keyDown:
    case autoKey:
        if (ev->modifiers & cmdKey) {
            char c = ev->message & charCodeMask;
            t = FrontTerm();
            if (c == '.' && t) { SendStr(t, "\003"); break; }
            if (ev->what == keyDown) {
                AdjustMenus();
                DoMenu(MenuKey(c));
            }
        } else if ((t = FrontTerm()) != NULL) {
            DoKey(t, ev);
            gLastActivity = TickCount();
            PollTerm(t);
        }
        break;
    case updateEvt:
        t = TermOf((WindowPtr)ev->message);
        if (t) Update(t);
        else { BeginUpdate((WindowPtr)ev->message); EndUpdate((WindowPtr)ev->message); }
        break;
    case activateEvt:
        t = TermOf((WindowPtr)ev->message);
        if (t) Activate(t, (ev->modifiers & activeFlag) != 0);
        break;
    case osEvt:
        if (((ev->message >> 24) & 0xFF) == suspendResumeMessage) {
            gInBackground = (ev->message & resumeFlag) == 0;
            t = FrontTerm();
            if (t) Activate(t, !gInBackground);
        }
        break;
    case kHighLevelEvent:
        AEProcessAppleEvent(ev);
        break;
    }
}

static pascal OSErr AEQuit(const AppleEvent *e, AppleEvent *r, long refcon) { gDone = true; return noErr; }
static pascal OSErr AEOpenApp(const AppleEvent *e, AppleEvent *r, long refcon)
{
    if (!gTerms) NewTerm();
    return noErr;
}
static pascal OSErr AENoOp(const AppleEvent *e, AppleEvent *r, long refcon) { return noErr; }

static void InstallAEHandlers(void)
{
    long resp;
    if (Gestalt('evnt', &resp) != noErr) return;
    AEInstallEventHandler('aevt', 'oapp', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AEOpenApp), 0, false);
    AEInstallEventHandler('aevt', 'rapp', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AEOpenApp), 0, false);
    AEInstallEventHandler('aevt', 'odoc', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AENoOp), 0, false);
    AEInstallEventHandler('aevt', 'pdoc', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AENoOp), 0, false);
    AEInstallEventHandler('aevt', 'quit', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AEQuit), 0, false);
}

/* ------------------------------------------------------------ main */

static void EnsureStack(long bytes)   /* mac-shared/mac_toolbox.h Toolbox_EnsureStack */
{
    Ptr limit = LMGetCurStackBase() - bytes;
    if (limit < LMGetApplLimit()) SetApplLimit(limit);
}

int main(void)
{
    long qdv;
    FontInfo fi;
    OSErr err;
    Boolean started = false;

    /* host code of the driver runs on this stack while it serves a call */
    EnsureStack(48L * 1024L);
    MaxApplZone();
    MoreMasters();
    MoreMasters();
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    gHasColor = Gestalt('qd  ', &qdv) == noErr && qdv >= 0x100;

    {
        MenuHandle apple = GetMenu(mApple);
        AppendResMenu(apple, 'DRVR');
        InsertMenu(apple, 0);
        InsertMenu(GetMenu(mFile), 0);
        InsertMenu(GetMenu(mEdit), 0);
        InsertMenu(GetMenu(mTerminal), 0);
        DrawMenuBar();
    }
    InstallAEHandlers();

    /* character cell size of Monaco 9, measured in a private port: the
       current port here is the Window Manager's, shared by every
       application (setting its font changed the Finder's menu bar) */
    {
        GrafPort measure;
        GrafPtr old;
        GetPort(&old);
        OpenPort(&measure);
        TextFont(kFontIDMonaco);
        TextSize(9);
        GetFontInfo(&fi);
        gCharW = CharWidth('M');
        ClosePort(&measure);
        SetPort(old);
    }
    gLineH = fi.ascent + fi.descent + fi.leading;
    gAscent = fi.ascent;
    if (gCharW < 4) gCharW = 6;
    if (gLineH < 8) gLineH = 11;

    err = Pty_Init();
    if (err != noErr) {
        char msg[220];
        sprintf(msg, "Linux Terminal only works on apple-linux, where Mac OS runs inside macbox. "
                     "The .LinuxPTY driver was not found on this Mac (error %d).", err);
        Message(msg);
        return 0;
    }
    /* shells left over from an earlier copy that crashed */
    Pty_CloseOwner(kCreator);

    gLastActivity = TickCount();
    while (!gDone) {
        EventRecord ev;
        Term *t;
        long sleep, idle = TickCount() - gLastActivity;
        Boolean busy = false;

        /* poll fast while output is flowing, slowly when idle */
        if (idle < 30) sleep = 1;
        else if (idle < 300) sleep = gInBackground ? 10 : 4;
        else sleep = gInBackground ? 30 : 10;
        if (WaitNextEvent(everyEvent, &ev, sleep, NULL))
            DoEvent(&ev);
        if (!started) {
            /* no 'oapp' arrived (System 6, or launched oddly): open a window anyway */
            started = true;
            if (!gTerms) NewTerm();
        }
        for (t = gTerms; t; t = t->next)
            if (PollTerm(t)) busy = true;
        if (busy) gLastActivity = TickCount();
    }

    while (gTerms) CloseTerm(gTerms);
    Pty_CloseOwner(kCreator);
    return 0;
}
