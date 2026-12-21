/*
 * pdef_doc.c - PDF Printer, PDEF 0 (draft loop; PDEF 1, the spool loop,
 * is the same code): PrOpenDoc, PrCloseDoc, PrOpenPage, PrClosePage.
 *
 * Each page is recorded with OpenPicture on the printing port and, at
 * PrClosePage, handed to macbox's .LinuxPrint driver, which sends it to
 * the Linux print service; PrOpenDoc and PrCloseDoc start and end the job
 * there (docs/pdf-printer.md). The port draws nowhere: its pixel map's
 * bounds lie outside the page, so QuickDraw records every call into the
 * picture but clips all drawing away, while visRgn stays the whole paper
 * (applications cull against it).
 */
#include "pdef.h"

#define ROM85 (*(short *)0x028E)
#define HAS_COLOR_QD ((ROM85 & 0x4000) == 0)

static PdfDoc *doc_of(TPPrPort port)
{
	PdfDoc *d = port ? (PdfDoc *)port->spare[0] : NULL;
	return d && d->sig == 'CPDF' ? d : NULL;
}

static void fail(PdfDoc *d, OSErr e)
{
	if (!d->err) d->err = e;
	if (!d->alerted) {
		d->alerted = true;
		pdf_alert(d->refNum, e);
	}
	LMSetPrintErr(iPrAbort);			/* the application stops quietly */
}

/* Copies a Pascal string into a NUL-terminated field of N bytes */
static void field(char *out, short n, const unsigned char *s)
{
	short len = s ? s[0] : 0, i;
	if (len > n - 1) len = n - 1;
	for (i = 0; i < len; i++) out[i] = s[1 + i];
	for (; i < n; i++) out[i] = 0;
}

pascal TPPrPort PdfOpenDoc(THPrint hPrint, TPPrPort port, Ptr pIOBuf)
{
	PdfDoc *d;
	Boolean own = false;
	short w, h;
	(void)pIOBuf;
	LMSetPrintErr(noErr);
	pdf_validate(hPrint);
	if (!port) {
		port = (TPPrPort)NewPtrClear(sizeof(TPrPort));
		if (!port) { LMSetPrintErr(memFullErr); return NULL; }
		own = true;
	}
	d = (PdfDoc *)NewPtrClear(sizeof(PdfDoc));
	if (!d) {
		if (own) DisposePtr((Ptr)port);
		LMSetPrintErr(memFullErr);
		return NULL;
	}
	d->sig = 'CPDF';
	d->ownPort = own;
	port->fOurPtr = own;
	port->fOurBits = true;
	port->spare[0] = (long)d;

	/* the port: the paper in its own coordinates, drawing nowhere */
	d->color = HAS_COLOR_QD;
	if (d->color) OpenCPort((CGrafPtr)&port->gPort);
	else OpenPort(&port->gPort);
	d->paper = (*hPrint)->rPaper;
	d->nullBits = NewPtrClear(64);
	if (d->color) {
		PixMapHandle pm = ((CGrafPtr)&port->gPort)->portPixMap;
		(*pm)->baseAddr = d->nullBits;
		SetRect(&(*pm)->bounds, -32000, -32000, -31999, -31999);
	} else {
		port->gPort.portBits.baseAddr = d->nullBits;
		port->gPort.portBits.rowBytes = 2;
		SetRect(&port->gPort.portBits.bounds, -32000, -32000, -31999, -31999);
	}
	port->gPort.portRect = d->paper;
	RectRgn(port->gPort.visRgn, &d->paper);
	ClipRect(&d->paper);

	d->first = (*hPrint)->prJob.iFstPage;
	d->last = (*hPrint)->prJob.iLstPage;
	(*hPrint)->prJob.iFstPage = iPrPgFst;	/* the driver skips pages, not the application */
	(*hPrint)->prJob.iLstPage = iPrPgMax;

	d->refNum = pdf_open_bridge();
	if (!d->refNum) {
		fail(d, PRN_E_NOSERVICE);
		return port;
	}
	{
		struct {
			long kind, pages; long w, h;
			char name[64], app[32], printer[32];
		} job;
		Str255 title;
		WindowPtr fw = FrontWindow();
		pdf_page_size(hPrint, &w, &h);
		job.kind = 1;
		job.pages = d->last < iPrPgMax ? d->last - d->first + 1 : 0;
		job.w = w;
		job.h = h;
		title[0] = 0;
		if (fw) GetWTitle(fw, title);
		field(job.name, sizeof job.name, title[0] ? title : LMGetCurApName());
		field(job.app, sizeof job.app, LMGetCurApName());
		field(job.printer, sizeof job.printer, NULL);
		{
			OSErr e = pdf_control(d->refNum, PRN_CS_JOB, (long)&job, sizeof job, NULL);
			if (e) fail(d, e);
			else d->jobOpen = true;
		}
	}
	SetPort(&port->gPort);
	return port;
}

pascal void PdfOpenPage(TPPrPort port, Rect *pPageFrame)
{
	PdfDoc *d = doc_of(port);
	Rect frame;
	if (!d) { LMSetPrintErr(iPrAbort); return; }
	SetPort(&port->gPort);
	d->page++;
	frame = pPageFrame ? *pPageFrame : d->paper;
	ClipRect(&d->paper);
	d->pic = OpenPicture(&frame);		/* (also hides the pen until ClosePicture) */
	ClipRect(&d->paper);
}

pascal void PdfClosePage(TPPrPort port)
{
	PdfDoc *d = doc_of(port);
	PicHandle pic;
	if (!d || !d->pic) return;
	pic = d->pic;
	d->pic = NULL;
	ClosePicture();
	if (d->jobOpen && !d->err && d->page >= d->first && d->page <= d->last) {
		long len = GetHandleSize((Handle)pic);
		if (QDError() != noErr || len < 10 || EmptyRect(&(*pic)->picFrame)) {
			fail(d, QDError() ? QDError() : memFullErr);
		} else {
			OSErr e;
			HLock((Handle)pic);
			e = pdf_control(d->refNum, PRN_CS_PAGE, (long)*pic, len, NULL);
			HUnlock((Handle)pic);
			if (e) fail(d, e);
			else d->sent++;
		}
	}
	KillPicture(pic);
}

pascal void PdfCloseDoc(TPPrPort port)
{
	PdfDoc *d = doc_of(port);
	if (!d) return;
	if (d->pic) PdfClosePage(port);
	if (d->jobOpen) {
		if (d->err || LMGetPrintErr() != noErr || !d->sent) {
			pdf_control(d->refNum, PRN_CS_ABORT, 0, 0, NULL);
		} else {
			long out[2];
			OSErr e = pdf_control(d->refNum, PRN_CS_END, 0, 0, out);
			if (e) fail(d, e);
		}
		d->jobOpen = false;
	}
	{
		GrafPtr cur;
		GetPort(&cur);
		if (cur == &port->gPort) {			/* never leave thePort on a closed port */
			GrafPtr wm;
			GetWMgrPort(&wm);
			SetPort(wm);
		}
	}
	if (d->color) CloseCPort((CGrafPtr)&port->gPort);
	else ClosePort(&port->gPort);
	if (d->nullBits) DisposePtr(d->nullBits);
	port->spare[0] = 0;
	{
		Boolean own = d->ownPort;
		d->sig = 0;
		DisposePtr((Ptr)d);
		if (own) DisposePtr((Ptr)port);
	}
}
