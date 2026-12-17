/*
 *  snapshot_asm.S - macbox snapshot/restore glue (docs/snapshots.md)
 *  GPL v2, like the Basilisk II code it is linked with.
 */

		.text
		.globl	macbox_resume
		.globl	macbox_fpu_save

/*
 *  void macbox_fpu_save(uint8 *buf)
 *  FP0-FP7 (8 x 12 bytes, extended) then FPCR/FPSR/FPIAR (3 x 4 bytes).
 */
		.type	macbox_fpu_save,@function
macbox_fpu_save:
		movel	%sp@(4),%a0
		fmovemx	%fp0-%fp7,%a0@
		fmoveml	%fpcr/%fpsr/%fpiar,%a0@(96)
		rts

/*
 *  void macbox_resume(M68kRegisters *r, const uint8 *fpu)
 *  Return into Mac code from a restored snapshot. r is the register block
 *  that the SIGILL handler pushed on the Mac stack for the EMUL_OP at the
 *  safe point (d0-d7, a0-a7, sr, pc; the PC already points past the
 *  EMUL_OP). The C side has set the virtual SR to the value the
 *  trampoline had saved. From here on this is EmulOpTrampoline's epilogue
 *  (asm_support.S), including its pending-interrupt check.
 */
		.type	macbox_resume,@function
macbox_resume:
		movel	%sp@(8),%a0		| FPU state
		tstl	%a0
		beqs	1f
		fmoveml	%a0@(96),%fpcr/%fpsr/%fpiar
		fmovemx	%a0@,%fp0-%fp7
1:		movel	%sp@(4),%sp		| switch to the Mac stack: the register block
		movew	macbox_vcpu,%d0		| virtual SR (EmulatedSR)
		andiw	#0x0700,%d0
		bnes	2f
		tstl	InterruptFlags
		beqs	2f
		jbsr	macbox_trigger_irq
2:		moveml	%sp@+,%d0-%d7/%a0-%a6	| restore registers
		addql	#4,%sp			| skip saved a7
		rtr				| pop CCR + PC

		.section .note.GNU-stack,"",@progbits
