/*
 * pdef_dlg.c - PDF Printer, PDEF 4: PrintDefault, PrStlDialog,
 * PrJobDialog, PrStlInit, PrJobInit, PrDlgMain, PrValidate, PrJobMerge.
 *
 * The dialogs follow the Printing Manager's protocol so applications can
 * add their own items: PrStlInit/PrJobInit make a TPrDlg (DLOG -8192 Page
 * Setup, -8191 Print, both invisible), PrDlgMain calls the init routine,
 * shows the dialog and runs ModalDialog with pFltrProc, handing every item
 * to pItemProc until fDone. Our pItemProc and pFltrProc live in this code
 * resource, which is locked from the init call to the end of PrDlgMain.
 */
#include "pdef.h"

/* Page Setup items */
enum { sOK = 1, sCancel = 2, sLetter = 5, sA4 = 6, sPortrait = 8, sLandscape = 9 };
/* Print items */
enum { jOK = 1, jCancel = 2, jAll = 5, jFrom = 6, jFromText = 7, jToText = 9 };

static Handle item_handle(DialogPtr d, short item)
{
	short type;
	Handle h;
	Rect r;
	GetDialogItem(d, item, &type, &h, &r);
	return h;
}

static void set_radio(DialogPtr d, short first, short last, short on)
{
	short i;
	for (i = first; i <= last; i++)
		SetControlValue((ControlHandle)item_handle(d, i), i == on);
}

static short get_radio(DialogPtr d, short first, short last)
{
	short i;
	for (i = first; i <= last; i++)
		if (GetControlValue((ControlHandle)item_handle(d, i))) return i;
	return first;
}

/* A page number from an edit field: digits only, 1..9999, else 0 */
static short field_number(DialogPtr d, short item)
{
	Str255 s;
	long v = 0;
	short i;
	GetDialogItemText(item_handle(d, item), s);
	if (!s[0]) return 0;
	for (i = 1; i <= s[0]; i++) {
		if (s[i] == ' ') continue;
		if (s[i] < '0' || s[i] > '9') return 0;
		v = v * 10 + (s[i] - '0');
		if (v > iPrPgMax) return 0;
	}
	return (short)v;
}

static void set_number(DialogPtr d, short item, short n)
{
	Str255 s;
	s[0] = 0;
	if (n > 0 && n < iPrPgMax) NumToString(n, s);
	SetDialogItemText(item_handle(d, item), s);
}

pascal void PdfStlItem(DialogPtr dp, short item)
{
	TPPrDlg d = (TPPrDlg)dp;
	switch (item) {
		case sOK: {
			TPPrint p = *d->hPrintUsr;
			p->printX[PDF_X_PAPER] = get_radio(dp, sLetter, sA4) == sA4 ? kPaperA4 : kPaperLetter;
			p->printX[PDF_X_LAND] = get_radio(dp, sPortrait, sLandscape) == sLandscape;
			pdf_validate(d->hPrintUsr);
			d->fDoIt = true;
			d->fDone = true;
			break;
		}
		case sCancel:
			d->fDoIt = false;
			d->fDone = true;
			break;
		case sLetter: case sA4:
			set_radio(dp, sLetter, sA4, item);
			break;
		case sPortrait: case sLandscape:
			set_radio(dp, sPortrait, sLandscape, item);
			break;
	}
}

pascal void PdfJobItem(DialogPtr dp, short item)
{
	TPPrDlg d = (TPPrDlg)dp;
	switch (item) {
		case jOK: {
			TPPrint p = *d->hPrintUsr;
			short first = iPrPgFst, last = iPrPgMax;
			if (get_radio(dp, jAll, jFrom) == jFrom) {
				short a = field_number(dp, jFromText), b = field_number(dp, jToText);
				first = a ? a : iPrPgFst;
				last = b ? b : iPrPgMax;
				if (last < first) {			/* say which field is wrong, keep the dialog */
					SysBeep(10);
					SelectDialogItemText(dp, jToText, 0, 32767);
					return;
				}
			}
			p->prJob.iFstPage = first;
			p->prJob.iLstPage = last;
			p->prJob.iCopies = 1;
			p->prJob.fFromUsr = true;
			p->prJob.bJDocLoop = bDraftLoop;
			p->prJob.pFileName = NULL;
			d->fDoIt = true;
			d->fDone = true;
			break;
		}
		case jCancel:
			d->fDoIt = false;
			d->fDone = true;
			break;
		case jAll:
			set_radio(dp, jAll, jFrom, jAll);
			break;
		case jFrom:
			set_radio(dp, jAll, jFrom, jFrom);
			SelectDialogItemText(dp, jFromText, 0, 32767);
			break;
		case jFromText: case jToText:
			set_radio(dp, jAll, jFrom, jFrom);	/* typing a number chooses the range */
			break;
	}
}

/* The standard filter (Return/Enter = OK, Esc/Command-period = Cancel,
   the default button's outline), with OK and Cancel as items 1 and 2 */
pascal Boolean PdfFilter(DialogPtr dp, EventRecord *e, short *item)
{
	ProcPtr std = NULL;
	if (GetStdFilterProc(&std) == noErr && std)
		return ((PFilterProcPtr)std)(dp, e, item);
	return false;
}

static TPPrDlg make_dialog(THPrint h, short id, PItemProcPtr itemProc)
{
	TPPrDlg d;
	short saved;
	Handle self = pdf_home();
	pdf_validate(h);
	d = (TPPrDlg)NewPtrClear(sizeof(TPrDlg));
	if (!d) { LMSetPrintErr(memFullErr); return NULL; }
	pdf_use_file(&saved);
	if (!GetNewDialog(id, d, (WindowPtr)-1)) {
		UseResFile(saved);
		DisposePtr((Ptr)d);
		LMSetPrintErr(resNotFound);
		return NULL;
	}
	UseResFile(saved);
	if (self) { HNoPurge(self); HLock(self); }	/* pItemProc and pFltrProc point in here */
	d->pFltrProc = (ModalFilterUPP)PdfFilter;
	d->pItemProc = (UserItemUPP)itemProc;
	d->hPrintUsr = h;
	d->fDoIt = false;
	d->fDone = false;
	SetDialogDefaultItem((DialogPtr)d, 1);
	SetDialogCancelItem((DialogPtr)d, 2);
	return d;
}

pascal TPPrDlg PdfStlInit(THPrint h)
{
	TPPrDlg d = make_dialog(h, kStlDlgID, PdfStlItem);
	if (!d) return NULL;
	set_radio((DialogPtr)d, sLetter, sA4, (*h)->printX[PDF_X_PAPER] == kPaperA4 ? sA4 : sLetter);
	set_radio((DialogPtr)d, sPortrait, sLandscape, (*h)->printX[PDF_X_LAND] ? sLandscape : sPortrait);
	return d;
}

pascal TPPrDlg PdfJobInit(THPrint h)
{
	TPPrDlg d = make_dialog(h, kJobDlgID, PdfJobItem);
	short first, last;
	if (!d) return NULL;
	first = (*h)->prJob.iFstPage;
	last = (*h)->prJob.iLstPage;
	if (first > iPrPgFst || (last > 0 && last < iPrPgMax)) {
		set_radio((DialogPtr)d, jAll, jFrom, jFrom);
		set_number((DialogPtr)d, jFromText, first);
		set_number((DialogPtr)d, jToText, last);
	} else
		set_radio((DialogPtr)d, jAll, jFrom, jAll);
	SelectDialogItemText((DialogPtr)d, jFromText, 0, 32767);
	return d;
}

pascal Boolean PdfDlgMain(THPrint h, PDlgInitProcPtr init)
{
	TPPrDlg d;
	Boolean ok;
	Handle self;
	GrafPtr savePort;
	if (!init) return false;
	GetPort(&savePort);
	d = init(h);
	if (!d) return false;
	ShowWindow((WindowPtr)d);
	SelectWindow((WindowPtr)d);
	SetPort((GrafPtr)d);
	InitCursor();
	do {
		short item = 0;
		ModalDialog((ModalFilterUPP)d->pFltrProc, &item);
		if (d->pItemProc) d->pItemProc((DialogPtr)d, item);
		else if (item == 1 || item == 2) { d->fDoIt = item == 1; d->fDone = true; }
	} while (!d->fDone);
	ok = d->fDoIt;
	CloseDialog((DialogPtr)d);				/* (d is our block: GetNewDialog was given it) */
	DisposePtr((Ptr)d);
	SetPort(savePort);
	if (ok) pdf_validate(h);
	self = pdf_home();
	if (self) HUnlock(self);
	return ok;
}

pascal void PdfPrintDefault(THPrint h)
{
	pdf_default(h);
}

pascal Boolean PdfStlDialog(THPrint h)
{
	return PdfDlgMain(h, PdfStlInit);
}

pascal Boolean PdfJobDialog(THPrint h)
{
	return PdfDlgMain(h, PdfJobInit);
}

pascal Boolean PdfValidate(THPrint h)
{
	return pdf_validate(h);
}

/* The job of one record into another (an application's Print for several
   documents with one dialog) */
pascal void PdfJobMerge(THPrint src, THPrint dst)
{
	if (!src || !dst || !*src || !*dst) return;
	pdf_validate(src);
	pdf_validate(dst);
	(*dst)->prJob = (*src)->prJob;
	pdf_validate(dst);
}
