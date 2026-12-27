/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Enter the no-return reset path on an internal SRAM stack.
*/

    .option norelax
    .section .sramtext.reset_entry,"ax",@progbits
    .balign 4
    .globl krnP4Reset
    .type krnP4Reset, @function
krnP4Reset:
    csrci mstatus, 8
    /* A second reboot caller must not run on the same SRAM stack. */
    la t0, .Lreset_claim
    li t1, 1
    amoswap.w.aq t1, t1, (t0)
    bnez t1, .Lreset_park
    la sp, .Lreset_stack_top
    tail krnP4ResetOnStack
.Lreset_park:
    wfi
    j .Lreset_park
    .size krnP4Reset, . - krnP4Reset

    .section .bss.p4_reset_stack,"aw",@nobits
    .balign 4
.Lreset_claim:
    .space 4
    .balign 16
    .space 2048
.Lreset_stack_top:
