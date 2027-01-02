#ifndef __KERNEL_ARM_H
#define __KERNEL_ARM_H

#include <asm/cpu.h>

/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.

    AArch64 platform implementation interface.
    Named kernel_arm.h for compatibility with shared code.
*/

struct ARM_Implementation
{
    IPTR                ARMI_Family;
    IPTR                ARMI_Platform;
    APTR                ARMI_PeripheralBase;
    cpumask_t           ARMI_AffinityMask; // the cores that run, see kernel_cpumask.h
    void                (*ARMI_Init) (APTR, APTR);
    void                (*ARMI_InitCore) (APTR, APTR);
    void                (*ARMI_SendIPI) (uint32_t, uint32_t); // interrupts a CPU, by number, with IPI_* bits
    APTR                (*ARMI_InitTimer) (APTR);
    void                (*ARMI_InitTimerCore) (void); // arms the calling core's per-core scheduler heartbeat
    void                (*ARMI_Delay) (int);
    uint64_t            (*ARMI_GetTime) (void); // full 64-bit free-running µs counter, wrap-free
    void                (*ARMI_PutChar) (int);
    void                (*ARMI_SerPutChar) (uint8_t);
    int                 (*ARMI_SerGetChar) (void);
    void                (*ARMI_IRQInit) ();
    void                (*ARMI_IRQEnable) (int);
    void                (*ARMI_IRQDisable) (int);
    void                (*ARMI_IRQProcess) (void);
    int                 (*ARMI_IRQSetTarget) (int, int); // delivers an IRQ to a core, non-zero if done; unset: all IRQs stay on core 0
    uint32_t            ARMI_IRQTargets; // the CPUs below this number are those ARMI_IRQSetTarget can deliver to
    int                 (*ARMI_IRQGetTarget) (int); // the core an IRQ is delivered to, -1 if it is private to each core
    void                (*ARMI_FIQProcess) (void);
    void                (*ARMI_LED_Toggle) (int, int);
    void                (*ARMI_Reset) (void); // the platform's reset, SC_REBOOT
    void                (*ARMI_PowerOff) (void); // the platform's power off, SC_POWEROFF
    void                (*ARMI_Save_VFP_State) (void *);
    void                (*ARMI_Restore_VFP_State) (void *);
    void                (*ARMI_Init_VFP_State) (void *);
};

extern struct ARM_Implementation __arm_arosintern;

#define ARM_LED_ON              1
#define ARM_LED_OFF             0

#define ARM_LED_POWER           0
#define ARM_LED_ACTIVITY        1

#endif /* __KERNEL_ARM_H */
