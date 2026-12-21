/*
 * entry.S - the jump tables at the start of each PDEF (docs/pdf-printer.md).
 * The Printing Manager glue calls PDEF n at the offset in the low byte of
 * the routine's selector, as a Pascal routine (parameters on the stack).
 * build.sh assembles this once per PDEF with -DPDEF_DOC, _DLG, _PIC or _GEN.
 * (Retro68's gcc gives pascal functions upper-case names, as MPW did.)
 */
	.section .text.entry,"ax"
	.globl pdef_start
pdef_start:
#if defined(PDEF_DOC)			/* PDEF 0 (draft) and 1 (spool) */
	bra.w	PDFOPENDOC		/* +0  PrOpenDoc   $04000C00 */
	bra.w	PDFCLOSEDOC		/* +4  PrCloseDoc  $08000484 */
	bra.w	PDFOPENPAGE		/* +8  PrOpenPage  $10000808 */
	bra.w	PDFCLOSEPAGE		/* +C  PrClosePage $1800040C */
#elif defined(PDEF_DLG)			/* PDEF 4 */
	bra.w	PDFPRINTDEFAULT		/* +0  PrintDefault $20040480 */
	bra.w	PDFSTLDIALOG		/* +4  PrStlDialog  $2A040484 */
	bra.w	PDFJOBDIALOG		/* +8  PrJobDialog  $32040488 */
	bra.w	PDFSTLINIT		/* +C  PrStlInit    $3C04040C */
	bra.w	PDFJOBINIT		/* +10 PrJobInit    $44040410 */
	bra.w	PDFDLGMAIN		/* +14 PrDlgMain    $4A040894 */
	bra.w	PDFVALIDATE		/* +18 PrValidate   $52040498 */
	bra.w	PDFJOBMERGE		/* +1C PrJobMerge   $5804089C */
#elif defined(PDEF_PIC)			/* PDEF 5 */
	bra.w	PDFPICFILE		/* +0  PrPicFile    $60051480 */
#elif defined(PDEF_GEN)			/* PDEF 7 */
	bra.w	PDFGENERAL		/* +0  PrGeneral    $70070480 */
#else
#error which PDEF?
#endif
