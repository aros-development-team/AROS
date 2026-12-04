/*
    Copyright (C) 2015-2026, The AROS Development Team. All rights reserved.
*/

#ifndef GPIO_PRIVATE_H_
#define GPIO_PRIVATE_H_

#include <exec/nodes.h>
#include <exec/semaphores.h>
#include <inttypes.h>

/* RP1 bank 0: GPIO 0-27, the 40-pin header */
#define GPIO_INT_PINS           28

struct GPIOBase {
    struct Node		        gpio_Node;
    struct SignalSemaphore      gpio_Sem;
    IPTR		        gpio_periiobase;
    IPTR                        gpio_rp1_bar1;      /* RP1 window, 0 until rp1.resource has one */
    BOOL                        gpio_is2712;
};

#define ARM_PERIIOBASE GPIOBase->gpio_periiobase
#include <hardware/bcm2708.h>

/* RP1 (Raspberry Pi 5) GPIO bank 0, offsets in BAR1 */
#define RP1_IO_BANK0            0x0D0000
#define RP1_SYS_RIO0            0x0E0000
#define RP1_PADS_BANK0          0x0F0004
#define RP1_ALIAS_SET           0x2000
#define RP1_ALIAS_CLR           0x3000

#define RP1_GPIO_CTRL(n)        ((n) * 8 + 4)
#define  RP1_CTRL_FUNCSEL_MASK  0x1F
#define  RP1_CTRL_OVER_MASK     (0xF << 12)     /* OUTOVER, OEOVER */
#define RP1_FSEL_RIO            5

#define RP1_RIO_OUT             0x00
#define RP1_RIO_OE              0x04
#define RP1_RIO_IN              0x08

#define RP1_PAD_PULL_MASK       (3 << 2)
#define RP1_PAD_PULL_DOWN       (1 << 2)
#define RP1_PAD_PULL_UP         (2 << 2)
#define RP1_PAD_IN_EN           (1 << 6)
#define RP1_PAD_OUT_DIS         (1 << 7)

#endif /* GPIO_PRIVATE_H_ */
