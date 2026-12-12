/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: M-mode entry point for the virt-riscv target.

    QEMU's virt machine with -bios none starts every hart in M-mode at
    0x80000000 (whatever the ELF entry says), with
        a0 = hart id
        a1 = physical address of the device tree blob
    Hart 0 boots AROS; any other hart parks. Adapted from
    arch/riscv64-sbi/kernel/startup.S (no boot image header, M CSRs,
    32-bit stores).
*/

#include <aros/config.h>

	.section .aros.init,"ax"
	.globl	_start
	.type	_start,%function
_start:
	/* No interrupts until the dispatcher exists */
	csrw	mie, zero
	csrci	mstatus, 0x8		/* MSTATUS_MIE */

	bnez	a0, __hart_park

.option push
.option norelax
	la	gp, __global_pointer$
.option pop

	la	sp, __boot_stack_end

	/* Traps go to the dispatcher in direct mode (4-byte aligned) */
	la	t0, __trap_entry
	csrw	mtvec, t0

	/* FPU state on (ilp32d code may use FP registers anywhere); vector
	   state stays off, the scheduler tracks it per task */
	li	t0, 0x2000		/* RV_STATUS_FS_INITIAL */
	csrs	mstatus, t0

	/* Clear .bss (the ldscript 4-aligns __bss_start/__bss_end) */
	la	t0, __bss_start
	la	t1, __bss_end
1:	bgeu	t0, t1, 2f
	sw	zero, 0(t0)
	addi	t0, t0, 4
	j	1b
2:
	/* kernel_cstart(hartid, fdt): a0/a1 still hold QEMU's values */
	call	kernel_cstart

	.balign	4
__hart_park:
3:	wfi
	j	3b

	.section .bss
	.balign	16
__boot_stack:
	.space	65536
__boot_stack_end:
