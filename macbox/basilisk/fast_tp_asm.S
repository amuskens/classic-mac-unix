/*
 *  fast_tp_asm.S - glibc's __m68k_read_tp for macbox (see fast_tp.h)
 *
 *  Defining the symbol here keeps libc.a's m68k-helpers.o, whose only
 *  symbol it is, out of the link. Like glibc's version this returns the
 *  pointer in %d0 and %a0 and changes nothing else but the flags, as
 *  glibc's assembly callers expect (%d1 and %d2 are saved on the stack
 *  for the search). fast_tp_lookup() in fast_tp.h is the same search
 *  in C.
 */

#define FAST_TP_SLOTS 12		/* as in fast_tp.h */

		.text
		.globl	__m68k_read_tp
		.type	__m68k_read_tp,@function
__m68k_read_tp:
		moveml	%d1-%d2,%sp@-
		lea	macbox_fast_tp,%a0
		moveq	#FAST_TP_SLOTS-1,%d0
		| lo and hi in one instruction: an interrupt, and so a thread
		| switch, comes only between instructions, so the pair is one
		| state of the slot (fast_tp.h, fast_tp_slot_open/close).
1:		moveml	%a0@,%d1-%d2		| %d1 lo, %d2 hi
		cmpal	%d1,%sp			| sp < lo: not this slot
		jcs	2f
		cmpal	%d2,%sp			| sp < hi: this thread's stack
		jcs	3f
2:		lea	%a0@(16),%a0
		dbra	%d0,1b
		moveml	%sp@+,%d1-%d2
		movel	#333,%d0		| __NR_get_thread_area
		trap	#0
		moveal	%d0,%a0
		rts
3:		moveml	%sp@+,%d1-%d2
		movel	%a0@(8),%d0		| tp: only this thread changes its own slot
		moveal	%d0,%a0
		rts
		.size	__m68k_read_tp,.-__m68k_read_tp

		.section .note.GNU-stack,"",@progbits
