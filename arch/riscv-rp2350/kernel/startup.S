/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: M-mode entry point for the rp2350-riscv target.

    The RP2350 boot ROM enters a RISC-V image at its lowest address
    (0x10000000 in flash, ldscript.lds) when the image carries no entry
    point item; a debugger load (ldscript-sram.lds) starts it at
    0x20000000. Either way _start comes first. Only hart 0 boots AROS.
    Adapted from arch/riscv-virt/kernel/startup.S: .data is copied from
    flash, no FS enable (Hazard3 has no F; riscv-native probes misa).
*/

#include <aros/config.h>

	.section .aros.init,"ax"
	.globl	_start
	.type	_start,%function
_start:
	/* No interrupts until the dispatcher exists: cleared rather than
	   left to their reset values */
	csrw	mie, zero
	csrci	mstatus, 0x8		/* MSTATUS_MIE */

	/* Traps go to the dispatcher in direct mode (4-byte aligned) */
	la	t0, __trap_entry
	csrw	mtvec, t0

	csrr	t0, mhartid
	bnez	t0, __hart_park

.option push
.option norelax
	la	gp, __global_pointer$
.option pop

	la	sp, __boot_stack_end

	/* Copy .data from its load address (the same address when the
	   whole image was loaded into SRAM) */
	la	t0, __data_load
	la	t1, __data_start
	la	t2, __data_end
	beq	t0, t1, 2f
1:	bgeu	t1, t2, 2f
	lw	t3, 0(t0)
	sw	t3, 0(t1)
	addi	t0, t0, 4
	addi	t1, t1, 4
	j	1b
2:
	/* Clear .bss (the ldscript 16-aligns __bss_start/__bss_end) */
	la	t0, __bss_start
	la	t1, __bss_end
3:	bgeu	t0, t1, 4f
	sw	zero, 0(t0)
	addi	t0, t0, 4
	j	3b
4:
	call	kernel_cstart

	.balign	4
__hart_park:
5:	wfi
	j	5b

/*
 * The boot ROM's minimal RISC-V IMAGE_DEF block (RP2350 datasheet
 * 5.9.5.2): it must lie within the first 4 KB of flash, and with no
 * entry point item the ROM enters the image at its lowest address.
 * ldscript.lds puts it right after this file's .aros.init.
 */
	.section .image_def, "a"
	.balign	4
	.word	0xffffded3		/* PICOBIN_BLOCK_MARKER_START */
	.word	0x11010142		/* IMAGE_TYPE: EXE, RISC-V, RP2350 */
	.word	0x000001ff		/* LAST item, size 1 word */
	.word	0x00000000		/* link to the next block: itself */
	.word	0xab123579		/* PICOBIN_BLOCK_MARKER_END */
