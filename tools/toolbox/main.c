/*
 * Linux Toolbox - the Mac half of the Remote Toolbox (docs/remote-toolbox.md).
 * Retro68, 68k, classic Toolbox, System 7.
 *
 * Runs in the background (Startup Items). It polls macbox's .LinuxToolbox
 * driver from its event loop; when a Linux program asks for an alert, a
 * text prompt, a simple dialog or a Standard File dialog, it comes to the
 * front, shows it with the real Dialog Manager / Standard File, sends the
 * answer back through the driver and gives the front back to whoever had
 * it. While a dialog is up it keeps polling for a cancel (the Linux
 * program went away) and for its timeout.
 *
 * It only ever answers requests: the driver gives it nothing it could use
 * to start Linux programs or touch Linux files. The frame format is in
 * macbox/rtb_proto.h; macbox has already converted every string to
 * MacRoman with CR line ends and checked the field sizes, but this code
 * still parses defensively.
 *
 * Event-loop, Apple-event and SIZE patterns follow tools/terminal/main.c
 * (and through it the retro-writer classic apps).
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
#include <TextEdit.h>
#include <Devices.h>
#include <Files.h>
#include <StandardFile.h>
#include <Processes.h>
#include <SegLoad.h>
#include <LowMem.h>
#include <string.h>
#include <stdio.h>

#include "../../macbox/rtb_proto.h"
#include "front.h"

#ifndef suspendResumeMessage
#define suspendResumeMessage 0x01
#endif
#ifndef resumeFlag
#define resumeFlag 1
#endif

/* GetFrontProcess is missing from the Multiversal interfaces */
pascal OSErr RtbGetFrontProcess(ProcessSerialNumber *psn) M68K_INLINE(0x70FF, 0x2F00, 0x3F3C, 0x0039, 0xA88F);

enum { mApple = 128, mFile };
enum { kFrameMax = RTB_HDR + RTB_MAX_UI_PAYLOAD };
enum { kAbortTimeout = 1000, kAbortCancel = 1001 };	/* fake item numbers */
enum { kExtFSID = 0x6261 };	/* 'ba': Basilisk's ExtFS (the "Unix" volume) */

static short gRefNum;
static Boolean gDone;
static Boolean gDriverOK;
static Boolean gInFront;
static unsigned char gReq[kFrameMax];		/* the request being served */
static unsigned char gOut[kFrameMax];		/* reply under construction */
static long gOutLen;
static unsigned char gCancelBuf[64];

/* ------------------------------------------------------------ driver */

static void W16(CntrlParam *p, int off, unsigned short v) { p->csParam[off / 2] = (short)v; }
static void W32(CntrlParam *p, int off, unsigned long v)
{
	p->csParam[off / 2] = (short)(v >> 16);
	p->csParam[off / 2 + 1] = (short)(v & 0xFFFF);
}
static unsigned long R32(CntrlParam *p, int off)
{
	return ((unsigned long)(unsigned short)p->csParam[off / 2] << 16) | (unsigned short)p->csParam[off / 2 + 1];
}

static OSErr DrvCall(CntrlParam *p, short code, Boolean status)
{
	p->ioCompletion = NULL;
	p->ioCRefNum = gRefNum;
	p->csCode = code;
	return status ? PBStatusSync((ParmBlkPtr)p) : PBControlSync((ParmBlkPtr)p);
}

static OSErr DrvOpen(void)
{
	ParamBlockRec pb;
	CntrlParam cp;
	OSErr err;
	memset(&pb, 0, sizeof pb);
	pb.ioParam.ioNamePtr = (StringPtr)RTB_DRVR_NAME;
	err = PBOpenSync(&pb);
	if (err != noErr) return err;
	gRefNum = pb.ioParam.ioRefNum;
	memset(&cp, 0, sizeof cp);
	err = DrvCall(&cp, RTB_CS_VERSION, true);
	if (err != noErr) return err;
	if (R32(&cp, 10) != RTB_DRVR_SIG) return -1;
	return noErr;
}

/* Next frame from macbox into buf; 0 if none. cancelsOnly: leave UI
   requests queued (used while a dialog is up). */
static long DrvNext(unsigned char *buf, long max, Boolean cancelsOnly)
{
	CntrlParam cp;
	memset(&cp, 0, sizeof cp);
	W32(&cp, 2, (unsigned long)buf);
	W32(&cp, 6, max);
	W16(&cp, 14, RTB_NEXT_OPEN_DOCS | (cancelsOnly ? 1 : 0));
	if (DrvCall(&cp, RTB_CS_NEXT, true) != noErr) return 0;
	return (long)R32(&cp, 10);
}

static void DrvSimple(short code, const void *buf, long len)
{
	CntrlParam cp;
	memset(&cp, 0, sizeof cp);
	W32(&cp, 2, (unsigned long)buf);
	W32(&cp, 6, len);
	DrvCall(&cp, code, false);
}

static void Log(const char *s) { if (gDriverOK) DrvSimple(RTB_CS_LOG, s, strlen(s)); }

/* ------------------------------------------------------------ frames */

static unsigned short G16(const unsigned char *p) { return (unsigned short)((p[0] << 8) | p[1]); }
static unsigned long G32(const unsigned char *p)
{
	return ((unsigned long)p[0] << 24) | ((unsigned long)p[1] << 16) | ((unsigned long)p[2] << 8) | p[3];
}
static void P16(unsigned char *p, unsigned short v) { p[0] = v >> 8; p[1] = v; }
static void P32(unsigned char *p, unsigned long v) { P16(p, v >> 16); P16(p + 2, v & 0xFFFF); }

static void ReplyBegin(unsigned long id)
{
	P32(gOut, RTB_MAGIC);
	P16(gOut + 4, RTB_VERSION);
	P16(gOut + 6, RTB_T_REPLY);
	P32(gOut + 8, id);
	P32(gOut + 12, 0);
	P32(gOut + 16, 0);
	gOutLen = RTB_HDR;
}

static void ReplyField(unsigned short tag, const void *d, unsigned short n)
{
	if (gOutLen + 4 + n > kFrameMax) return;
	P16(gOut + gOutLen, tag);
	P16(gOut + gOutLen + 2, n);
	if (n) BlockMoveData(d, gOut + gOutLen + 4, n);
	gOutLen += 4 + n;
}

static void ReplyU16(unsigned short tag, unsigned short v)
{
	unsigned char b[2];
	P16(b, v);
	ReplyField(tag, b, 2);
}

static void ReplySend(long status)
{
	if (!gDriverOK) return;
	P32(gOut + 12, (unsigned long)status);
	P32(gOut + 16, gOutLen - RTB_HDR);
	DrvSimple(RTB_CS_REPLY, gOut, gOutLen);
}

/* A parsed request: pointers into gReq */
typedef struct { const unsigned char *p; short n; } Str;
typedef struct { short kind; Str label; Str def; short checked; } DItem;	/* kind: tag */

typedef struct {
	unsigned short type;
	unsigned long id;
	Str text, info, title, deftext, name;
	Str buttons[RTB_MAX_BUTTONS];
	short nbuttons, def, cancel, icon;
	unsigned long timeout;
	DItem items[RTB_MAX_ITEMS];
	short nitems;
	OSType types[4];
	short ntypes;
	Str comps[32];
	short ncomps;
	const unsigned char *aedata;	/* OPEN_DOCS */
	long aelen;
	unsigned long aerefcon, appdir;
	short appvref;
} Req;

static Req gR;

static Boolean ParseRequest(long len)
{
	unsigned long plen, i;
	const unsigned char *pl = gReq + RTB_HDR;
	memset(&gR, 0, sizeof gR);
	if (len < RTB_HDR || G32(gReq) != RTB_MAGIC) return false;
	plen = G32(gReq + 16);
	if (plen > (unsigned long)(len - RTB_HDR)) return false;
	gR.type = G16(gReq + 6);
	gR.id = G32(gReq + 8);
	gR.cancel = -1;
	for (i = 0; i + 4 <= plen; ) {
		unsigned short tag = G16(pl + i), n = G16(pl + i + 2);
		const unsigned char *d = pl + i + 4;
		Str s;
		if (i + 4 + n > plen) return false;
		i += 4 + n;
		s.p = d;
		s.n = n > 2048 ? 2048 : n;
		switch (tag) {
		case RTB_F_TEXT: gR.text = s; break;
		case RTB_F_INFO: gR.info = s; break;
		case RTB_F_TITLE: gR.title = s; break;
		case RTB_F_DEFTEXT: gR.deftext = s; break;
		case RTB_F_NAME: gR.name = s; break;
		case RTB_F_BUTTON:
			if (gR.nbuttons < RTB_MAX_BUTTONS) gR.buttons[gR.nbuttons++] = s;
			break;
		case RTB_F_DEFAULT: if (n == 2) gR.def = G16(d); break;
		case RTB_F_CANCELIDX: if (n == 2) gR.cancel = (short)G16(d); break;
		case RTB_F_ICON: if (n == 2) gR.icon = G16(d); break;
		case RTB_F_TIMEOUT: if (n == 4) gR.timeout = G32(d); break;
		case RTB_F_FILETYPE: if (n == 4 && gR.ntypes < 4) gR.types[gR.ntypes++] = (OSType)G32(d); break;
		case RTB_F_COMP: if (gR.ncomps < 32 && n >= 1 && n <= 31) gR.comps[gR.ncomps++] = s; break;
		case RTB_F_AEDATA: gR.aedata = d; gR.aelen = n; break;
		case RTB_F_AEREFCON: if (n == 4) gR.aerefcon = G32(d); break;
		case RTB_F_APPVREF: if (n == 2) gR.appvref = (short)G16(d); break;
		case RTB_F_APPDIR: if (n == 4) gR.appdir = G32(d); break;
		case RTB_F_LABEL: case RTB_F_FIELD: case RTB_F_CHECK:
			if (gR.nitems < RTB_MAX_ITEMS) {
				DItem *it = &gR.items[gR.nitems++];
				it->kind = tag;
				it->label = s;
				if (tag == RTB_F_FIELD) {
					short k;
					for (k = 0; k < s.n && s.p[k]; k++) ;
					it->label.n = k;
					if (k < s.n) { it->def.p = s.p + k + 1; it->def.n = s.n - k - 1; }
				}
			}
			break;
		case RTB_F_CHECKED:
			if (n == 2 && gR.nitems > 0 && gR.items[gR.nitems - 1].kind == RTB_F_CHECK)
				gR.items[gR.nitems - 1].checked = G16(d) ? 1 : 0;
			break;
		}
	}
	if (gR.def >= gR.nbuttons) gR.def = 0;
	if (gR.cancel >= gR.nbuttons) gR.cancel = -1;
	return true;
}

static void PStrN(Str255 out, const unsigned char *s, short n)
{
	if (n > 255) n = 255;
	if (n < 0) n = 0;
	out[0] = (unsigned char)n;
	if (n) BlockMoveData(s, out + 1, n);
}

/* ---------------------------------------------- cancel and timeout */

static long gDeadline;		/* TickCount, 0 = none */
static long gNextPoll;
static short gAbort;		/* 0, RTB_E_TIMEOUT or RTB_E_CANCELLED */

static Boolean CheckAbort(void)
{
	long now = TickCount();
	if (gAbort) return true;
	if (gDeadline && now >= gDeadline) { gAbort = RTB_E_TIMEOUT; return true; }
	if (now >= gNextPoll) {
		long n;
		gNextPoll = now + 10;
		while ((n = DrvNext(gCancelBuf, sizeof gCancelBuf, true)) >= RTB_HDR) {
			if (G16(gCancelBuf + 6) == RTB_T_CANCEL && G32(gCancelBuf + 8) == gR.id) {
				gAbort = RTB_E_CANCELLED;
				return true;
			}
		}
	}
	return false;
}

/* ---------------------------------------------- front and back */

static FrontState gFront;		/* front.h: who gets the front back */

static Boolean IsMe(ProcessSerialNumber *psn)
{
	ProcessSerialNumber me;
	Boolean same = false;
	GetCurrentProcess(&me);
	SameProcess(psn, &me, &same);
	return same;
}

static void HandToFinder(void);

/* Give the front to the application remembered in gFront (front.h) or,
   if it has quit, to the Finder */
static void GiveFrontBack(void)
{
	ProcessSerialNumber psn;
	psn.highLongOfPSN = gFront.prev_hi;
	psn.lowLongOfPSN = gFront.prev_lo;
	if (SetFrontProcess(&psn) != noErr)
		HandToFinder();
}

/* A suspend or resume event: track whether we are in front, and give the
   front back if our switch came through after GoBack (front.h) */
static void FrontEvent(const EventRecord *ev)
{
	if (front_event(&gFront, (ev->message & resumeFlag) != 0))
		GiveFrontBack();
	gInFront = gFront.in_front;
}

/* Come to the front for a dialog. The application that was in front is
   remembered once per batch of requests and gets the front back after. */
static void ComeForward(void)
{
	ProcessSerialNumber front, me;
	long start, until;
	Boolean is_me = false;
	if (RtbGetFrontProcess(&front) == noErr)
		is_me = IsMe(&front);
	else
		front.highLongOfPSN = front.lowLongOfPSN = 0;
	gFront.in_front = gInFront;
	if (!front_come(&gFront, is_me, front.highLongOfPSN, front.lowLongOfPSN))
		return;
	GetCurrentProcess(&me);
	SetFrontProcess(&me);
	/* wait for our resume event: only then is it safe to put up a modal
	   dialog, and only then has the old front application handled its
	   suspend event (and exported its private scrap: ClipSync must read
	   the scrap after that). GetFrontProcess names us before the switch is
	   done, so it is not enough. Without a resume event (we were in front
	   already) go on after 1 s. A busy application can hold the switch off
	   for longer than the 3 s limit: GoBack then leaves it pending (front.h). */
	start = TickCount();
	until = start + 180;
	while (TickCount() < until) {
		EventRecord ev;
		if (WaitNextEvent(everyEvent, &ev, 1, NULL)) {
			if (ev.what == osEvt && ((ev.message >> 24) & 0xFF) == suspendResumeMessage)
				FrontEvent(&ev);
			else if (ev.what == kHighLevelEvent)
				AEProcessAppleEvent(&ev);
		}
		if (RtbGetFrontProcess(&front) == noErr && IsMe(&front) &&
		    (gFront.resumed || TickCount() - start > 60)) break;
	}
	front_come_done(&gFront);
	gInFront = true;
}

static void GoBack(void)
{
	if (front_go_back(&gFront))
		GiveFrontBack();
	gInFront = gFront.in_front;
}

static void HandToFinder(void)
{
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	psn.highLongOfPSN = 0;
	psn.lowLongOfPSN = kNoProcess;
	while (GetNextProcess(&psn) == noErr) {
		memset(&info, 0, sizeof info);
		info.processInfoLength = sizeof info;
		if (GetProcessInformation(&psn, &info) == noErr && info.processSignature == 'MACS') {
			SetFrontProcess(&psn);
			return;
		}
	}
}

/* ---------------------------------------------- dialog building */

typedef struct { Handle h; short count; } Ditl;

static void DitlInit(Ditl *d)
{
	d->h = NewHandleClear(2);
	d->count = 0;
	if (d->h) *(short *)*d->h = -1;
}

static short DitlAdd(Ditl *d, short type, short t, short l, short b, short r, const void *data, short len)
{
	long old;
	unsigned char *p;
	short *rp;
	if (!d->h) return 0;
	if (len > 255) len = 255;
	old = GetHandleSize(d->h);
	SetHandleSize(d->h, old + 14 + len + (len & 1));
	if (MemError() != noErr) return 0;
	p = (unsigned char *)*d->h + old;
	memset(p, 0, 4);
	rp = (short *)(p + 4);
	rp[0] = t; rp[1] = l; rp[2] = b; rp[3] = r;
	p[12] = (unsigned char)type;
	p[13] = (unsigned char)len;
	if (len) BlockMoveData(data, p + 14, len);
	if (len & 1) p[14 + len] = 0;
	d->count++;
	*(short *)*d->h = d->count - 1;
	return d->count;
}

/* user items that show wrapped text */
typedef struct { const unsigned char *p; short n, font, size; } UText;
static UText gUText[40];

static pascal void DrawUText(DialogPtr d, short item)
{
	short t;
	Handle h;
	Rect r;
	GrafPtr port;
	short of, os;
	if (item < 1 || item >= 40 || !gUText[item].p) return;
	GetPort(&port);
	SetPort(d);
	of = d->txFont;
	os = d->txSize;
	GetDialogItem(d, item, &t, &h, &r);
	TextFont(gUText[item].font);
	TextSize(gUText[item].size);
	TETextBox((Ptr)gUText[item].p, gUText[item].n, &r, 0);
	TextFont(of);
	TextSize(os);
	SetPort(port);
}

/* Height of text wrapped to width w in font/size (TextEdit does the wrapping) */
static short WrapHeight(const unsigned char *s, short n, short w, short font, short size, short maxh)
{
	Rect r;
	TEHandle te;
	GrafPtr port;
	short of, os, h;
	if (n <= 0) return 0;
	GetPort(&port);
	of = port->txFont;
	os = port->txSize;
	TextFont(font);
	TextSize(size);
	SetRect(&r, 0, 0, w, 2000);
	te = TENew(&r, &r);
	if (!te) { TextFont(of); TextSize(os); return maxh; }
	TESetText((Ptr)s, n, te);
	TECalText(te);
	h = (**te).nLines * (**te).lineHeight;
	if (n > 0 && s[n - 1] == '\r') h += (**te).lineHeight;
	TEDispose(te);
	TextFont(of);
	TextSize(os);
	if (h > maxh) h = maxh;
	return h + 2;
}

static ProcPtr gStdFilter;

static pascal Boolean Filter(DialogPtr d, EventRecord *e, short *item)
{
	if (CheckAbort()) {
		*item = gAbort == RTB_E_TIMEOUT ? kAbortTimeout : kAbortCancel;
		return true;
	}
	if (e->what == mouseDown) {
		WindowPtr w;
		if (FindWindow(e->where, &w) == inDrag && w == d) {
			Rect lim = qd.screenBits.bounds;
			InsetRect(&lim, 4, 4);
			DragWindow(w, e->where, &lim);
			*item = 0;
			return true;
		}
	}
	if (gStdFilter)
		return ((ModalFilterProcPtr)gStdFilter)(d, e, item);
	return false;
}

static pascal Boolean FilterYD(DialogPtr d, EventRecord *e, short *item, void *data)
{
	(void)d; (void)e; (void)data;
	if (CheckAbort()) {
		*item = sfItemCancelButton;
		return true;
	}
	return false;
}

/* Button row, right to left in request order. Returns the row's width. */
static short ButtonWidth(const Str *s)
{
	Str255 t;
	short w;
	PStrN(t, s->p, s->n);
	w = StringWidth(t) + 24;
	return w < 64 ? 64 : w;
}

static short ButtonsWidth(void)
{
	short k, w = 0;
	for (k = 0; k < gR.nbuttons; k++) w += ButtonWidth(&gR.buttons[k]) + (k ? 12 : 0);
	return w;
}

static void AddButtons(Ditl *dl, short y, short width)
{
	short k, x = width - 20;
	for (k = 0; k < gR.nbuttons; k++) {
		short bw = ButtonWidth(&gR.buttons[k]);
		DitlAdd(dl, ctrlItem + btnCtrl, y, x - bw, y + 20, x, gR.buttons[k].p, gR.buttons[k].n);
		x -= bw + 12;
	}
}

static DialogPtr MakeDialog(Ditl *dl, short width, short height)
{
	Rect b, scr = qd.screenBits.bounds;
	Str255 title;
	short mbar = GetMBarHeight();
	short top = mbar + (scr.bottom - scr.top - mbar - height) / 3;
	DialogPtr d;
	if (top < mbar + 20) top = mbar + 20;
	SetRect(&b, (scr.right - scr.left - width) / 2, top, (scr.right - scr.left - width) / 2 + width, top + height);
	PStrN(title, gR.title.p, gR.title.n);
	d = NewDialog(NULL, &b, title, false, gR.title.n ? movableDBoxProc : dBoxProc,
	              (WindowPtr)-1, false, 0, dl->h);
	if (!d) return NULL;
	SetDialogDefaultItem(d, gR.def + 1);
	if (gR.cancel >= 0) SetDialogCancelItem(d, gR.cancel + 1);
	return d;
}

static void SetUserItem(DialogPtr d, short item, const unsigned char *p, short n, short font, short size)
{
	short t;
	Handle h;
	Rect r;
	if (item <= 0 || item >= 40) return;
	gUText[item].p = p;
	gUText[item].n = n;
	gUText[item].font = font;
	gUText[item].size = size;
	GetDialogItem(d, item, &t, &h, &r);
	SetDialogItem(d, item, userItem + itemDisable, (Handle)NewUserItemUPP(DrawUText), &r);
}

/* Log where the buttons are, in global coordinates (for automated tests) */
static void LogButtons(DialogPtr d)
{
	short k, t;
	Handle h;
	Rect r;
	char line[120];
	GrafPtr port;
	GetPort(&port);
	SetPort(d);
	for (k = 0; k < gR.nbuttons; k++) {
		Point c;
		GetDialogItem(d, k + 1, &t, &h, &r);
		c.h = (r.left + r.right) / 2;
		c.v = (r.top + r.bottom) / 2;
		LocalToGlobal(&c);
		sprintf(line, "request %lu: button %d at %d,%d", gR.id, k, c.h, c.v);
		Log(line);
	}
	SetPort(port);
}

/* Run a modal dialog until a button is hit. Checkboxes toggle. Returns the
   button index or -1 on abort (gAbort set). */
static short RunModal(DialogPtr d, short firstCheck, short lastCheck)
{
	short item = 0;
	ModalFilterUPP f = NewModalFilterUPP(Filter);
	ShowWindow(d);
	SelectWindow(d);
	SetPort(d);
	LogButtons(d);
	InitCursor();
	for (;;) {
		ModalDialog(f, &item);
		if (item == kAbortTimeout || item == kAbortCancel) return -1;
		if (item >= 1 && item <= gR.nbuttons) return item - 1;
		if (item >= firstCheck && item <= lastCheck && firstCheck > 0) {
			short t;
			Handle h;
			Rect r;
			GetDialogItem(d, item, &t, &h, &r);
			if ((t & 0x7F) == ctrlItem + chkCtrl)
				SetControlValue((ControlHandle)h, !GetControlValue((ControlHandle)h));
		}
	}
}

/* ---------------------------------------------- the requests */

static void Alert1(void)
{
	Ditl dl;
	DialogPtr d;
	short width = gR.text.n > 300 ? 480 : 400;
	short left, tw, msgH, infoH, y, iconNo = 0, msgItem, infoItem = 0, button;
	short maxh = qd.screenBits.bounds.bottom - qd.screenBits.bounds.top - 140;
	if (ButtonsWidth() + 40 > width) width = ButtonsWidth() + 40;
	left = gR.icon ? 74 : 20;
	tw = width - left - 20;
	msgH = WrapHeight(gR.text.p, gR.text.n, tw, systemFont, 12, maxh / 2);
	infoH = WrapHeight(gR.info.p, gR.info.n, tw, applFont, 10, maxh / 2);
	y = 12;
	DitlInit(&dl);
	AddButtons(&dl, 0, width);			/* placed again below, once y is known */
	msgItem = DitlAdd(&dl, userItem + itemDisable, y, left, y + msgH, left + tw, NULL, 0);
	y += msgH;
	if (gR.info.n) {
		y += 6;
		infoItem = DitlAdd(&dl, userItem + itemDisable, y, left, y + infoH, left + tw, NULL, 0);
		y += infoH;
	}
	if (gR.icon) {
		unsigned char id[2];
		short icon = gR.icon == RTB_ICON_STOP ? 0 : gR.icon == RTB_ICON_CAUTION ? 2 : 1;
		id[0] = 0; id[1] = (unsigned char)icon;
		iconNo = DitlAdd(&dl, iconItem + itemDisable, 12, 20, 44, 52, id, 2);
		if (y < 44) y = 44;
	}
	y += 14;
	/* move the buttons to their row */
	{
		short k;
		unsigned char *p = (unsigned char *)*dl.h + 2;
		for (k = 0; k < gR.nbuttons; k++) {
			short *rp = (short *)(p + 4);
			rp[0] = y; rp[2] = y + 20;
			p += 14 + p[13] + (p[13] & 1);
		}
	}
	d = MakeDialog(&dl, width, y + 20 + 14);
	if (!d) { ReplySend(RTB_E_MAC); return; }
	SetUserItem(d, msgItem, gR.text.p, gR.text.n, systemFont, 12);
	if (infoItem) SetUserItem(d, infoItem, gR.info.p, gR.info.n, applFont, 10);
	(void)iconNo;
	button = RunModal(d, 0, -1);
	DisposeDialog(d);
	if (button < 0) { ReplySend(gAbort); return; }
	ReplyU16(RTB_F_BUTTONIDX, button);
	ReplySend(RTB_OK);
}

static void Ask(void)
{
	Ditl dl;
	DialogPtr d;
	short width = 400, tw = 360, msgH, y = 12, msgItem, editItem, button, t;
	Handle h;
	Rect r;
	Str255 s;
	if (ButtonsWidth() + 40 > width) { width = ButtonsWidth() + 40; tw = width - 40; }
	msgH = WrapHeight(gR.text.p, gR.text.n, tw, systemFont, 12, 200);
	DitlInit(&dl);
	AddButtons(&dl, 0, width);
	msgItem = DitlAdd(&dl, userItem + itemDisable, y, 20, y + msgH, 20 + tw, NULL, 0);
	y += msgH + 10;
	editItem = DitlAdd(&dl, editText, y, 23, y + 16, width - 23, gR.deftext.p, gR.deftext.n);
	y += 16 + 18;
	{
		short k;
		unsigned char *p = (unsigned char *)*dl.h + 2;
		for (k = 0; k < gR.nbuttons; k++) {
			short *rp = (short *)(p + 4);
			rp[0] = y; rp[2] = y + 20;
			p += 14 + p[13] + (p[13] & 1);
		}
	}
	d = MakeDialog(&dl, width, y + 20 + 14);
	if (!d) { ReplySend(RTB_E_MAC); return; }
	SetUserItem(d, msgItem, gR.text.p, gR.text.n, systemFont, 12);
	SelectDialogItemText(d, editItem, 0, 32767);
	button = RunModal(d, 0, -1);
	if (button < 0) { DisposeDialog(d); ReplySend(gAbort); return; }
	GetDialogItem(d, editItem, &t, &h, &r);
	GetDialogItemText(h, s);
	DisposeDialog(d);
	ReplyU16(RTB_F_BUTTONIDX, button);
	ReplyField(RTB_F_VALUE, s + 1, s[0]);
	ReplySend(RTB_OK);
}

static void Dialog1(void)
{
	Ditl dl;
	DialogPtr d;
	short width = 420, labelW = 0, k, y = 12, button;
	short itemNo[RTB_MAX_ITEMS], labelNo[RTB_MAX_ITEMS];
	short firstCheck = 0, lastCheck = -1, firstEdit = 0;
	Str255 s;
	for (k = 0; k < gR.nitems; k++) {
		if (gR.items[k].kind == RTB_F_FIELD) {
			short w;
			PStrN(s, gR.items[k].label.p, gR.items[k].label.n);
			w = StringWidth(s);
			if (w > labelW) labelW = w;
		}
	}
	if (labelW > 180) labelW = 180;
	if (ButtonsWidth() + 40 > width) width = ButtonsWidth() + 40;
	DitlInit(&dl);
	AddButtons(&dl, 0, width);
	for (k = 0; k < gR.nitems; k++) {
		DItem *it = &gR.items[k];
		labelNo[k] = itemNo[k] = 0;
		if (it->kind == RTB_F_LABEL) {
			short h = WrapHeight(it->label.p, it->label.n, width - 40, systemFont, 12, 160);
			itemNo[k] = DitlAdd(&dl, userItem + itemDisable, y, 20, y + h, width - 20, NULL, 0);
			y += h + 8;
		} else if (it->kind == RTB_F_FIELD) {
			labelNo[k] = DitlAdd(&dl, userItem + itemDisable, y + 1, 20, y + 17, 20 + labelW, NULL, 0);
			itemNo[k] = DitlAdd(&dl, editText, y, 20 + labelW + 13, y + 16, width - 23, it->def.p, it->def.n);
			if (!firstEdit) firstEdit = itemNo[k];
			y += 16 + 12;
		} else {
			PStrN(s, it->label.p, it->label.n);
			itemNo[k] = DitlAdd(&dl, ctrlItem + chkCtrl, y, 20, y + 18, width - 20, it->label.p, it->label.n);
			if (!firstCheck) firstCheck = itemNo[k];
			lastCheck = itemNo[k];
			y += 18 + 6;
		}
	}
	y += 10;
	{
		unsigned char *p = (unsigned char *)*dl.h + 2;
		for (k = 0; k < gR.nbuttons; k++) {
			short *rp = (short *)(p + 4);
			rp[0] = y; rp[2] = y + 20;
			p += 14 + p[13] + (p[13] & 1);
		}
	}
	d = MakeDialog(&dl, width, y + 20 + 14);
	if (!d) { ReplySend(RTB_E_MAC); return; }
	for (k = 0; k < gR.nitems; k++) {
		DItem *it = &gR.items[k];
		if (it->kind == RTB_F_LABEL)
			SetUserItem(d, itemNo[k], it->label.p, it->label.n, systemFont, 12);
		else if (it->kind == RTB_F_FIELD)
			SetUserItem(d, labelNo[k], it->label.p, it->label.n, systemFont, 12);
		else {
			short t;
			Handle h;
			Rect r;
			GetDialogItem(d, itemNo[k], &t, &h, &r);
			SetControlValue((ControlHandle)h, it->checked);
		}
	}
	if (firstEdit) SelectDialogItemText(d, firstEdit, 0, 32767);
	button = RunModal(d, firstCheck, lastCheck);
	if (button < 0) { DisposeDialog(d); ReplySend(gAbort); return; }
	ReplyU16(RTB_F_BUTTONIDX, button);
	for (k = 0; k < gR.nitems; k++) {
		DItem *it = &gR.items[k];
		short t;
		Handle h;
		Rect r;
		if (it->kind == RTB_F_LABEL) continue;
		GetDialogItem(d, itemNo[k], &t, &h, &r);
		if (it->kind == RTB_F_FIELD) {
			GetDialogItemText(h, s);
			ReplyField(RTB_F_VALUE, s + 1, s[0]);
		} else
			ReplyField(RTB_F_VALUE, GetControlValue((ControlHandle)h) ? "1" : "0", 1);
	}
	DisposeDialog(d);
	ReplySend(RTB_OK);
}

/* The shared folder's volume: ExtFS ("Unix"), 0 if not mounted */
static short ExtFSVolume(void)
{
	HParamBlockRec pb;
	short i;
	for (i = 1; i < 64; i++) {
		memset(&pb, 0, sizeof pb);
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb) != noErr) break;
		if (pb.volumeParam.ioVFSID == kExtFSID) return pb.volumeParam.ioVRefNum;
	}
	return 0;
}

/* Start Standard File in the shared folder, or in --dir inside it */
static void SetStartFolder(void)
{
	short vref = ExtFSVolume(), k;
	long dir = 2;			/* fsRtDirID */
	if (!vref) return;
	for (k = 0; k < gR.ncomps; k++) {
		CInfoPBRec pb;
		Str255 name;
		PStrN(name, gR.comps[k].p, gR.comps[k].n);
		memset(&pb, 0, sizeof pb);
		pb.dirInfo.ioNamePtr = name;
		pb.dirInfo.ioVRefNum = vref;
		pb.dirInfo.ioDrDirID = dir;
		pb.dirInfo.ioFDirIndex = 0;
		if (PBGetCatInfoSync(&pb) != noErr || !(pb.dirInfo.ioFlAttrib & 0x10)) break;
		dir = pb.dirInfo.ioDrDirID;
	}
	LMSetSFSaveDisk(-vref);
	LMSetCurDirStore(dir);
}

static void ReplyFile(const FSSpec *fs)
{
	HParamBlockRec vp;
	Str63 names[33];
	short n = 0, k;
	long dir = fs->parID;
	memset(&vp, 0, sizeof vp);
	vp.volumeParam.ioVRefNum = fs->vRefNum;
	if (PBHGetVInfoSync(&vp) == noErr)
		ReplyU16(RTB_F_FSID, (unsigned short)vp.volumeParam.ioVFSID);
	BlockMoveData(fs->name, names[n++], fs->name[0] + 1);
	while (dir != 1 && n < 33) {	/* 1: the root's parent */
		CInfoPBRec pb;
		memset(&pb, 0, sizeof pb);
		pb.dirInfo.ioNamePtr = names[n];
		pb.dirInfo.ioVRefNum = fs->vRefNum;
		pb.dirInfo.ioFDirIndex = -1;
		pb.dirInfo.ioDrDirID = dir;
		if (PBGetCatInfoSync(&pb) != noErr) break;
		n++;
		dir = pb.dirInfo.ioDrParID;
	}
	/* Did not reach the volume (more than 32 folders deep, or an error):
	   send no components rather than a path that starts in the middle,
	   which macbox would turn into a wrong but plausible Linux path.
	   macbox then answers "not in the shared folder". */
	if (dir != 1)
		return;
	for (k = n - 1; k >= 0; k--)
		ReplyField(RTB_F_COMP, names[k] + 1, names[k][0]);
}

static void File1(Boolean save)
{
	StandardFileReply reply;
	Point where;
	where.h = where.v = -1;
	SetStartFolder();
	{
		char line[60];
		sprintf(line, "request %lu: standard file", gR.id);
		Log(line);
	}
	memset(&reply, 0, sizeof reply);
	InitCursor();
	if (save) {
		Str255 prompt, name;
		PStrN(prompt, gR.text.p, gR.text.n);
		if (!gR.text.n) PStrN(prompt, (const unsigned char *)"Save as:", 8);
		PStrN(name, gR.name.p, gR.name.n > 31 ? 31 : gR.name.n);
		CustomPutFile(prompt, name, &reply, sfPutDialogID, where, NULL,
		              NewModalFilterYDUPP(FilterYD), NULL, NULL, NULL);
	} else {
		CustomGetFile(NULL, gR.ntypes ? gR.ntypes : -1, gR.types, &reply, sfGetDialogID, where,
		              NULL, NewModalFilterYDUPP(FilterYD), NULL, NULL, NULL);
	}
	if (gAbort) { ReplySend(gAbort); return; }
	ReplyU16(RTB_F_BUTTONIDX, reply.sfGood ? 0 : 1);
	if (reply.sfGood) ReplyFile(&reply.sfFile);
	ReplySend(RTB_OK);
}

/* Clipboard sync: we are in front now, so the application that was in
   front has exported its private scrap (macbox saw the PutScrap). Reading
   the scrap here makes macbox put pending Linux text into it; going back
   hands it to that application with its resume event. */
static void ClipSync(void)
{
	Handle h = NewHandle(0);
	long off = 0;
	if (h) {
		GetScrap(h, 'TEXT', &off);
		DisposeHandle(h);
	}
	ReplySend(RTB_OK);
}

/* ---------------------------------------------- documents for app Macs */

/* The Finder opened documents whose application has an app Mac
   (docs/app-macs.md section 6). macbox stopped the launch and handed us its
   Apple event, still flat: we post it to ourselves so that the Apple Event
   Manager unpacks it, and AEOpenDocs gets the documents. Those on the
   shared folder (the ExtFS volume) go back to macbox, which has the desktop
   open them in an app Mac; the others are on a disk only this Mac can open,
   so they open in the local copy of the application, which we launch
   ourselves (RTB_CS_PASS: macbox lets that launch through). */

#ifndef launchNoFileFlags
#define launchNoFileFlags 0x0800
#endif
#ifndef receiverIDisPSN
#define receiverIDisPSN 0x00008000
#endif
pascal OSErr RtbAECoerceDesc(const AEDesc *d, DescType t, AEDesc *out) M68K_INLINE(0x303C, 0x0603, 0xA816);

enum { kOpenAEMax = 7168, kOpenMax = 8 };
static Boolean gOpenPending;
static unsigned long gOpenId;
static long gOpenSince;
static FSSpec gOpenApp;
static unsigned char gOpenAE[kOpenAEMax];
static long gOpenAELen;
static unsigned long gOpenRefcon;

/* Launch the application of the pending request with launchAppParameters
   PARAMS (an AppParameters block), not diverted again */
static OSErr LaunchHere(Ptr params)
{
	LaunchParamBlockRec lp;
	memset(&lp, 0, sizeof lp);
	lp.launchBlockID = extendedBlock;
	lp.launchEPBLength = extendedBlockLen;
	lp.launchControlFlags = launchContinue | launchNoFileFlags;
	lp.launchAppSpec = &gOpenApp;
	lp.launchAppParameters = (AppParametersPtr)params;
	DrvSimple(RTB_CS_PASS, NULL, 0);
	return LaunchApplication(&lp);
}

/* All of the request's documents here: its own Apple event, as the Finder
   built it */
static OSErr LaunchHereAll(void)
{
	Ptr p = NewPtr(24 + gOpenAELen);
	OSErr err;
	if (!p) return memFullErr;
	memset(p, 0, 24);
	*(short *)p = kHighLevelEvent;
	*(long *)(p + 2) = 'aevt';
	*(long *)(p + 10) = 'odoc';
	*(long *)(p + 16) = gOpenRefcon;
	*(long *)(p + 20) = gOpenAELen;
	BlockMoveData(gOpenAE, p + 24, gOpenAELen);
	err = LaunchHere(p);
	DisposePtr(p);
	return err;
}

/* Some documents here: a new 'odoc' with them, coerced to launch
   parameters (Inside Macintosh: Interapplication Communication, "Launching
   applications with an Apple event") */
static OSErr LaunchHereSome(const FSSpec *specs, short n)
{
	AEDesc target = { typeNull, NULL }, list = { typeNull, NULL }, params = { typeNull, NULL };
	AppleEvent ev = { typeNull, NULL };
	ProcessSerialNumber me;
	OSErr err;
	short k;
	GetCurrentProcess(&me);
	err = AECreateDesc(typeProcessSerialNumber, &me, sizeof me, &target);
	if (!err) err = AECreateAppleEvent('aevt', 'odoc', &target, kAutoGenerateReturnID, kAnyTransactionID, &ev);
	if (!err) err = AECreateList(NULL, 0, false, &list);
	for (k = 0; !err && k < n; k++)
		err = AEPutPtr(&list, 0, typeFSS, &specs[k], sizeof(FSSpec));
	if (!err) err = AEPutParamDesc(&ev, keyDirectObject, &list);
	if (!err) err = RtbAECoerceDesc(&ev, 'appa', &params);	/* typeAppParameters */
	if (!err) {
		HLock(params.dataHandle);
		err = LaunchHere(*params.dataHandle);
		HUnlock(params.dataHandle);
	}
	AEDisposeDesc(&params);
	AEDisposeDesc(&list);
	AEDisposeDesc(&ev);
	AEDisposeDesc(&target);
	return err;
}

static void OpenDocs(void)
{
	EventRecord ev;
	ProcessSerialNumber me;
	OSErr err;
	char line[100];
	ReplyBegin(gR.id);
	if (gOpenPending || !gR.aedata || gR.aelen <= 0 || gR.aelen > kOpenAEMax || gR.name.n < 1 || gR.name.n > 63) {
		ReplySend(RTB_E_PROTO);
		return;
	}
	gOpenId = gR.id;
	gOpenApp.vRefNum = gR.appvref;
	gOpenApp.parID = (long)gR.appdir;
	gOpenApp.name[0] = (unsigned char)gR.name.n;	/* (1 to 63, checked above) */
	BlockMoveData(gR.name.p, gOpenApp.name + 1, gR.name.n);
	BlockMoveData(gR.aedata, gOpenAE, gR.aelen);
	gOpenAELen = gR.aelen;
	gOpenRefcon = gR.aerefcon;
	memset(&ev, 0, sizeof ev);
	ev.what = kHighLevelEvent;
	ev.message = 'aevt';
	ev.where.v = 0x6F64;		/* 'od' 'oc': the event ID */
	ev.where.h = 0x6F63;
	ev.when = TickCount();
	GetCurrentProcess(&me);
	err = PostHighLevelEvent(&ev, (Ptr)&me, (long)gOpenRefcon, (Ptr)gOpenAE, gOpenAELen, receiverIDisPSN);
	sprintf(line, "open documents: posted the Finder's event (%ld bytes): %d", gOpenAELen, err);
	Log(line);
	if (err != noErr) {
		/* cannot look inside: open them all here, as the Finder meant */
		err = LaunchHereAll();
		ReplyU16(RTB_F_LOCAL, 0xFFFF);
		ReplySend(err ? RTB_E_MAC : RTB_OK);
		return;
	}
	gOpenPending = true;
	gOpenSince = TickCount();
}

/* The event did not come back within 5 s: open everything here */
static void OpenDocsCheck(void)
{
	if (!gOpenPending || TickCount() - gOpenSince < 300) return;
	gOpenPending = false;
	Log("open documents: the event did not arrive; opening them here");
	LaunchHereAll();
	ReplyBegin(gOpenId);
	ReplyU16(RTB_F_LOCAL, 0xFFFF);
	ReplySend(RTB_E_MAC);
}

/* A document's Mac path, "Volume:Folder:File", if it is on the shared
   folder's volume (ExtFS); false otherwise */
static Boolean SharedPath(const FSSpec *fs, unsigned char *out, short *outLen, short max)
{
	HParamBlockRec vp;
	Str63 names[33];
	short n = 0, k, len = 0;
	long dir = fs->parID;
	memset(&vp, 0, sizeof vp);
	vp.volumeParam.ioVRefNum = fs->vRefNum;
	if (PBHGetVInfoSync(&vp) != noErr || vp.volumeParam.ioVFSID != kExtFSID) return false;
	BlockMoveData(fs->name, names[n++], fs->name[0] + 1);
	while (dir != 1 && n < 33) {
		CInfoPBRec pb;
		memset(&pb, 0, sizeof pb);
		pb.dirInfo.ioNamePtr = names[n];
		pb.dirInfo.ioVRefNum = fs->vRefNum;
		pb.dirInfo.ioFDirIndex = -1;
		pb.dirInfo.ioDrDirID = dir;
		if (PBGetCatInfoSync(&pb) != noErr) return false;
		n++;
		dir = pb.dirInfo.ioDrParID;
	}
	if (dir != 1) return false;
	for (k = n - 1; k >= 0; k--) {
		if (len + names[k][0] + 1 > max) return false;
		BlockMoveData(names[k] + 1, out + len, names[k][0]);
		len += names[k][0];
		if (k) out[len++] = ':';
	}
	*outLen = len;
	return true;
}

static pascal OSErr AEOpenDocs(const AppleEvent *e, AppleEvent *r, long refcon)
{
	AEDescList list = { typeNull, NULL };
	long count = 0, i;
	FSSpec local[kOpenMax];
	short nlocal = 0, nshared = 0;
	unsigned char path[1024];
	short plen;
	char line[100];
	(void)r; (void)refcon;
	if (!gOpenPending) return noErr;	/* (sent to us by someone else) */
	gOpenPending = false;
	ReplyBegin(gOpenId);
	if (AEGetParamDesc((AppleEvent *)e, keyDirectObject, typeAEList, &list) != noErr || AECountItems(&list, &count) != noErr ||
	    count < 1 || count > kOpenMax) {
		AEDisposeDesc(&list);
		LaunchHereAll();
		ReplyU16(RTB_F_LOCAL, 0xFFFF);
		ReplySend(RTB_E_MAC);
		return noErr;
	}
	for (i = 1; i <= count; i++) {
		FSSpec fs;
		AEKeyword kw;
		DescType type;
		Size size;
		if (AEGetNthPtr(&list, i, typeFSS, &kw, &type, &fs, sizeof fs, &size) != noErr) {
			/* Keep the original selection intact if a descriptor cannot
			   be decoded. Discard any partial routing reply. */
			AEDisposeDesc(&list);
			LaunchHereAll();
			ReplyBegin(gOpenId);
			ReplyU16(RTB_F_LOCAL, 0xFFFF);
			ReplySend(RTB_E_MAC);
			return noErr;
		}
		if (SharedPath(&fs, path, &plen, sizeof path)) {
			ReplyField(RTB_F_DOC, path, plen);
			nshared++;
		} else
			local[nlocal++] = fs;
	}
	AEDisposeDesc(&list);
	if (nlocal) {
		OSErr err = nshared ? LaunchHereSome(local, nlocal) : LaunchHereAll();
		sprintf(line, "open documents: %d here (launch: %d)", nlocal, err);
		Log(line);
	}
	sprintf(line, "open documents: %d of %ld on the shared folder", nshared, count);
	Log(line);
	ReplyU16(RTB_F_LOCAL, nlocal);
	ReplySend(RTB_OK);
	return noErr;
}

/* Return only file names. No access to Linux paths or preferences. */
static void Catalog(short vol, long parent, long system, unsigned char *path, int length, int depth, int *budget)
{
	if (depth > 12) return;
	for (short i = 1; *budget > 0; i++) {
		CInfoPBRec pb = {0};
		Str255 name;
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = vol;
		pb.hFileInfo.ioFDirIndex = i;
		pb.hFileInfo.ioDirID = parent;
		if (PBGetCatInfoSync(&pb)) break;
		--*budget;
		int n = length + 1 + name[0];
		if (n > 255 || (pb.hFileInfo.ioFlFndrInfo.fdFlags & 0x4000)) continue;
		path[length] = ':';
		BlockMoveData(name + 1, path + length + 1, name[0]);
		if (pb.hFileInfo.ioFlAttrib & 16) {
			if (pb.dirInfo.ioDrDirID != system)
				Catalog(vol, pb.dirInfo.ioDrDirID, system, path, n, depth+1, budget);
		} else if (pb.hFileInfo.ioFlFndrInfo.fdType == 'APPL') {
			ReplyField(RTB_F_VALUE, path, n);
		}
	}
}

/* Copy only a known application or its named document. The destination
   lives in the private Finder disk's overlay. Never replace user edits. */
static OSErr CopyFork(FSSpec *src, FSSpec *dst, Boolean resource, long size)
{
	if (!size) return noErr;
	if (size < 0 || size > 4L * 1024 * 1024) return paramErr;
	short in, out;
	OSErr err = resource ? FSpOpenRF(src, fsRdPerm, &in) : FSpOpenDF(src, fsRdPerm, &in);
	if (err) return err;
	err = resource ? FSpOpenRF(dst, fsWrPerm, &out) : FSpOpenDF(dst, fsWrPerm, &out);
	if (!err) {
		Ptr buf = NewPtr(8192);
		if (!buf) err = memFullErr;
		while (!err && size) {
			long want = size > 8192 ? 8192 : size, n = want;
			err = FSRead(in, &n, buf);
			if (!err && n == want) err = FSWrite(out, &n, buf);
			if (!err && n != want) err = ioErr;
			size -= want;
		}
		if (buf) DisposePtr(buf);
		if (FSClose(out) && !err) err = ioErr;
	}
	FSClose(in);
	return err;
}

static OSErr StageFile(FSSpec *src, FSSpec *dst, short vol, long parent, Boolean app)
{
	CInfoPBRec pb = {0};
	pb.hFileInfo.ioNamePtr = src->name;
	pb.hFileInfo.ioVRefNum = src->vRefNum;
	pb.hFileInfo.ioDirID = src->parID;
	OSErr err = PBGetCatInfoSync(&pb);
	if (err) return err;
	FInfo info = pb.hFileInfo.ioFlFndrInfo;
	if ((pb.hFileInfo.ioFlAttrib & 16) || (info.fdFlags & 0x8000) ||
	    (info.fdType == 'APPL') != app) return paramErr;
	err = FSMakeFSSpec(vol, parent, src->name, dst);
	if (!err) {
		FInfo existing;
		if (FSpGetFInfo(dst, &existing) || existing.fdType != info.fdType ||
		    existing.fdCreator != info.fdCreator || (existing.fdFlags & 0x8000)) return dupFNErr;
		return noErr;
	}
	if (err != fnfErr) return err;
	err = FSpCreate(dst, info.fdCreator, info.fdType, 0);
	if (err) return err;
	err = CopyFork(src, dst, false, pb.hFileInfo.ioFlLgLen);
	if (!err) err = CopyFork(src, dst, true, pb.hFileInfo.ioFlRLgLen);
	if (err) FSpDelete(dst);
	return err;
}

static OSErr StageLocal(FSSpec *spec, Boolean jot)
{
	if (spec->vRefNum != ExtFSVolume()) return noErr;
	short vol;
	long system;
	OSErr err = FindFolder(-32768, kSystemFolderType, false, &vol, &system);
	if (err) return err;
	CInfoPBRec folder = {0};
	Str31 name = "\pMacBox Applications";
	folder.hFileInfo.ioNamePtr = name;
	folder.hFileInfo.ioVRefNum = vol;
	folder.hFileInfo.ioDirID = 2;
	err = PBGetCatInfoSync(&folder);
	if (err == fnfErr) return noErr; /* Shared console or older disk */
	if (err || !(folder.hFileInfo.ioFlAttrib & 16)) return paramErr;
	long parent = folder.dirInfo.ioDrDirID;
	FSSpec local;
	if (jot) {
		FSSpec pad;
		err = FSMakeFSSpec(spec->vRefNum, spec->parID, (StringPtr)"\pDefault Pad", &pad);
		if (!err) err = StageFile(&pad, &local, vol, parent, false);
		if (err && err != fnfErr) return err;
	}
	err = StageFile(spec, &local, vol, parent, true);
	if (!err) {
		*spec = local;
		Log("Using private HFS application copy");
	}
	return err;
}

/* Match only surveyed builds (creator and resource fork length). Leave
   unknown applications and inconclusive probes to the application's UI. */
static Boolean LaunchBlocked(FSSpec *spec)
{
	enum { undefinedSelector = -5551 }; /* gestaltUndefSelectorErr */
	CInfoPBRec pb = {0};
	pb.hFileInfo.ioNamePtr = spec->name;
	pb.hFileInfo.ioVRefNum = spec->vRefNum;
	pb.hFileInfo.ioDirID = spec->parID;
	if (PBGetCatInfoSync(&pb) || (pb.hFileInfo.ioFlAttrib & 16) ||
	    pb.hFileInfo.ioFlFndrInfo.fdType != 'APPL') return false;

	OSType creator = pb.hFileInfo.ioFlFndrInfo.fdCreator;
	long size = pb.hFileInfo.ioFlRLgLen;
	long version, attr;
	const char *message;
	Boolean jot = creator == 0x556d8163UL && size == 60223;
	if (jot || (creator == 'pGGG' && size == 227287)) {
		if (!StageLocal(spec, jot)) return false;
		message = "Could not prepare the private HFS copy. Check disk space and file names.";
	} else if ((creator == 'rC#1' && size == 327390) || (creator == 'Ch%T' && size == 606272)) {
		Boolean coaster = creator == 'rC#1' && size == 327390;
		if (Gestalt('sysv', &version) || version >= 0x0800) return false;
		OSErr err = Gestalt('appr', &attr);
		if (!err && (attr & 1)) {
			if (!coaster) return false;
			err = Gestalt('apvr', &version);
			/* Appearance 1.0 has appr but no apvr selector. */
			if (!err && version >= 0x0101) return false;
		}
		if (err && err != undefinedSelector) return false;
		message = coaster ? "Coaster requires Appearance Manager 1.0.1 or Mac OS 8."
		                  : "CronoTask requires Appearance Manager or Mac OS 8.";
	} else if (creator == 'NTSL' && size == 443109) {
		/* NetScrawl 1.0 Read Me. otvr is a NumVersion starting with OT 1.1. */
		OSErr err = Gestalt('otvr', &version);
		if (err ? err != undefinedSelector : (unsigned long)version >= 0x01118000UL)
			return false;
		message = "NetScrawl requires Open Transport 1.1.1 or later with TCP/IP.";
	} else if ((creator == 'dPnt' && size == 802971) ||
	           (creator == 'ScrM' && size == 67060) ||
	           (creator == 'SCPL' && size == 599976)) {
		OSErr err = Gestalt('qtim', &version);
		if (err ? err != undefinedSelector : version != 0) return false;
		if (creator == 'SCPL') {
			Log("SoundApp: optional QuickTime features unavailable");
			return false;
		}
		message = creator == 'dPnt' ? "ImageViewer requires QuickTime."
		                            : "ScreenMovie requires QuickTime.";
	} else return false;

	Log(message);
	ReplyField(RTB_F_VALUE, message, strlen(message));
	ReplySend(RTB_E_MAC);
	return true;
}

/* ---------------------------------------------- shell of a private Mac */

/* A Finder-launched private Mac (macbox-local, docs/app-macs.md) can boot
   with this agent as its startup application instead of the Finder: a
   second copy of it in the System Folder, named in the boot blocks by
   macbox's "startupapp". Then there is no Finder to send launches to.
   The agent opens Startup Items as the Finder would, launches the
   requested application itself and quits once no other foreground
   application is left. macbox sees the startup application quit and ends
   the Mac (appmac_macbox.cpp). */

static Boolean gShell;		/* FinderName names this process */
static Boolean gLaunched;	/* something was launched: quit when it is gone */
static long gShellSince;
static short gShellGone;

static Boolean ShellCheck(void)
{
	ProcessSerialNumber me;
	ProcessInfoRec info;
	Str31 name;
	const unsigned char *finder = (const unsigned char *)0x2E0;	/* FinderName */
	memset(&info, 0, sizeof info);
	info.processInfoLength = sizeof info;
	info.processName = name;
	if (GetCurrentProcess(&me) || GetProcessInformation(&me, &info)) return false;
	return finder[0] && finder[0] <= 15 && EqualString(name, finder, false, true);
}

static OSErr LaunchDirect(FSSpec *spec, Boolean target)
{
	LaunchParamBlockRec lp;
	Boolean folder = false, alias = false;
	OSErr err = ResolveAliasFile(spec, true, &folder, &alias);
	if (!err && folder) err = paramErr;
	if (err) return err;
	memset(&lp, 0, sizeof lp);
	lp.launchBlockID = extendedBlock;
	lp.launchEPBLength = extendedBlockLen;
	lp.launchControlFlags = launchContinue | launchNoFileFlags;
	lp.launchAppSpec = spec;
	err = LaunchApplication(&lp);
	if (!err && target) gLaunched = true;
	return err;
}

/* The Finder opens every item of Startup Items after it starts. Only
   applications (and aliases of them) are opened here, never ourselves.
   They do not count as the launched application: a setup helper that
   quits before the application is launched does not end the Mac. */
static void ShellStartupItems(void)
{
	short vol;
	long dir;
	CInfoPBRec pb;
	Str63 name;
	short i;
	if (FindFolder(-32768, kStartupFolderType, false, &vol, &dir)) return;
	for (i = 1; i <= 64; i++) {
		FSSpec spec;
		memset(&pb, 0, sizeof pb);
		pb.hFileInfo.ioNamePtr = name;
		pb.hFileInfo.ioVRefNum = vol;
		pb.hFileInfo.ioDirID = dir;
		pb.hFileInfo.ioFDirIndex = i;
		if (PBGetCatInfoSync(&pb)) break;
		if (pb.hFileInfo.ioFlAttrib & 16) continue;		/* a folder */
		if (pb.hFileInfo.ioFlFndrInfo.fdCreator == 'LTBX') continue;
		if (FSMakeFSSpec(vol, dir, name, &spec)) continue;
		if (pb.hFileInfo.ioFlFndrInfo.fdType != 'APPL') {
			Boolean folder = false, alias = false;
			FInfo fi;
			if (!(pb.hFileInfo.ioFlFndrInfo.fdFlags & 0x8000) ||	/* kIsAlias */
			    ResolveAliasFile(&spec, true, &folder, &alias) || folder ||
			    FSpGetFInfo(&spec, &fi) || fi.fdType != 'APPL' || fi.fdCreator == 'LTBX') continue;
		}
		Log(LaunchDirect(&spec, false) ? "Startup item failed to launch" : "Startup item launched");
	}
}

/* Any other process that is not background-only? */
static Boolean ShellOthers(void)
{
	ProcessSerialNumber psn;
	ProcessInfoRec info;
	psn.highLongOfPSN = 0;
	psn.lowLongOfPSN = kNoProcess;
	while (GetNextProcess(&psn) == noErr) {
		if (IsMe(&psn)) continue;
		memset(&info, 0, sizeof info);
		info.processInfoLength = sizeof info;
		if (GetProcessInformation(&psn, &info) == noErr && !(info.processMode & modeOnlyBackground))
			return true;
	}
	return false;
}

/* The Mac's work is done: shut it down as the Finder's Shut Down does, so
   that System 7 writes and unmounts its volumes (an installer's files, a
   saved document) before macbox ends. Flush them first in case the
   shutdown does not finish. Called from an application, ShutDwnPower
   returns: the Process Manager sends every application, this one too, a
   quit event and shuts down once they have quit. Without that event in
   30 seconds, just quit (macbox then ends the Mac, section 1 of
   docs/app-macs.md). */
static long gShutdownSince;

static void ShellShutDown(void)
{
	short i;
	for (i = 1; i <= 32; i++) {
		HParamBlockRec pb;
		memset(&pb, 0, sizeof pb);
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb)) break;
		FlushVol(NULL, pb.volumeParam.ioVRefNum);
	}
	Log("Shell: shutting the Mac down");
	gShutdownSince = TickCount();
	ShutDwnPower();
}

/* From the event loop: shut down when the launched applications are gone,
   or when nothing was asked of this Mac for two minutes */
static void ShellCheckDone(void)
{
	if (!gShell || gDone) return;
	if (gShutdownSince) {
		if (TickCount() - gShutdownSince > 30L * 60) {
			Log("Shell: no quit event after the shutdown request; quitting");
			gDone = true;
		}
		return;
	}
	if (!gLaunched) {
		if (TickCount() - gShellSince > 120L * 60) {
			Log("Shell: nothing launched in 2 minutes");
			ShellShutDown();
		}
		return;
	}
	if (ShellOthers()) { gShellGone = 0; return; }
	if (++gShellGone >= 2) {
		Log("Shell: the application quit");
		ShellShutDown();
	}
}

static void Serve(long len)
{
	if (!ParseRequest(len)) return;
	if (gR.type == RTB_T_CANCEL) return;	/* for a request already answered */
	gAbort = 0;
	gNextPoll = 0;
	gDeadline = gR.timeout ? TickCount() + (long)(gR.timeout > 86400 ? 86400 : gR.timeout) * 60 : 0;
	memset(gUText, 0, sizeof gUText);
	ReplyBegin(gR.id);
	if (gR.type == RTB_T_CATALOG) {
		short vol;
		long system;
		int budget = 4096;
		HParamBlockRec pb = {0};
		Str255 path = {0};
		if (FindFolder(-32768, kSystemFolderType, false, &vol, &system)) { ReplySend(RTB_E_MAC); return; }
		pb.volumeParam.ioVRefNum = vol;
		pb.volumeParam.ioNamePtr = path;
		pb.volumeParam.ioVolIndex = 0; /* Query by volume reference, returning its name. */
		if (PBHGetVInfoSync(&pb)) { ReplySend(RTB_E_MAC); return; }
		Catalog(vol, 2, system, path+1, path[0], 0, &budget);
		ReplySend(RTB_OK);
		return;
	}
	if (gR.type == RTB_T_APPLE || gR.type == RTB_T_PANEL || gR.type == RTB_T_LAUNCH) {
		Boolean launch = gR.type == RTB_T_LAUNCH;
		Boolean panel = gR.type == RTB_T_PANEL;
		/* Restrict the request to a single item in the requested system
		 * folder. The agent's menus may be inactive in the background. */
		short vol;
		long parent;
		FSSpec spec;
		Str255 name;
		if (!gR.name.n || gR.name.n > (launch ? 255 : 31) ||
		    (launch ? (!memchr(gR.name.p, ':', gR.name.n) || gR.name.p[0] == ':') :
		              memchr(gR.name.p, ':', gR.name.n) != NULL) ||
		    memchr(gR.name.p, 0, gR.name.n)) {
			ReplySend(RTB_E_PROTO);
			return;
		}
		PStrN(name, gR.name.p, gR.name.n);
		vol = 0;
		parent = 0;
		if ((!launch && FindFolder(-32768 /* kOnSystemDisk */, panel ? kControlPanelFolderType : kAppleMenuFolderType,
		               false, &vol, &parent)) ||
		    FSMakeFSSpec(vol, parent, name, &spec)) {
			Log(launch ? "Mac path not found" : panel ? "Control panel not found" : "Apple menu item not found");
			ReplySend(RTB_E_PROTO);
			return;
		}
		if (launch && LaunchBlocked(&spec)) return;
		if (launch && gShell) {
			OSErr err = LaunchDirect(&spec, true);
			Log(err ? "Shell: launch failed" : "Shell: application launched");
			ReplySend(err ? RTB_E_MAC : RTB_OK);
			return;
		}
		/* Let the Finder resolve aliases, folders and desk accessories.
		 * OpenDeskAcc alone only works from an active application's menu. */
		OSType finder = 'MACS';
		AEDesc target = { typeNull, NULL }, list = { typeNull, NULL };
		AppleEvent ev = { typeNull, NULL }, reply = { typeNull, NULL };
		OSErr err = AECreateDesc(typeApplSignature, &finder, sizeof finder, &target);
		if (!err) err = AECreateAppleEvent('aevt', 'odoc', &target, kAutoGenerateReturnID,
		                                   kAnyTransactionID, &ev);
		if (!err) err = AECreateList(NULL, 0, false, &list);
		if (!err) err = AEPutPtr(&list, 0, typeFSS, &spec, sizeof spec);
		if (!err) err = AEPutParamDesc(&ev, keyDirectObject, &list);
		if (!err) {
			HandToFinder();
			err = AESend(&ev, &reply, kAENoReply | kAECanInteract, kAENormalPriority,
			             kAEDefaultTimeout, NULL, NULL);
		}
		AEDisposeDesc(&reply);
		AEDisposeDesc(&ev);
		AEDisposeDesc(&list);
		AEDisposeDesc(&target);
		Log(err ? "Finder event failed" : launch ? "Launch event sent to Finder" : panel ? "Control panel event sent to Finder" : "Apple menu event sent to Finder");
		ReplySend(err ? RTB_E_PROTO : RTB_OK);
		return;
	}
	if (gR.type == RTB_T_OPEN_DOCS) {	/* no UI: stays in the background */
		OpenDocs();
		return;
	}
	ComeForward();
	switch (gR.type) {
	case RTB_T_ALERT: if (gR.nbuttons) Alert1(); else ReplySend(RTB_E_PROTO); break;
	case RTB_T_ASK: if (gR.nbuttons) Ask(); else ReplySend(RTB_E_PROTO); break;
	case RTB_T_DIALOG: if (gR.nbuttons) Dialog1(); else ReplySend(RTB_E_PROTO); break;
	case RTB_T_FILE_OPEN: File1(false); break;
	case RTB_T_FILE_SAVE: File1(true); break;
	case RTB_T_CLIP_SYNC: ClipSync(); break;
	default: ReplySend(RTB_E_TYPE); break;
	}
}

/* Requests waiting? Serve them all, then give the front back */
static void Poll(void)
{
	long n;
	Boolean served = false;
	if (!gDriverOK) return;
	while ((n = DrvNext(gReq, sizeof gReq, false)) >= RTB_HDR) {
		Serve(n);
		served = true;
	}
	if (served) GoBack();
}

/* ------------------------------------------------------------ app */

static void About(void)
{
	static const char msg[] = "Linux Toolbox 1.0";
	static const char info[] = "Shows alerts, prompts and file dialogs for Linux programs "
		"(macalert, macask, macdialog, macfile) and shares the clipboard with Linux "
		"(maccopy, macpaste). Part of Copland OS; see docs/remote-toolbox.md.";
	static const char ok[] = "OK";
	memset(&gR, 0, sizeof gR);
	gR.text.p = (const unsigned char *)msg; gR.text.n = sizeof msg - 1;
	gR.info.p = (const unsigned char *)info; gR.info.n = sizeof info - 1;
	gR.buttons[0].p = (const unsigned char *)ok; gR.buttons[0].n = 2;
	gR.nbuttons = 1;
	gR.cancel = 0;
	gR.icon = RTB_ICON_NOTE;
	gAbort = 0;
	gDeadline = 0;
	gNextPoll = 0x7FFFFFFF;		/* no cancel polling: not a Linux request */
	memset(gUText, 0, sizeof gUText);
	ReplyBegin(0);
	gOutLen = 0;
	{
		/* Alert1 replies through ReplySend; keep it from reaching macbox */
		Boolean ok = gDriverOK;
		gDriverOK = false;
		Alert1();
		gDriverOK = ok;
	}
}

static void DoMenu(long mr)
{
	short menu = mr >> 16, item = mr & 0xFFFF;
	if (menu == mApple) {
		if (item == 1) About();
		else {
			Str255 name;
			GetMenuItemText(GetMenuHandle(mApple), item, name);
			OpenDeskAcc(name);
		}
	} else if (menu == mFile && item == 1)
		gDone = true;
	HiliteMenu(0);
}

static void DoEvent(EventRecord *ev)
{
	WindowPtr w;
	switch (ev->what) {
	case mouseDown:
		switch (FindWindow(ev->where, &w)) {
		case inMenuBar: DoMenu(MenuSelect(ev->where)); break;
		case inSysWindow: SystemClick(ev, w); break;
		}
		break;
	case keyDown:
		if (ev->modifiers & cmdKey) DoMenu(MenuKey(ev->message & charCodeMask));
		break;
	case osEvt:
		if (((ev->message >> 24) & 0xFF) == suspendResumeMessage)
			FrontEvent(ev);
		break;
	case kHighLevelEvent:
		AEProcessAppleEvent(ev);
		break;
	}
}

static pascal OSErr AEQuit(const AppleEvent *e, AppleEvent *r, long refcon) { gDone = true; return noErr; }
static pascal OSErr AENoOp(const AppleEvent *e, AppleEvent *r, long refcon) { return noErr; }

static void InstallAEHandlers(void)
{
	long resp;
	if (Gestalt('evnt', &resp) != noErr) return;
	AEInstallEventHandler('aevt', 'oapp', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AENoOp), 0, false);
	AEInstallEventHandler('aevt', 'rapp', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AENoOp), 0, false);
	AEInstallEventHandler('aevt', 'odoc', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AEOpenDocs), 0, false);
	AEInstallEventHandler('aevt', 'pdoc', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AENoOp), 0, false);
	AEInstallEventHandler('aevt', 'quit', NewAEEventHandlerUPP((AEEventHandlerProcPtr)AEQuit), 0, false);
}

static void EnsureStack(long bytes)	/* tools/terminal/main.c */
{
	Ptr limit = LMGetCurStackBase() - bytes;
	if (limit < LMGetApplLimit()) SetApplLimit(limit);
}

int main(void)
{
	OSErr err;

	/* macbox's host code runs on this stack while it serves a driver call */
	EnsureStack(48L * 1024L);
	MaxApplZone();
	MoreMasters();
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(NULL);
	InitCursor();
	FlushEvents(everyEvent, 0);
	GetStdFilterProc(&gStdFilter);

	{
		MenuHandle apple = GetMenu(mApple);
		AppendResMenu(apple, 'DRVR');
		InsertMenu(apple, 0);
		InsertMenu(GetMenu(mFile), 0);
		DrawMenuBar();
	}
	InstallAEHandlers();

	err = DrvOpen();
	if (err != noErr) {
		/* not under macbox: say so once, then quit */
		static const char m[] = "Linux Toolbox only works on Copland OS, where Mac OS runs inside macbox.";
		static const char ok[] = "OK";
		memset(&gR, 0, sizeof gR);
		gR.text.p = (const unsigned char *)m; gR.text.n = sizeof m - 1;
		gR.buttons[0].p = (const unsigned char *)ok; gR.buttons[0].n = 2;
		gR.nbuttons = 1;
		gR.icon = RTB_ICON_CAUTION;
		gNextPoll = 0x7FFFFFFF;
		Alert1();
		return 0;
	}
	gDriverOK = true;
	DrvSimple(RTB_CS_REGISTER, NULL, 0);
	Log("Linux Toolbox 1.0 started");

	gShell = ShellCheck();
	if (gShell) {
		Log("Shell: startup application (no Finder)");
		gShellSince = TickCount();
		ShellStartupItems();
	}
	/* launched from Startup Items, we may be in front: give it to the Finder */
	else {
		ProcessSerialNumber front;
		if (RtbGetFrontProcess(&front) == noErr && IsMe(&front)) HandToFinder();
	}

	while (!gDone) {
		EventRecord ev;
		/* 4 polls a second in the background is plenty and costs almost nothing */
		if (WaitNextEvent(everyEvent, &ev, gInFront ? 6 : 15, NULL))
			DoEvent(&ev);
		Poll();
		OpenDocsCheck();
		ShellCheckDone();
	}
	DrvSimple(RTB_CS_GOODBYE, NULL, 0);
	return 0;
}
