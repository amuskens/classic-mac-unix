/*
 * drvr.S - the printer driver ".Print" (DRVR -8192) and the Chooser's
 * device package (PACK -4096) of PDF Printer (docs/pdf-printer.md).
 *
 * .Print: PrOpen opens it (PrDrvrOpen). The PDF Printer does all its work in
 * the PDEFs, so the low-level calls (PrCtlCall: iPrDevCtl, iPrBitsCtl,
 * iPrIOCtl) are accepted and dropped; Status answers statusErr.
 *
 * PACK -4096: the Chooser's device package. Its flags (offset 12) are 0:
 * no AppleTalk, no serial ports, no list of names, no buttons, so the
 * Chooser sends it no messages; the routine answers noErr to any.
 * built by build.sh with -DDRVR or -DPACK
 */
	.section .text.entry,"ax"
	.globl pdef_start
pdef_start:
#if defined(DRVR)
	.short	0x4f00			/* dNeedLock, ctl/status/write/read enabled */
	.short	0, 0, 0			/* delay, event mask, menu */
	.short	d_open - pdef_start
	.short	d_prime - pdef_start
	.short	d_control - pdef_start
	.short	d_status - pdef_start
	.short	d_close - pdef_start
	.byte	6
	.ascii	".Print"
	.even
d_open:
d_close:
	moveq	#0,%d0
	rts
d_prime:
	move.l	0x24(%a0),0x28(%a0)	/* ioActCount = ioReqCount: written (and dropped) */
	moveq	#0,%d0
	bra.s	ioreturn
d_control:
	moveq	#0,%d0
	cmp.w	#1,0x1a(%a0)		/* killIO: return directly */
	bne.s	ioreturn
	rts
d_status:
	moveq	#-18,%d0		/* statusErr */
ioreturn:				/* as Basilisk's and macbox's drivers */
	move.w	6(%a0),%d1
	btst	#9,%d1			/* immediate? */
	beq.s	1f
	tst.w	%d0
	ble.s	2f
	clr.w	%d0
2:	move.w	%d0,0x10(%a0)
	rts
1:	tst.w	%d0
	ble.s	3f
	clr.w	%d0
	rts
3:	move.l	0x8fc,-(%sp)		/* jIODone */
	rts
#elif defined(PACK)
	bra.s	p_entry
	.short	0			/* device ID */
	.ascii	"PACK"
	.short	-4096
	.short	1			/* version */
	.long	0			/* flags: see above */
p_entry:
	/* pascal OSErr Device(short message, short caller, StringPtr objName,
	   StringPtr zoneName, ListHandle p1, long p2): 20 bytes of parameters */
	move.l	(%sp)+,%a0
	lea	20(%sp),%sp
	clr.w	(%sp)			/* noErr */
	jmp	(%a0)
#else
#error DRVR or PACK
#endif
