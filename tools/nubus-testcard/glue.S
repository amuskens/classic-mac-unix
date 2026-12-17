/*
 *  glue.S - DRVR header and Device Manager glue for the test card's video
 *  driver (tools/nubus-testcard). Assembled into a flat, position
 *  independent binary that the declaration ROM carries as its
 *  sMacOS68020 driver. The Slot Manager copies it into the system heap,
 *  so everything here and in driver.c is PC-relative.
 *
 *  Entry: A0 = parameter block, A1 = DCE. Exit: D0 = result. Control and
 *  Status finish through IOReturn (Basilisk II's slot_rom.cpp uses the same
 *  sequence): immediate calls store ioResult and return, queued calls jump
 *  to IODone (JIODone, $08FC).
 */
		.text
		.globl	drvr_header
drvr_header:
		.word	0x4c00			| dNeedLock | dStatEnable | dCtlEnable
		.word	0			| delay
		.word	0			| event mask
		.word	0			| menu
		.word	open - drvr_header
		.word	prime - drvr_header
		.word	control - drvr_header
		.word	status - drvr_header
		.word	close - drvr_header
		.byte	name_end - name_start
name_start:
		.ascii	".Display_Video_QEMU_TestCard"
name_end:
		.balign	2

open:
#ifdef HALT_IN_OPEN
		bra	open			| debugging: stop here, A0 = pb, A1 = DCE
#endif
		moveml	%a0-%a1,%sp@-
		movel	%a1,%sp@-
		movel	%a0,%sp@-
		bsr	drv_open
		addql	#8,%sp
		moveml	%sp@+,%a0-%a1
		rts

prime:		moveq	#-1,%d0			| readErr: video drivers have no Prime
		bra	ioreturn

control:	moveml	%a0-%a1,%sp@-
		movel	%a1,%sp@-
		movel	%a0,%sp@-
		bsr	drv_control
		addql	#8,%sp
		moveml	%sp@+,%a0-%a1
		cmpiw	#1,%a0@(0x1a)		| csCode killCode: no IODone
		bne	ioreturn
		rts

status:		moveml	%a0-%a1,%sp@-
		movel	%a1,%sp@-
		movel	%a0,%sp@-
		bsr	drv_status
		addql	#8,%sp
		moveml	%sp@+,%a0-%a1
		/* fall through */

ioreturn:	movew	%a0@(6),%d1		| ioTrap
		btst	#9,%d1			| noQueueBit: immediate call?
		beq	1f
		tstw	%d0
		ble	2f
		clrw	%d0
2:		movew	%d0,%a0@(0x10)		| ioResult
		rts
1:		tstw	%d0
		ble	3f
		clrw	%d0
3:		movel	0x8fc,%sp@-		| JIODone
		rts

close:		moveml	%a0-%a1,%sp@-
		movel	%a1,%sp@-
		movel	%a0,%sp@-
		bsr	drv_close
		addql	#8,%sp
		moveml	%sp@+,%a0-%a1
		rts

/*
 *  Slot interrupt handler (SIntInstall). A1 = sqParm = the card's slot base
 *  (0xFs000000), a 32-bit address: the card is touched in 32-bit MMU mode,
 *  then the old mode is restored before the VBL tasks run. Acknowledge the VBL interrupt in the card, run the slot's
 *  VBL tasks (DoVBLTask through JVBLTask, $0D28, D0 = slot) and return
 *  D0 = 1 ("serviced"). The ROM's slot dispatcher saves the registers.
 */
		.globl	vbl_isr
vbl_isr:	movel	%a1,%a0
		tstb	0xcb2			| MMU32Bit: already 32-bit?
		beq	1f
		clrl	%a0@(0x80010c)		| DAFB_INTR_CLEAR
		bra	2f
1:		moveq	#1,%d0
		.word	0xa05d			| _SwapMMUMode: 32-bit, D0.B = old mode
		clrl	%a0@(0x80010c)		| DAFB_INTR_CLEAR
		.word	0xa05d			| back to the old mode (D0 kept by the trap)
2:
		lea	%pc@(isr_count),%a0
		addql	#1,%a0@
		movel	%a1,%d0
		roll	#8,%d0
		andil	#0x0f,%d0		| slot number from 0xFs000000
		movel	0xd28,%a0		| JVBLTask
		jsr	%a0@
		moveq	#1,%d0
		rts

/*
 *  Inline-trap helpers for driver.c (registers per Inside Macintosh).
 */
		.globl	t_newptr_sys_clear
t_newptr_sys_clear:			| Ptr t_newptr_sys_clear(long size)
		movel	%sp@(4),%d0
		.word	0xa71e			| _NewPtr ,SYS,CLEAR
		movel	%a0,%d0
		rts

		.globl	t_disposeptr
t_disposeptr:				| void t_disposeptr(Ptr p)
		movel	%sp@(4),%a0
		.word	0xa01f			| _DisposePtr
		rts

		.globl	t_sintinstall
t_sintinstall:				| short t_sintinstall(void *sq, short slot)
		movel	%sp@(4),%a0
		movel	%sp@(8),%d0
		.word	0xa075			| _SIntInstall
		rts

		.globl	t_sintremove
t_sintremove:				| short t_sintremove(void *sq, short slot)
		movel	%sp@(4),%a0
		movel	%sp@(8),%d0
		.word	0xa076			| _SIntRemove
		rts

		.globl	t_swapmmu
t_swapmmu:				| char t_swapmmu(char mode): _SwapMMUMode
		movel	%sp@(4),%d0
		.word	0xa05d
		rts

		.globl	isr_addr
isr_addr:	lea	%pc@(vbl_isr),%a0		| PC-relative: where the heap copy lives
		movel	%a0,%d0
		rts

/* Interrupt counter: lives in the driver code (dNeedLock keeps it in place) */
		.balign	4
		.globl	isr_count
isr_count:	.long	0
