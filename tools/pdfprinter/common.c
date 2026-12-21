/*
 * common.c - PDF Printer: the print record and the bridge to macbox,
 * linked into each PDEF (docs/pdf-printer.md).
 */
#include "pdef.h"

extern char pdef_start[];			/* entry.S: the first byte of this PDEF */

void *memset(void *d, int c, unsigned long n)
{
	unsigned char *p = d;
	while (n--) *p++ = (unsigned char)c;
	return d;
}

void *memcpy(void *d, const void *s, unsigned long n)
{
	unsigned char *p = d;
	const unsigned char *q = s;
	while (n--) *p++ = *q++;
	return d;
}

/* Paper sizes in points, portrait */
static void paper_points(short paper, short *w, short *h)
{
	if (paper == kPaperA4) { *w = 595; *h = 842; }
	else { *w = 612; *h = 792; }
}

/* Page width and height in points as the job sees them (landscape swapped) */
void pdf_page_size(THPrint h, short *w, short *hgt)
{
	TPPrint p = *h;
	short pw, ph;
	paper_points(p->printX[PDF_X_PAPER], &pw, &ph);
	if (p->printX[PDF_X_LAND]) { *w = ph; *hgt = pw; }
	else { *w = pw; *hgt = ph; }
}

/* Fills the derived fields from paper and orientation: 72 dpi, the
   imageable area PDF_MARGIN inside the paper, rPage at (0,0). */
static void derive(TPPrint p)
{
	short w, h, pw, ph;
	paper_points(p->printX[PDF_X_PAPER], &pw, &ph);
	if (p->printX[PDF_X_LAND]) { w = ph; h = pw; } else { w = pw; h = ph; }
	p->iPrVersion = PDF_VERSION;
	p->prInfo.iDev = PDF_WDEV;
	p->prInfo.iVRes = 72;
	p->prInfo.iHRes = 72;
	SetRect(&p->prInfo.rPage, 0, 0, w - 2 * PDF_MARGIN, h - 2 * PDF_MARGIN);
	SetRect(&p->rPaper, -PDF_MARGIN, -PDF_MARGIN, w - PDF_MARGIN, h - PDF_MARGIN);
	p->prStl.wDev = PDF_WDEV;
	p->prStl.iPageV = (short)((long)ph * 120 / 72);	/* 1/120 inch, portrait */
	p->prStl.iPageH = (short)((long)pw * 120 / 72);
	p->prStl.bPort = 0;
	p->prStl.feed = 0;							/* feedCut: single sheets */
	p->prInfoPT = p->prInfo;
	p->prXInfo.iRowBytes = (w + 15) / 16 * 2;
	p->prXInfo.iBandV = h;
	p->prXInfo.iBandH = w;
	p->prXInfo.iDevBytes = 0;
	p->prXInfo.iBands = 1;
	p->prXInfo.bPatScale = 0;
	p->prXInfo.bULThick = 1;
	p->prXInfo.bULOffset = 1;
	p->prXInfo.bULShadow = 1;
	p->prXInfo.scan = 0;							/* scanTB */
	p->prXInfo.bXInfoX = 0;
	p->prJob.bJDocLoop = bDraftLoop;				/* no spool file: no PrPicFile */
	if (p->prJob.iCopies < 1) p->prJob.iCopies = 1;
	if (p->prJob.iFstPage < iPrPgFst) p->prJob.iFstPage = iPrPgFst;
	if (p->prJob.iLstPage < p->prJob.iFstPage) p->prJob.iLstPage = p->prJob.iFstPage;
	if (p->prJob.iLstPage > iPrPgMax) p->prJob.iLstPage = iPrPgMax;
	p->printX[0] = PDF_SIG_HI;
	p->printX[1] = PDF_SIG_LO;
}

void pdf_default(THPrint h)
{
	TPPrint p;
	if (!h || !*h) return;
	p = *h;
	memset(p, 0, sizeof(TPrint));
	p->printX[PDF_X_PAPER] = kPaperLetter;
	p->printX[PDF_X_LAND] = 0;
	p->prJob.iFstPage = iPrPgFst;
	p->prJob.iLstPage = iPrPgMax;
	p->prJob.iCopies = 1;
	derive(p);
}

/* A record of ours keeps its paper, orientation and job; anything else
   (another driver's, garbage) becomes the defaults. */
Boolean pdf_validate(THPrint h)
{
	TPrint before;
	TPPrint p;
	if (!h || !*h) return false;
	p = *h;
	if (p->iPrVersion != PDF_VERSION || p->printX[0] != PDF_SIG_HI || p->printX[1] != PDF_SIG_LO ||
	    (unsigned short)p->printX[PDF_X_PAPER] > kPaperA4 || (unsigned short)p->printX[PDF_X_LAND] > 1) {
		pdf_default(h);
		return true;
	}
	before = *p;
	derive(p);
	{
		const char *a = (const char *)&before, *b = (const char *)p;
		short i;
		for (i = 0; i < (short)sizeof(TPrint); i++)
			if (a[i] != b[i]) return true;
	}
	return false;
}

/* ---- macbox ---- */

short pdf_open_bridge(void)
{
	ParamBlockRec pb;
	memset(&pb, 0, sizeof pb);
	pb.ioParam.ioNamePtr = (StringPtr)PRN_DRIVER_NAME;
	pb.ioParam.ioPermssn = 0;
	if (PBOpenSync(&pb) != noErr) return 0;
	{
		long out[2];
		if (pdf_control(pb.ioParam.ioRefNum, PRN_CS_HELLO, 0, 0, out) != noErr || out[0] != PRN_SIG)
			return 0;
	}
	return pb.ioParam.ioRefNum;
}

/* A Control call: csParam +0 = p0, +4 = p1; *out (2 longs) = csParam +8, +12 */
OSErr pdf_control(short refNum, short code, long p0, long p1, long *out)
{
	CntrlParam pb;
	OSErr e;
	long *cs = (long *)pb.csParam;
	memset(&pb, 0, sizeof pb);
	pb.ioCRefNum = refNum;
	pb.csCode = code;
	cs[0] = p0;
	cs[1] = p1;
	e = PBControlSync((ParmBlkPtr)&pb);
	if (out) { out[0] = cs[2]; out[1] = cs[3]; }
	return e;
}

/* The error as an alert: macbox's text, or a fixed one without macbox */
void pdf_alert(short refNum, OSErr err)
{
	Str255 msg, num;
	short saved;
	msg[0] = 0;
	if (refNum)
		pdf_control(refNum, PRN_CS_ERRTEXT, (long)msg, sizeof msg, NULL);
	if (!msg[0]) {
		static const char none[] = "PDF Printer needs Copland's MacBox: it hands every page to Linux, which makes the PDF.";
		msg[0] = sizeof none - 1;
		memcpy(msg + 1, none, sizeof none - 1);
	}
	NumToString(err, num);
	ParamText(msg, num, (ConstStringPtr)"\p", (ConstStringPtr)"\p");
	pdf_use_file(&saved);
	InitCursor();
	StopAlert(kAlertID, NULL);
	UseResFile(saved);
}

Handle pdf_home(void)
{
	return RecoverHandle((Ptr)pdef_start);
}

void pdf_use_file(short *saved)
{
	Handle h = pdf_home();
	short ref;
	*saved = CurResFile();
	if (!h) return;
	ref = HomeResFile(h);
	if (ref != -1) UseResFile(ref);
}
