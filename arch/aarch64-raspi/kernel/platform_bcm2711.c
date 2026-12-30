/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    BCM2711 (Raspberry Pi 4) platform support for AArch64.

    The Pi 4 differs from the Pi 2/3 (bcm2708/2836/2837) in two ways that
    matter to the kernel: the peripheral base moves to 0xFE000000 (low-
    peripheral mode) and interrupts are delivered by a real ARM GIC-400
    (GICv2) instead of the legacy Broadcom controller. The mailbox,
    framebuffer and PL011 are the same peripherals at the new base, so this
    file reuses bcm2708's SoC-common code with the generic GIC-400 driver
    and the ARM generic timer (CNTP, PPI 30).
*/

#include <aros/kernel.h>
#include <aros/symbolsets.h>

#include "kernel_base.h"

#include <proto/kernel.h>
#include <proto/exec.h>

#include <inttypes.h>
#include <hardware/intbits.h>

#include "kernel_intern.h"
#include "kernel_debug.h"
#include "kernel_cpu.h"
#include "kernel_interrupts.h"
#include "kernel_intr.h"
#include "kernel_fb.h"
#include "tls.h"
#include "io.h"

#include "exec_platform.h"

/* SoC-common bits shared with the Pi 2/3 (platform_bcm27xx.c) */
#include "bcm27xx.h"
#include "gic400.h"
#include "gentimer.h"

/* GIC-400, Pi 4 fixed physical addresses */
#define GICD_BASE   0xFF841000UL
#define GICC_BASE   0xFF842000UL

/* ------------------------------- probe ------------------------------- */

static IPTR bcm2711_probe(struct ARM_Implementation *krnARMImpl, struct TagItem *msg)
{
    void *bootPutC = NULL;

    while (msg->ti_Tag != TAG_DONE)
    {
        switch (msg->ti_Tag)
        {
        case KRN_FuncPutC:
            bootPutC = (void *)msg->ti_Data;
            break;
        }
        msg++;
    }

    /* BCM2711 (Raspberry Pi 4) uses platform ID 0xc44 (set by the boot when
       the device tree reports a bcm2711). */
    if (krnARMImpl->ARMI_Platform != 0xc44)
        return FALSE;

    krnARMImpl->ARMI_PeripheralBase = (APTR)0xFE000000;
    krnARMImpl->ARMI_InitCore = &gic400_init_cpu;
    krnARMImpl->ARMI_SendIPI = &gic400_send_ipi;

    krnARMImpl->ARMI_GetTime = &bcm27xx_get_time;
    krnARMImpl->ARMI_InitTimer = &gentimer_init;
#if defined(__AROSEXEC_SMP__)
    krnARMImpl->ARMI_InitTimerCore = &gentimer_init_core;
#endif
    krnARMImpl->ARMI_LED_Toggle = &bcm27xx_toggle_led;
    krnARMImpl->ARMI_Reset = &bcm27xx_reset;
    krnARMImpl->ARMI_PowerOff = &bcm27xx_poweroff;

    krnARMImpl->ARMI_SerPutChar = &bcm27xx_ser_putc;
    krnARMImpl->ARMI_SerGetChar = &bcm27xx_ser_getc;

    if ((krnARMImpl->ARMI_PutChar = bootPutC) != NULL)
    {
        krnARMImpl->ARMI_PutChar(0xFF); /* Clear the display */
    }

    gic400_setbase(GICD_BASE, GICC_BASE);

    krnARMImpl->ARMI_IRQInit = &gic400_irq_init;
    krnARMImpl->ARMI_IRQEnable = &gic400_irq_enable;
    krnARMImpl->ARMI_IRQDisable = &gic400_irq_disable;
    krnARMImpl->ARMI_IRQProcess = &gic400_irq_process;
    krnARMImpl->ARMI_IRQSetTarget = &gic400_irq_settarget;
    krnARMImpl->ARMI_IRQTargets = GIC400_MAXCPUS;
    krnARMImpl->ARMI_IRQGetTarget = &gic400_irq_gettarget;

    krnARMImpl->ARMI_Init = &bcm27xx_init;

    return TRUE;
}

ADD2SET(bcm2711_probe, ARMPLATFORMS, 0);
