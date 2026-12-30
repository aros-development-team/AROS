/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Desc: GIC-400 (GICv2) driver.
*/

#ifndef KERNEL_GIC400_H
#define KERNEL_GIC400_H

#include <exec/types.h>

#include <inttypes.h>

#define GIC400_IPI_SGI  0

/* The CPU interfaces a GICv2 can have. A core beyond them gets no interrupts. */
#define GIC400_MAXCPUS  8

void gic400_setbase(uintptr_t dist, uintptr_t cpuif);
void gic400_init_core(void);
void gic400_init_cpu(APTR, APTR);

/* The ARMI_IRQ* hooks of a GIC platform */
void gic400_irq_init(void);
void gic400_irq_enable(int irq);
void gic400_irq_enable_trigger(int irq, int edge);
void gic400_irq_disable(int irq);
void gic400_irq_process(void);
void gic400_send_ipi(uint32_t, uint32_t);
void gic400_handle_ipi(void);

/*
 * Which core a shared interrupt (SPI) is delivered to. The caller of
 * gic400_irq_route() and gic400_irq_settarget() holds kb_IntrSpinLock in
 * write mode.
 */
void gic400_irq_route(int irq);
int gic400_irq_settarget(int irq, int cpu);
int gic400_irq_gettarget(int irq);

/*
 * What the dispatch loop calls for an interrupt it has acknowledged, in
 * place of krnRunIRQHandlers(): the handlers run only on the core the
 * interrupt is delivered to.
 */
struct KernelBase;
void gic400_run_irq(struct KernelBase *KernelBase, int irq);

#endif /* KERNEL_GIC400_H */
