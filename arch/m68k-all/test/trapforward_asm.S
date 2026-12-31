/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Instructions that raise one exception each, and the tc_TrapCode handler
    for trapforward.c. A 68060 lacks the 64-bit divide, chk2, FTRAPcc and
    fetox, which 680x0.library emulates.
*/

	.text

/* tc_TrapCode: entered in supervisor mode with the trap number on top of
   the exception frame. Counts the traps, and on a 68060 records whether the
   FPU state frame was left exceptional, setting it to idle so the next FPU
   instruction does not trap again. */
	.globl	trap_handler
trap_handler:
	move.l	%sp@+,trap_vector
	addq.l	#1,trap_count
	tst.b	trap_check_fpu060
	beq.s	1f
	fsave	%sp@-
	cmp.b	#0xe0,%sp@(2)		/* exceptional frame */
	bne.s	2f
	st	trap_fpu_exceptional
	move.w	#0x6000,%sp@(2)		/* idle frame */
2:	frestore %sp@+
1:	rte

	.globl	divu64_by_zero
divu64_by_zero:
	move.l	%d2,%sp@-
	moveq	#0,%d0
	moveq	#1,%d1
	moveq	#0,%d2
	divu.l	%d2,%d1:%d0
	move.l	%sp@+,%d2
	rts

	.globl	chk2_out_of_bounds
chk2_out_of_bounds:
	moveq	#20,%d0
	chk2.l	%pc@(chk2_bounds),%d0
	rts

	.globl	ftrapeq_true
ftrapeq_true:
	ftst.l	#0
	ftrapeq
	rts

	.globl	ftrapne_false
ftrapne_false:
	ftst.l	#0
	ftrapne
	rts

	.globl	fmul_overflow
fmul_overflow:
	fmove.l	%fpcr,%d1
	fmove.x	%pc@(ldbl_max),%fp0
	fmove.l	#0x1000,%fpcr		/* enable OVFL */
	fmul.x	%fp0,%fp0
	fmove.l	%d1,%fpcr
	rts

	.globl	fetox_overflow
fetox_overflow:
	fmove.l	%fpcr,%d1
	fmove.l	#100000,%fp0
	fmove.l	#0x1000,%fpcr		/* enable OVFL */
	fetox.x	%fp0
	fmove.l	%d1,%fpcr
	rts

	.balign	4
chk2_bounds:
	.long	0,10
ldbl_max:
	.long	0x7ffe0000,0xffffffff,0xffffffff
