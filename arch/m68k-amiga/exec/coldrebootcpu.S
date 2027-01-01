/*
    Copyright (C) 2027, The AROS Development Team. All rights reserved.

    Desc: Leave the CPU as the ROM start code expects it, then reset.
*/

#include "aros/m68k/asm.h"
#include <hardware/cpu/cpu_m68k.h>

/*
 * Entered through Supervisor() from ColdReboot(). RESET leaves the state of
 * the CPU alone, but the MMU tables, the vector table and cached data may be
 * in Zorro RAM, which RESET removes, and the ROM start code runs before it
 * sets VBR, CACR and the MMU itself. So write back and disable the caches,
 * switch the MMU off and clear VBR first. This code and the reset code are
 * mapped one to one, and nothing after the MMU is off uses memory.
 */
	.text
	.balign 4
	.globl	Exec_ColdRebootCode

Exec_ColdRebootCode:
	or.w	#0x0700,%sr
	move.l	4.w,%a6
	move.w	AttnFlags(%a6),%d1
	moveq	#0,%d0
	btst	#AFB_68010,%d1
	beq.s	9f			/* 68000: nothing to switch off */
	btst	#AFB_68020,%d1
	beq.s	8f			/* 68010: VBR only */
	btst	#AFB_68040,%d1
	beq.s	3f
	btst	#AFB_68080,%d1
	bne.s	2f			/* 68080: no MMU */

	/* 68040 and 68060 */
	.chip	68040
	cpusha	%bc
	movec	%d0,%cacr
	cinva	%bc
	movec	%d0,%tc
	pflusha
	movec	%d0,%itt0
	movec	%d0,%itt1
	movec	%d0,%dtt0
	movec	%d0,%dtt1
	bra.s	8f

3:	btst	#AFB_68030,%d1
	beq.s	2f			/* 68020 */

	/* 68030: only if the MMU is on, as an EC030 has none */
	.chip	68030
	subq.l	#4,%sp
	pmove	%tc,(%sp)
	tst.l	(%sp)			/* bit 31: translation enabled */
	bpl.s	1f
	clr.l	(%sp)
	pmove	(%sp),%tt0
	pmove	(%sp),%tt1
	pmove	(%sp),%tc
	pflusha
1:	addq.l	#4,%sp

2:	.chip	68020
	movec	%d0,%cacr		/* 68020/030 caches are write-through */
8:	.chip	68010
	movec	%d0,%vbr
9:	.chip	68000
	jmp	Exec_MagicResetCode
