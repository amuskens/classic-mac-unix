/*
 *  asm_support.S - native 68k glue for macbox (Linux/m68k ELF)
 *
 *  Derived from Basilisk II's Unix/asm_support.s (C) 1997-2005 Christian
 *  Bauer, GPL v2. Changes: ELF symbol names (no leading underscore, C
 *  linkage wrappers instead of gcc-2 mangled names), Start680x0 takes the
 *  initial stack, Execute68kTrap avoids memory-indirect addressing.
 */

		.text

		.globl	macbox_start_rom
		.globl	Execute68k
		.globl	Execute68kTrap
		.globl	EmulOpTrampoline
		.globl	EmulOpEntry

/*
 *  void macbox_start_rom(uint32 stack, uint32 entry)
 *  Switch to the Mac stack and jump into the ROM. Never returns.
 */
		.type	macbox_start_rom,@function
macbox_start_rom:
		movel	%sp@(8),%a0
		movel	%sp@(4),%sp
		jmp	%a0@

/*
 *  void Execute68k(uint32 addr, M68kRegisters *r)
 *  Execute 68k subroutine (must end with rts). r->a[7] and r->sr unused.
 */
		.type	Execute68k,@function
Execute68k:
		movel	%sp@(4),%d0		| routine
		movel	%sp@(8),%a0		| regs
		moveml	%d2-%d7/%a2-%a6,%sp@-	| save callee-saved
		movel	%a0,%sp@-		| regs pointer
		pea	exec68kret		| return address
		movel	%d0,%sp@-		| routine address
		moveml	%a0@,%d0-%d7/%a0-%a6	| load registers
		rts				| "call" routine
exec68kret:
		movel	%a6,%sp@-
		movel	%sp@(4),%a6		| regs pointer
		moveml	%d0-%d7/%a0-%a5,%a6@
		movel	%sp@+,%a6@(56)		| a6
		addql	#4,%sp			| drop regs pointer
		moveml	%sp@+,%d2-%d7/%a2-%a6
		rts

/*
 *  void Execute68kTrap(uint16 trap, M68kRegisters *r)
 *  Execute a MacOS A-trap through the OS A-line dispatcher.
 *  The trap word arrives as an int (low word = trap) at sp@(4).
 */
		.type	Execute68kTrap,@function
Execute68kTrap:
		movel	%sp@(4),%d0		| trap (low word)
		movel	%sp@(8),%a0		| regs
		moveml	%d2-%d7/%a2-%a6,%sp@-
		movel	%a0,%sp@-		| regs pointer
		movew	%d0,%sp@-		| trap word
		subql	#8,%sp			| fake A-line exception frame
		moveml	%a0@,%d0-%d7/%a0-%a6
		movel	%a2,%sp@-		| save a2 and d2 (dispatcher expects this)
		movel	%d2,%sp@-
		lea	exectrapret,%a2		| a2 = return address
		movew	%sp@(16),%d2		| d2 = trap word
		movel	0x28:w,%sp@-		| A-line vector
		addql	#8,%sp@			| +10: skip the dispatcher's own
		addql	#2,%sp@			|      register save
		rts
exectrapret:
		movel	%a6,%sp@-
		movel	%sp@(6),%a6		| regs pointer (above trap word)
		moveml	%d0-%d7/%a0-%a5,%a6@
		movel	%sp@+,%a6@(56)
		addql	#6,%sp			| drop regs pointer and trap word
		moveml	%sp@+,%d2-%d7/%a2-%a6
		rts

/*
 *  EmulOpEntry: where the kernel sends an EMUL_OP ($71xx) with the Mac
 *  personality's M68K_MACOS_F_EMULOP (patches/kernel/0071), instead of a
 *  SIGILL. The kernel pushed the opcode's address; build the same block as
 *  the SIGILL handler (d0-d7, a0-a7, SR word, PC) and continue in
 *  EmulOpTrampoline. The saved SR is the CCR (high byte 0), as from the
 *  ucontext; the saved A7 is the one before the kernel's push.
 */
		.type	EmulOpEntry,@function
EmulOpEntry:
		movew	%ccr,%sp@-		| sr (no flags change)
		pea	%sp@(6)			| a7 as it was before the PC push
		moveml	%d0-%d7/%a0-%a6,%sp@-
						| falls through into EmulOpTrampoline

/*
 *  EmulOpTrampoline: the SIGILL handler pushed d0-d7/a0-a7, SR(word), PC(long)
 *  on the Mac stack and returned here. Call EmulOp, then restore everything
 *  and continue after the EMUL_OP opcode.
 *  Layout at sp: d0..d7 (0-31), a0..a7 (32-63), sr (64), pc (66)
 */
		.type	EmulOpTrampoline,@function
EmulOpTrampoline:
		movel	%sp,%a0			| a0 -> saved registers
		movew	macbox_vcpu,%d0		| save EmulatedSR (= macbox_vcpu.sr), disable interrupts
		movew	%d0,%sp@-
		oriw	#0x0700,%d0
		movew	%d0,macbox_vcpu

		movel	%a0,%sp@-		| arg 2: M68kRegisters *
		movel	%a0@(66),%a1		| saved PC
		addql	#2,%a0@(66)		| skip EMUL_OP opcode
		movew	%a1@,%sp@-		| arg 1: opcode (as int: low word)
		clrw	%sp@-
		jbsr	macbox_emulop
		addql	#8,%sp

		movew	%sp@+,%d0		| restore EmulatedSR
		movew	%d0,macbox_vcpu
		andiw	#0x0700,%d0
		bnes	1f
		tstl	InterruptFlags
		beqs	1f
		jbsr	macbox_trigger_irq
1:		moveml	%sp@+,%d0-%d7/%a0-%a6	| restore registers
		addql	#4,%sp			| skip saved a7
		rtr				| pop CCR + PC

		.section .note.GNU-stack,"",@progbits
