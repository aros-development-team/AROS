/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    BCM27xx SoC-common platform support for AArch64, shared between the
    legacy interrupt controller Pis (bcm2708/2836/2837) and the GIC based
    Pi 4 and 5. Implemented in platform_bcm27xx.c.
*/

#ifndef KERNEL_BCM27XX_H
#define KERNEL_BCM27XX_H

#include <exec/types.h>

#include <inttypes.h>

void bcm27xx_init(APTR, APTR);
void bcm27xx_init_cpu(APTR, APTR);
void bcm27xx_fiq_process(void);
void bcm27xx_send_ipi(uint32_t, uint32_t, uint32_t);
#if defined(__AROSEXEC_SMP__)
void bcm27xx_init_cntp_timer(void);
#endif
uint64_t bcm27xx_get_time(void);
void bcm27xx_toggle_led(int, int);
void bcm27xx_ser_putc(uint8_t);
int bcm27xx_ser_getc(void);
void bcm27xx_reset(void);
void bcm27xx_poweroff(void);

#endif /* KERNEL_BCM27XX_H */
