/*
 * pdef_gen.c - PDF Printer, PDEF 7: PrGeneral. Answers the resolution
 * calls (72 dpi only), the draft-bits calls (accepted, nothing to change)
 * and the orientation query; any other opcode gets opNotImpl in iError,
 * which is what applications expect from a driver that lacks one.
 */
#include "pdef.h"

pascal void PdfGeneral(Ptr pData)
{
	TGnlData *g = (TGnlData *)pData;
	if (!g) return;
	switch (g->iOpCode) {
		case getRslDataOp: {
			TGetRslBlk *b = (TGetRslBlk *)pData;
			b->iError = noErr;
			b->iRgType = 1;
			b->xRslRg.iMin = b->xRslRg.iMax = 72;
			b->yRslRg.iMin = b->yRslRg.iMax = 72;
			b->iRslRecCnt = 1;
			b->rgRslRec[0].iXRsl = 72;
			b->rgRslRec[0].iYRsl = 72;
			break;
		}
		case setRslOp: {
			TSetRslBlk *b = (TSetRslBlk *)pData;
			if (b->iXRsl != 72 || b->iYRsl != 72) { b->iError = noSuchRsl; break; }
			b->iError = noErr;
			if (b->hPrint && *b->hPrint) {
				pdf_validate(b->hPrint);
				LMSetPrintErr(noErr);
			}
			break;
		}
		case draftBitsOp:
		case noDraftBitsOp: {
			TDftBitsBlk *b = (TDftBitsBlk *)pData;
			b->iError = noErr;
			if (b->hPrint && *b->hPrint) pdf_validate(b->hPrint);
			break;
		}
		case getRotnOp: {
			TGetRotnBlk *b = (TGetRotnBlk *)pData;
			b->iError = noErr;
			b->fLandscape = false;
			if (b->hPrint && *b->hPrint) {
				pdf_validate(b->hPrint);
				b->fLandscape = (*b->hPrint)->printX[PDF_X_LAND] != 0;
			}
			b->bXtra = 0;
			break;
		}
		default:
			g->iError = opNotImpl;
			break;
	}
}

/* PDEF 5: PrPicFile. Never called (the record says draft loop, so
   applications do not spool); takes its five parameters and returns. */
pascal void PdfPicFile(THPrint h, Ptr port, Ptr ioBuf, Ptr devBuf, Ptr status)
{
	(void)h; (void)port; (void)ioBuf; (void)devBuf; (void)status;
	LMSetPrintErr(noErr);
}
