/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Machine-specific kernel definitions for the rp2350-riscv target.

    Replaces rom/kernel/kernel_arch.h, whose defaults turn the interrupt
    controller calls into no-ops.
*/

#ifndef KERNEL_ARCH_H
#define KERNEL_ARCH_H

#include <kernel_cpu.h>        /* riscv-native's */
#include <kernel_irqtypes.h>   /* irqid_t - this header may be reached without kernel_base.h */

#include "hardware.h"

/* Interrupt numbers are the lines of Hazard3's controller (Xh3irq) */
#define IRQ_COUNT       RP2350_IRQ_COUNT
#define HW_IRQ_COUNT    IRQ_COUNT

/* Interrupt controller, over Xh3irq (kernel_irq.c) */
extern void ictl_enable_irq(irqid_t irq, struct KernelBase *KernelBase);
extern void ictl_disable_irq(irqid_t irq, struct KernelBase *KernelBase);

#endif /* KERNEL_ARCH_H */
