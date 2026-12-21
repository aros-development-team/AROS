/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.
    $Id$

    Desc: Trap entry for the native riscv platforms, RV32 and RV64, in
          the kernel's privilege mode (asm/riscv/csr.h's RV_* names).

    Saves the interrupted state as a struct ExceptionContext
    (see aros/riscv/cpucontext.h) on the current stack - on SMP, a
    trap from task context first moves to the hart's own stack - and calls
    krnPlatformTrapHandler(ctx, cause, tval). On return the (possibly
    modified) context is restored and execution resumes via the mode's
    trap return (sret or mret).

    Frame layout (16-byte aligned; 272 bytes on RV64, 144 on RV32),
    in register-sized slots (SZREG):
      0-28:   x[29]  ra,sp,t0,t1,t2,fp,s1,a0-a7,s2-s11,t3-t6
      29:     pc     (the mode's epc)
      30:     sr     (the mode's status - carries the per-task FS dirty
                      state and the pre-trap interrupt enable)
      31:     Flags  (a ULONG)
      32:     fpuContext
      33:     vecContext

    gp and tp are kernel-owned and are deliberately not part of the
    context (matching RISCV_REGSAVE_CNT).
*/

#include <aros/config.h>
#include <aros/riscv/xlen.h>
#include <asm/riscv/csr.h>
#include "tls.h"

#define CTX(n)          ((n) * SZREG)
#define CTX_PC          CTX(29)
#define CTX_SR          CTX(30)
#define CTX_FLAGS       CTX(31)
#define CTX_FPU         CTX(32)
#define CTX_VEC         CTX(33)
#define FRAME           ((CTX(34) + 15) & ~15)

/* The nesting depth is a 32-bit int: RV64 adds to it with addiw */
#if __riscv_xlen == 64
#define ADDI32          addiw
#elif __riscv_xlen == 32
#define ADDI32          addi
#else
#error "traps.S: __riscv_xlen must be 32 or 64"
#endif

	.text
#if defined(__AROSPLATFORM_RISCV_MMODE__)
	/* CLIC machine-mode entries use mtvec[XLEN-1:6] as the base. */
	.balign	64
#else
	.balign	4
#endif
	.globl	__trap_entry
	.type	__trap_entry,%function
__trap_entry:
#if defined(__AROSEXEC_SMP__)
	/* A trap taken in task context (nesting depth 0) moves to this hart's
	   own stack (TLS StackTop), as x86_64 (TSS rsp0) and aarch64 (SP_EL1)
	   take theirs on a per-CPU stack. The frame and the whole dispatch then
	   never touch the task's stack: a task that removes itself has its
	   stack freed by the service task on another CPU as soon as it marks
	   itself TS_INVALID, while it is still on its way out through here.
	   A nested trap stays on the stack it interrupted. */
	csrw	RV_CSR_SCRATCH, t0
	mv	t0, sp
	lw	sp, TLS_TRAPDEPTH_OFFSET(tp)
	bnez	sp, 1f
	REG_L	sp, TLS_STACKTOP_OFFSET(tp)
	j	2f
1:	mv	sp, t0
2:	addi	sp, sp, -FRAME
	REG_S	t0, CTX(1)(sp)		/* interrupted sp */
	csrr	t0, RV_CSR_SCRATCH
	REG_S	ra, CTX(0)(sp)
	REG_S	t0, CTX(2)(sp)
#else
	addi	sp, sp, -FRAME
	REG_S	ra, CTX(0)(sp)
	REG_S	t0, CTX(2)(sp)
#endif
	REG_S	t1, CTX(3)(sp)
	REG_S	t2, CTX(4)(sp)
	REG_S	s0, CTX(5)(sp)
	REG_S	s1, CTX(6)(sp)
	REG_S	a0, CTX(7)(sp)
	REG_S	a1, CTX(8)(sp)
	REG_S	a2, CTX(9)(sp)
	REG_S	a3, CTX(10)(sp)
	REG_S	a4, CTX(11)(sp)
	REG_S	a5, CTX(12)(sp)
	REG_S	a6, CTX(13)(sp)
	REG_S	a7, CTX(14)(sp)
	REG_S	s2, CTX(15)(sp)
	REG_S	s3, CTX(16)(sp)
	REG_S	s4, CTX(17)(sp)
	REG_S	s5, CTX(18)(sp)
	REG_S	s6, CTX(19)(sp)
	REG_S	s7, CTX(20)(sp)
	REG_S	s8, CTX(21)(sp)
	REG_S	s9, CTX(22)(sp)
	REG_S	s10, CTX(23)(sp)
	REG_S	s11, CTX(24)(sp)
	REG_S	t3, CTX(25)(sp)
	REG_S	t4, CTX(26)(sp)
	REG_S	t5, CTX(27)(sp)
	REG_S	t6, CTX(28)(sp)
	/* interrupted sp, pc and status */
#if !defined(__AROSEXEC_SMP__)
	addi	t0, sp, FRAME
	REG_S	t0, CTX(1)(sp)
#endif
	csrr	t0, RV_CSR_EPC
	REG_S	t0, CTX_PC(sp)
	csrr	t0, RV_CSR_STATUS
	REG_S	t0, CTX_SR(sp)
	/* Flags / context pointers */
	sw	zero, CTX_FLAGS(sp)
	REG_S	zero, CTX_FPU(sp)
	REG_S	zero, CTX_VEC(sp)

	mv	a0, sp			/* ctx    */
	csrr	a1, RV_CSR_CAUSE
	csrr	a2, RV_CSR_TVAL
	call	krnPlatformTrapHandler

	/* restore (the handler may have modified the context).

	   Force the interrupt enable off for the whole restore first. This
	   sequence is not re-entrant: an interrupt taken part-way through it
	   (once the status, and with it the enable, has been reloaded from the
	   frame) is saved with an epc pointing inside this code. Resuming that
	   half-restored context re-runs the "load sp" below with a stale sp,
	   walking sp up off the top of the task's stack a frame at a time until
	   a load reads adjacent memory as the context. It could also reschedule
	   (the nesting depth is briefly 1 again), propagating the bad context
	   into a task's saved frame. Hold the enable clear until the closing
	   trap return, which restores the task's real interrupt enable from the
	   frame's previous-enable bit. */
	csrci	RV_CSR_STATUS, RV_STATUS_IE
	REG_L	t0, CTX_PC(sp)
	csrw	RV_CSR_EPC, t0
	/* restore the status from the context: carries the task's FS state
	   and its pre-trap interrupt enable for the trap return. Mask the
	   enable out of the reloaded value so it stays clear across the
	   register restore below. */
	REG_L	t0, CTX_SR(sp)
	andi	t0, t0, ~RV_STATUS_IE
	csrw	RV_CSR_STATUS, t0
	REG_L	ra, CTX(0)(sp)
	REG_L	t2, CTX(4)(sp)
	REG_L	s0, CTX(5)(sp)
	REG_L	s1, CTX(6)(sp)
	REG_L	a0, CTX(7)(sp)
	REG_L	a1, CTX(8)(sp)
	REG_L	a2, CTX(9)(sp)
	REG_L	a3, CTX(10)(sp)
	REG_L	a4, CTX(11)(sp)
	REG_L	a5, CTX(12)(sp)
	REG_L	a6, CTX(13)(sp)
	REG_L	a7, CTX(14)(sp)
	REG_L	s2, CTX(15)(sp)
	REG_L	s3, CTX(16)(sp)
	REG_L	s4, CTX(17)(sp)
	REG_L	s5, CTX(18)(sp)
	REG_L	s6, CTX(19)(sp)
	REG_L	s7, CTX(20)(sp)
	REG_L	s8, CTX(21)(sp)
	REG_L	s9, CTX(22)(sp)
	REG_L	s10, CTX(23)(sp)
	REG_L	s11, CTX(24)(sp)
	REG_L	t3, CTX(25)(sp)
	REG_L	t4, CTX(26)(sp)
	REG_L	t5, CTX(27)(sp)
	REG_L	t6, CTX(28)(sp)
	/* Release the in-trap nesting depth here, at the very end of the exit,
	   rather than in krnTrapHandler(): the depth must stay elevated across
	   this whole restore so that a trap taken mid-exit still counts as
	   nested and cannot enter the scheduler and snapshot this half-restored
	   exit state as a task context. t0/t1 are still scratch (restored just
	   below, before sp). */
#if defined(__AROSEXEC_SMP__)
	/* per hart, in the TLS tp points to */
	lw	t1, TLS_TRAPDEPTH_OFFSET(tp)
	ADDI32	t1, t1, -1
	sw	t1, TLS_TRAPDEPTH_OFFSET(tp)
#else
	la	t0, __riscv_trap_depth
	lw	t1, 0(t0)
	ADDI32	t1, t1, -1
	sw	t1, 0(t0)
#endif
	REG_L	t1, CTX(3)(sp)
	REG_L	t0, CTX(2)(sp)
	/* Load sp last, directly from the context - the dispatcher may
	   have switched the frame to a different task */
	REG_L	sp, CTX(1)(sp)
	RV_TRAP_RET
