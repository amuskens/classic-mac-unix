/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Firmware for the QEMU magic page test (kvm-magic-test). Pass it to the
 * mac99 machine with -bios: QEMU loads it at 0xfff00000 and starts it at
 * 0xfff00100 in real mode.
 *
 * At each start it checks the test body at PA 0xf10000, which is in the
 * default range that activates the page: every word must be 0 (the first
 * start) or the original instruction (after QEMU undid the patches at
 * reset). Assembled with --defsym LOW=1 (kvm-magic-fw-low.elf) it uses
 * PA 0x2000 instead, in the range of the vectors, which QEMU must also
 * undo at a reset. Then it puts reporting stubs on the exception vectors,
 * copies the body there and runs it. The body sets SPRG0-3, SRR0/1, DAR
 * and DSISR with mtspr and reads them and the MSR back with mfspr and
 * mfmsr, in a loop with a running sum (phase 1). It then spins reading them, counting
 * its iterations (phase 2). Under KVM with magic-page every one of these
 * words traps once and becomes a load or store from the page.
 *
 * At PA 0xf30000, outside every range the test gives, the first start
 * leaves a decoy: the word that mfsprg0 r0 becomes for page 0xffffc000.
 * A reset that undoes patches outside the ranges changes it.
 *
 * The results, at PA 0x100000:
 *   +0x00 0x4d465731 ("MFW1") once started
 *   +0x04 starts
 *   +0x08 error bits, kept over a reset: 0x1 a value read back wrong in
 *         phase 1, 0x2 the sum wrong, 0x4 phase 2 read a wrong value,
 *         0x8 the body held other words at a start, 0x10 an exception,
 *         0x20 the decoy changed
 *   +0x0c the vector of an exception, and +0x14 its SRR0
 *   +0x10 phase 2 iterations, +0x18 phase 1 iterations, both per start
 *   +0x1c words in the body that were neither 0 nor the original
 *   +0x20 the value that phase 2 read wrong
 */
	.section .text
	.globl _start
	.set RES, 0x10		/* result block: lis rX,RES */
	.set BODY, 0xf1		/* lis rX,BODY: 0xf10000 */
	.set LOOPS, 64
	.set DECOY, 0xf3	/* lis rX,DECOY: 0xf30000 */

	.org 0
	.long 0
	.org 0x100
_start:
	li 3,0x1000		/* MSR ME only: vectors at 0, no FP */
	mtmsr 3
	isync
	lis 20,RES
	lis 3,0x4d46
	ori 3,3,0x5731
	stw 3,0(20)
	lwz 3,4(20)
	addi 3,3,1
	stw 3,4(20)
	li 3,0
	stw 3,0x10(20)
	stw 3,0x18(20)
	bl 1f
1:	mflr 6			/* 6: body in ROM */
	addi 6,6,body - 1b
.ifdef LOW
	li 5,0x2000		/* 5: body in RAM */
.else
	lis 5,BODY		/* 5: body in RAM */
.endif
	li 4,(body_end - body) / 4
	mtctr 4
	li 7,0			/* words that are neither 0 nor original */
	li 4,0
2:	lwzx 8,5,4
	cmpwi 8,0
	beq 3f
	lwzx 9,6,4
	cmpw 8,9
	beq 3f
	addi 7,7,1
3:	addi 4,4,4
	bdnz 2b
	stw 7,0x1c(20)
	cmpwi 7,0
	beq 4f
	lwz 3,8(20)
	ori 3,3,0x8
	stw 3,8(20)
	/* The decoy: put it there at the first start, check it later. */
4:	lis 3,DECOY
	lwz 4,0(3)
	lis 8,0x8000
	ori 8,8,0xc024		/* lwz 0,-0x3fdc(0) */
	cmpwi 4,0
	bne 25f
	stw 8,0(3)
	b 26f
25:	cmpw 4,8
	beq 26f
	lwz 3,8(20)
	ori 3,3,0x20
	stw 3,8(20)
	/* A stub on each vector from 0x200 to 0x1700, its number in it. */
26:	bl 5f
5:	mflr 9
	addi 9,9,stub - 5b
	li 10,0x200
6:	li 4,0
7:	lwzx 3,9,4
	cmpwi 4,4		/* the second word is li 4,0: put the vector in */
	bne 8f
	or 3,3,10
8:	stwx 3,10,4
	addi 4,4,4
	cmpwi 4,stub_end - stub
	blt 7b
	addi 10,10,0x100
	cmpwi 10,0x1800
	blt 6b
	/* The body, then the caches for it and the stubs. */
	li 4,(body_end - body) / 4
	mtctr 4
	li 4,0
9:	lwzx 3,6,4
	stwx 3,5,4
	addi 4,4,4
	bdnz 9b
	li 3,0
	li 4,0x2000
10:	dcbst 0,3
	sync
	icbi 0,3
	addi 3,3,32
	cmpw 3,4
	blt 10b
	li 4,(body_end - body + 31) / 32
	mtctr 4
	mr 3,5
11:	dcbst 0,3
	sync
	icbi 0,3
	addi 3,3,32
	bdnz 11b
	sync
	isync
	mtctr 5
	bctr

/* Exception stub: note the vector and SRR0, set 0x10, stop. */
stub:
	lis 3,RES
	li 4,0
	stw 4,0xc(3)
	mfsrr0 4
	stw 4,0x14(3)
	lwz 4,8(3)
	ori 4,4,0x10
	stw 4,8(3)
12:	b 12b
stub_end:

/* Position independent, run from 0xf10000 (0x2000 with LOW). */
body:
	lis 20,RES
	li 22,0x1000		/* the MSR set above */
	lis 24,0x1234
	ori 24,24,0x5670
	li 28,0
	li 29,0
	li 3,LOOPS
	mtctr 3
13:	addi 24,24,1
	mr 0,24
	addi 31,24,0x100
	addi 5,24,0x200
	addi 6,24,0x300
	addi 7,24,0x400
	addi 8,24,0x500
	addi 10,24,0x600
	addi 11,24,0x700
	mtspr 272,0
	mtspr 273,31
	mtspr 274,5
	mtspr 275,6
	mtspr 26,7
	mtspr 27,8
	mtspr 19,10
	mtspr 18,11
	mfspr 12,272
	mfspr 13,273
	mfspr 14,274
	mfspr 15,275
	mfspr 16,26
	mfspr 17,27
	mfspr 18,19
	mfspr 0,18
	mfmsr 19
	cmpw 12,24
	bne 20f
	cmpw 13,31
	bne 20f
	cmpw 14,5
	bne 20f
	cmpw 15,6
	bne 20f
	cmpw 16,7
	bne 20f
	cmpw 17,8
	bne 20f
	cmpw 18,10
	bne 20f
	cmpw 0,11
	bne 20f
	cmpw 19,22
	bne 20f
	add 28,28,12
	add 28,28,13
	add 28,28,14
	add 28,28,15
	add 28,28,16
	add 28,28,17
	add 28,28,18
	add 28,28,0
	add 28,28,19
	add 29,29,24
	add 29,29,31
	add 29,29,5
	add 29,29,6
	add 29,29,7
	add 29,29,8
	add 29,29,10
	add 29,29,11
	add 29,29,22
	cmpw 28,29
	bne 21f
	lwz 3,0x18(20)
	addi 3,3,1
	stw 3,0x18(20)
	bdnz 13b
	/* Phase 2: the values must stay, through a migration too. */
14:	mfspr 12,272
	cmpw 12,24
	bne 22f
	mfspr 12,273
	cmpw 12,31
	bne 22f
	mfspr 12,274
	cmpw 12,5
	bne 22f
	mfspr 12,275
	cmpw 12,6
	bne 22f
	mfspr 12,26
	cmpw 12,7
	bne 22f
	mfspr 12,27
	cmpw 12,8
	bne 22f
	mfspr 12,19
	cmpw 12,10
	bne 22f
	mfspr 12,18
	cmpw 12,11
	bne 22f
	mfmsr 12
	cmpw 12,22
	bne 22f
	lwz 3,0x10(20)
	addi 3,3,1
	stw 3,0x10(20)
	b 14b
20:	li 4,0x1
	b 23f
21:	li 4,0x2
	b 23f
22:	stw 12,0x20(20)
	li 4,0x4
23:	lwz 3,8(20)
	or 3,3,4
	stw 3,8(20)
24:	b 24b
body_end:
