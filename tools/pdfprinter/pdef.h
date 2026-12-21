/*
 * pdef.h - PDF Printer: Printing Manager structures (Inside Macintosh:
 * Imaging With QuickDraw, chapter 9) and what the PDEFs share.
 * Retro68's free headers have no Printing.h, so the records are here.
 *
 * Every PDEF is a separate flat code resource built with -mpcrel: no
 * globals, no tables of pointers, no library code that needs relocation
 * (build.sh checks the link for absolute relocations). State lives in the
 * print record, the printing port (spare[0]) and the dialog record.
 */
#ifndef PDEF_H
#define PDEF_H

#include <Multiverse.h>
#include "../../macbox/print_proto.h"

/* The print record, port and dialog types (TPrint, TPrPort, TPrDlg) come
   from Retro68's multiversal headers; TPrPort's spare[0] holds our PdfDoc. */
_Static_assert(sizeof(TPrint) == 120, "TPrint is 120 bytes");
_Static_assert(sizeof(TPrPort) == 178, "TPrPort is 178 bytes");
typedef pascal void (*PItemProcPtr)(DialogPtr d, short item);
typedef pascal Boolean (*PFilterProcPtr)(DialogPtr d, EventRecord *e, short *item);
typedef pascal TPPrDlg (*PDlgInitProcPtr)(THPrint h);

#pragma pack(push, 2)
/* ---- PrGeneral ---- */
typedef struct { short iOpCode, iError; long lReserved; } TGnlData;
typedef struct { short iMin, iMax; } TRslRg;
typedef struct { short iXRsl, iYRsl; } TRslRec;
typedef struct {
	short iOpCode, iError; long lReserved;
	short iRgType; TRslRg xRslRg, yRslRg; short iRslRecCnt; TRslRec rgRslRec[27];
} TGetRslBlk;
typedef struct { short iOpCode, iError; long lReserved; THPrint hPrint; short iXRsl, iYRsl; } TSetRslBlk;
typedef struct { short iOpCode, iError; long lReserved; THPrint hPrint; } TDftBitsBlk;
typedef struct { short iOpCode, iError; long lReserved; THPrint hPrint; Boolean fLandscape; char bXtra; } TGetRotnBlk;
enum { getRslDataOp = 4, setRslOp = 5, draftBitsOp = 6, noDraftBitsOp = 7, getRotnOp = 8 };
enum { noSuchRsl = 1, opNotImpl = 2 };
#pragma pack(pop)

enum { iPrPgFst = 1, iPrPgMax = 9999 };

/* ---- ours ---- */
#define PDF_VERSION    1			/* iPrVersion */
#define PDF_WDEV       0x6400		/* prStl.wDev: our own device number (not 3: LaserWriter) */
#define PDF_SIG_HI     0x4350		/* printX[0..1] = 'CPDF' marks our record */
#define PDF_SIG_LO     0x4446
#define PDF_X_PAPER    2			/* printX[2]: 0 US Letter, 1 A4 */
#define PDF_X_LAND     3			/* printX[3]: 1 landscape */
#define PDF_MARGIN     18			/* points around the imageable area */

enum { kPaperLetter = 0, kPaperA4 = 1 };

/* resources in the driver file */
#define kStlDlgID     (-8192)
#define kJobDlgID     (-8191)
#define kAlertID      (-8190)
#define kStrNameID    (-8191)

/* The state of one document, kept in the port's spare[0] */
typedef struct {
	long sig;						/* 'CPDF' */
	short refNum;					/* .LinuxPrint, 0 if missing */
	short err;						/* the job's first error (OSErr) */
	short page;						/* pages opened so far */
	short first, last;				/* the range to send */
	short sent;
	Boolean jobOpen, alerted, ownPort, color;
	PicHandle pic;
	Rect paper;						/* port coordinates; the picture frame */
	Ptr nullBits;					/* the port's pixel memory: none to draw into */
	PixMapHandle savedPix;
} PdfDoc;

/* common.c (linked into every PDEF) */
void pdf_default(THPrint h);
Boolean pdf_validate(THPrint h);	/* true if it changed the record */
void pdf_page_size(THPrint h, short *w, short *hgt);
short pdf_open_bridge(void);		/* the .LinuxPrint refNum, or 0 */
OSErr pdf_control(short refNum, short code, long p0, long p1, long *out);
void pdf_alert(short refNum, OSErr err);
Handle pdf_home(void);				/* our code resource */
void pdf_use_file(short *saved);	/* UseResFile(ours), returns the old one */
void *memset(void *d, int c, unsigned long n);
void *memcpy(void *d, const void *s, unsigned long n);

#endif
