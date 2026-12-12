/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: Call a function on a stack in internal SRAM.

    While the L2 cache is suspended, flash and PSRAM cannot be reached, and
    a task's stack is usually in PSRAM. Code that runs in such a window and
    needs a stack of its own (the ROM's flash routines push frames) is
    called through here with a stack that lives in .sramdata.

    int krnP4CallOnStack(int (*fn)(unsigned long), unsigned long arg,
                         void *stacktop);

    In .sramtext, like everything that may run while the cache is off.
    Interrupts must be masked by the caller: a trap taken on the borrowed
    stack would be served on it.
*/

    .section .sramtext.callonstack, "ax", @progbits
    .globl  krnP4CallOnStack
    .type   krnP4CallOnStack, @function
    .p2align 2
krnP4CallOnStack:
    mv      t0, sp              /* the caller's stack, kept on the new one */
    mv      sp, a2
    addi    sp, sp, -16
    sw      ra, 12(sp)
    sw      t0, 8(sp)
    mv      t1, a0
    mv      a0, a1
    jalr    ra, t1, 0
    lw      t0, 8(sp)
    lw      ra, 12(sp)
    mv      sp, t0
    ret
    .size   krnP4CallOnStack, . - krnP4CallOnStack
