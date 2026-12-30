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
		.globl	EmulOpIrqEntry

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
		addil	#10,%sp@		| skip the dispatcher's own register save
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
		moveq	#0,%d0
		movew	%a1@+,%d0		| fetch opcode and advance PC together
		movel	%a1,%a0@(66)		| no second read of the saved PC
		movel	%d0,%sp@-		| arg 1: zero-extended opcode
EmulOpCall:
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

/*
 *  EmulOpIrqEntry: the 60 Hz handler's EMUL_OP_IRQ without a kernel entry.
 *  pvsr_macbox.cpp turns Basilisk's NOP; NOP; EMUL_OP_IRQ at ROM+a296 into
 *  JSR to a stub in the trampoline area, which jumps here. The JSR pushed
 *  ROM+a29c, the address after the EMUL_OP opcode: the PC EmulOpTrampoline
 *  would have continued at. Same block as EmulOpEntry, with that PC; the
 *  opcode is the constant $7129. Runs in the level-1 handler (virtual IPL
 *  1 or more), like the EMUL_OP it replaces.
 */
		.type	EmulOpIrqEntry,@function
EmulOpIrqEntry:
		movew	%ccr,%sp@-		| sr (no flags change)
		pea	%sp@(6)			| a7 as it was before the JSR
		moveml	%d0-%d7/%a0-%a6,%sp@-
		addql	#1,macbox_irq_jsr	| (flags: the CCR is saved already)
		movel	%sp,%a0
		movew	macbox_vcpu,%d0		| as EmulOpTrampoline
		movew	%d0,%sp@-
		oriw	#0x0700,%d0
		movew	%d0,macbox_vcpu
		movel	%a0,%sp@-		| arg 2: M68kRegisters *
		movel	#0x7129,%sp@-		| arg 1: M68K_EMUL_OP_IRQ
		jra	EmulOpCall

/* Like macbox_close_stub below, run with the guest SR and stack restored.
 * The Palette Manager may need interrupts while it reconfigures QuickDraw. */
		.globl	macbox_set_color
		.type	macbox_set_color,@function
macbox_set_color:
		lea	%sp@(-6),%sp
		movew	%ccr,%sp@
		movel	macbox_color,%sp@(2)
		moveml	%d0-%d7/%a0-%a6,%sp@-
		clrw	%sp@-			| OSErr
		movel	macbox_color+4,%sp@-	| SetDepth(MainDevice, depth, 1, 1)
		movew	macbox_color+8,%sp@-
		movew	#1,%sp@-		| whichFlags: gdDevType
		movew	macbox_color+14,%sp@-	| flags: 1 color, 0 grays
		movew	#0x0a13,%d0
		.word	0xaaa2			| _PaletteDispatch
		movew	%sp@+,macbox_color+10
		movew	#1,macbox_color+12
		moveml	%sp@+,%d0-%d7/%a0-%a6
		rtr

/*
 *  macbox_close_stub: the close box of a desktop window asks Mac OS to shut
 *  down (video_desk.cpp, docs/desktop.md). DeskIdlePoint() sets the PC that
 *  EmulOpTrampoline restores to this stub and keeps the real one in
 *  macbox_close_ae (+0), so this runs as ordinary Mac code right after the
 *  SynchIdleTime EMUL_OP, at task level, with the Mac's own SR. It sends one
 *  Apple event with kAENoReply (the Finder's 'FNDR'/'shut' is what the
 *  Finder's Special > Shut Down does; 'aevt'/'quit' for a Mac without a
 *  Finder) and returns with every register and the CCR as they were.
 *  The AESend result goes to macbox_close_ae+28 and +32 counts the runs.
 *
 *  macbox_close_ae (C struct in video_desk.cpp):
 *    +0 ret PC, +4 event class, +8 event id, +12 target descriptor type,
 *    +16 target data length, +20 target data (8 bytes), +28 result (word),
 *    +30 nonzero: target = the front process (GetFrontProcess), +32 runs
 */
		.globl	macbox_close_stub
		.type	macbox_close_stub,@function
macbox_close_stub:
		lea	%sp@(-6),%sp		| room for CCR + PC (lea: CCR unchanged)
		movew	%ccr,%sp@		| the Mac's CCR
		movel	%a0,%sp@-
		movel	macbox_close_ae,%a0	| the PC the EMUL_OP returned to
		movel	%a0,%sp@(6)
		movel	%sp@+,%a0
		moveml	%d0-%d7/%a0-%a6,%sp@-
		link	%a6,#-24		| AEDescs: target -8, event -16, reply -24
		clrl	%a6@(-24)
		clrl	%a6@(-20)
		clrl	%a6@(-16)
		clrl	%a6@(-12)
		clrl	%a6@(-8)
		clrl	%a6@(-4)
		tstw	macbox_close_ae+30
		beqs	1f
		clrw	%sp@-			| GetFrontProcess(&data)
		pea	macbox_close_ae+20
		moveq	#-1,%d0
		movel	%d0,%sp@-
		movew	#0x39,%sp@-
		.word	0xa88f			| _OSDispatch
		movew	%sp@+,%d7
		bnew	8f
1:		clrw	%sp@-			| AECreateDesc(type, &data, len, &target)
		movel	macbox_close_ae+12,%sp@-
		pea	macbox_close_ae+20
		movel	macbox_close_ae+16,%sp@-
		pea	%a6@(-8)
		movew	#0x0825,%d0
		.word	0xa816			| _Pack8 (Apple Event Manager)
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AECreateAppleEvent(class, id, &target,
		movel	macbox_close_ae+4,%sp@-	|   kAutoGenerateReturnID, kAnyTransactionID, &event)
		movel	macbox_close_ae+8,%sp@-
		pea	%a6@(-8)
		movew	#-1,%sp@-
		clrl	%sp@-
		pea	%a6@(-16)
		movew	#0x0b14,%d0
		.word	0xa816
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AESend(&event, &reply, kAENoReply,
		pea	%a6@(-16)		|   kAENormalPriority, kAEDefaultTimeout, NULL, NULL)
		pea	%a6@(-24)
		moveq	#1,%d0
		movel	%d0,%sp@-
		clrw	%sp@-
		moveq	#-1,%d0
		movel	%d0,%sp@-
		clrl	%sp@-
		clrl	%sp@-
		movew	#0x0d17,%d0
		.word	0xa816
		movew	%sp@+,%d7
8:		lea	%a6@(-24),%a2		| AEDisposeDesc() x 3 (null ones too)
		moveq	#2,%d6
2:		clrw	%sp@-
		movel	%a2,%sp@-
		movew	#0x0204,%d0
		.word	0xa816
		addql	#2,%sp
		addql	#8,%a2
		dbra	%d6,2b
		movew	%d7,macbox_close_ae+28
		addql	#1,macbox_close_ae+32
		unlk	%a6
		moveml	%sp@+,%d0-%d7/%a0-%a6
		rtr				| CCR and PC as before

/*
 *  macbox_odoc_stub: an app Mac opens a document (opendoc_macbox.cpp,
 *  docs/app-macs.md section 6). Entered like macbox_close_stub (the PC of
 *  an idle point's EMUL_OP is pointed here, the real one is kept in
 *  macbox_odoc_ae+0). Sends the process owning this idle point an
 *  'aevt'/'odoc' Apple event whose direct object is a list with the FSSpec
 *  of the full Mac path at macbox_odoc_ae+12 (a Str255), with kAENoReply,
 *  and returns with every register and the CCR as they were. The result
 *  goes to macbox_odoc_ae+4, +8 counts the runs.
 *
 *  Frame: AEDescs list -32, reply -24, event -16, target -8; PSN -40;
 *  FSSpec (70 bytes) -112, process FSSpec -184, ProcessInfoRec -244.
 */
		.globl	macbox_odoc_stub
		.type	macbox_odoc_stub,@function
macbox_odoc_stub:
		lea	%sp@(-6),%sp		| room for CCR + PC (lea: CCR unchanged)
		movew	%ccr,%sp@
		movel	%a0,%sp@-
		movel	macbox_odoc_ae,%a0
		movel	%a0,%sp@(6)
		movel	%sp@+,%a0
		moveml	%d0-%d7/%a0-%a6,%sp@-
		link	%a6,#-244
		lea	%a6@(-32),%a0		| the four AEDescs: null
		moveq	#7,%d0
1:		clrl	%a0@+
		dbra	%d0,1b
		| CurApName identified the current process. The front process
		| may already have changed during a switch.
		clrw	%sp@-			| GetCurrentProcess(&psn)
		pea	%a6@(-40)
		movew	#0x37,%sp@-
		.word	0xa88f			| _OSDispatch
		movew	%sp@+,%d7
		bnew	8f
		tstb	macbox_odoc_ae+268
		beqw	4f			| no Finder on a startupapp Mac
		lea	%a6@(-244),%a0
		moveq	#14,%d0
3:		clrl	%a0@+
		dbra	%d0,3b
		movel	#60,%a6@(-244)		| processInfoLength
		lea	%a6@(-184),%a0
		movel	%a0,%a6@(-188)		| processAppSpec
		clrw	%sp@-			| GetProcessInformation(&psn, &info)
		pea	%a6@(-40)
		pea	%a6@(-244)
		movew	#0x3a,%sp@-
		.word	0xa88f
		movew	%sp@+,%d7
		bnew	8f
		movew	#-600,%d7		| procNotFound
		cmpil	#0x4d414353,%a6@(-224)	| never deliver to Finder ('MACS')
		beqw	8f
		clrw	%sp@-			| FSMakeFSSpec(0, 0, app, &spec)
		clrw	%sp@-
		clrl	%sp@-
		pea	macbox_odoc_ae+268
		pea	%a6@(-112)
		moveq	#1,%d0
		.word	0xaa52
		movew	%sp@+,%d7
		bnew	8f
		movew	#-600,%d7
		moveq	#0,%d0
		moveb	%a6@(-106),%d0		| FSSpec.name[0]
		cmpiw	#63,%d0
		bhiw	8f
		addqw	#6,%d0			| vRefNum + parID + name (including length)
		lea	%a6@(-112),%a0
		lea	%a6@(-184),%a1
3:		cmpmb	%a0@+,%a1@+
		dbne	%d0,3b
		bnew	8f
4:
		clrw	%sp@-			| FSMakeFSSpec(0, 0, path, &spec)
		clrw	%sp@-
		clrl	%sp@-
		pea	macbox_odoc_ae+12
		pea	%a6@(-112)
		moveq	#1,%d0
		.word	0xaa52			| _HFSDispatch
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AECreateList(NULL, 0, false, &list)
		clrl	%sp@-
		clrl	%sp@-
		clrw	%sp@-
		pea	%a6@(-32)
		movew	#0x0706,%d0
		.word	0xa816			| _Pack8 (Apple Event Manager)
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AEPutPtr(&list, 0, typeFSS, &spec, 70)
		pea	%a6@(-32)
		clrl	%sp@-
		movel	#0x66737320,%sp@-
		pea	%a6@(-112)
		moveq	#70,%d0
		movel	%d0,%sp@-
		movew	#0x0a08,%d0
		.word	0xa816
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AECreateDesc(typeProcessSerialNumber, &psn, 8, &target)
		movel	#0x70736e20,%sp@-
		pea	%a6@(-40)
		moveq	#8,%d0
		movel	%d0,%sp@-
		pea	%a6@(-8)
		movew	#0x0825,%d0
		.word	0xa816
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AECreateAppleEvent('aevt', 'odoc', &target,
		movel	#0x61657674,%sp@-	|   kAutoGenerateReturnID, kAnyTransactionID, &event)
		movel	#0x6f646f63,%sp@-
		pea	%a6@(-8)
		movew	#-1,%sp@-
		clrl	%sp@-
		pea	%a6@(-16)
		movew	#0x0b14,%d0
		.word	0xa816
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AEPutParamDesc(&event, keyDirectObject, &list)
		pea	%a6@(-16)
		movel	#0x2d2d2d2d,%sp@-
		pea	%a6@(-32)
		movew	#0x0610,%d0
		.word	0xa816
		movew	%sp@+,%d7
		bnew	8f
		clrw	%sp@-			| AESend(&event, &reply, kAENoReply,
		pea	%a6@(-16)		|   kAENormalPriority, kAEDefaultTimeout, NULL, NULL)
		pea	%a6@(-24)
		moveq	#1,%d0
		movel	%d0,%sp@-
		clrw	%sp@-
		moveq	#-1,%d0
		movel	%d0,%sp@-
		clrl	%sp@-
		clrl	%sp@-
		movew	#0x0d17,%d0
		.word	0xa816
		movew	%sp@+,%d7
8:		lea	%a6@(-32),%a2		| AEDisposeDesc() x 4 (null ones too)
		moveq	#3,%d6
2:		clrw	%sp@-
		movel	%a2,%sp@-
		movew	#0x0204,%d0
		.word	0xa816
		addql	#2,%sp
		addql	#8,%a2
		dbra	%d6,2b
		movew	%d7,macbox_odoc_ae+4
		addql	#1,macbox_odoc_ae+8
		unlk	%a6
		moveml	%sp@+,%d0-%d7/%a0-%a6
		rtr				| CCR and PC as before

		.section .note.GNU-stack,"",@progbits
