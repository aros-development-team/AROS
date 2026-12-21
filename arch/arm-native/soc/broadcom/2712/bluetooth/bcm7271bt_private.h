/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Private state for bcm7271bt.resource: the BCM2712's UARTA, a
    16550-compatible "brcm,bcm7271-uart" wired to the on-board Bluetooth
    controller on the Raspberry Pi 5 and 500.
*/

#ifndef BCM7271BT_PRIVATE_H_
#define BCM7271BT_PRIVATE_H_

#include <exec/nodes.h>
#include <exec/semaphores.h>
#include <exec/types.h>

/* Physical, above 4 GB: keep in IPTR. */
#define BCM2712_UARTA_BASE      0x107D50C000ULL
#define BCM2712_GIO_BASE        0x107D508500ULL

#define IRQ_BCM2712_UARTA       308     /* GIC SPI 276 + 32 */
#define UARTA_CLOCK_HZ          96000000

/* 16550 registers, reg-shift 2 */
#define UART_RBR                0x00    /* DLAB=0, read */
#define UART_THR                0x00    /* DLAB=0, write */
#define UART_DLL                0x00    /* DLAB=1 */
#define UART_IER                0x04
#define UART_DLM                0x04    /* DLAB=1 */
#define UART_IIR                0x08    /* read */
#define UART_FCR                0x08    /* write */
#define UART_LCR                0x0c
#define UART_MCR                0x10
#define UART_LSR                0x14

#define UART_IER_RDI            0x01    /* data available and timeout */
#define UART_IIR_ID             0x0f
#define UART_IIR_RX_TIMEOUT     0x0c
#define UART_FCR_ENABLE         0x01
#define UART_FCR_CLEAR_RX       0x02
#define UART_FCR_CLEAR_TX       0x04
#define UART_FCR_RX_HALF        0x80    /* trigger level 8 of 16 */
#define UART_LCR_WLEN8          0x03
#define UART_LCR_DLAB           0x80
#define UART_MCR_DTR            0x01
#define UART_MCR_RTS            0x02
#define UART_MCR_OUT2           0x08
#define UART_MCR_AFE            0x20    /* hardware RTS/CTS */
#define UART_LSR_DR             0x01
#define UART_LSR_OE             0x02
#define UART_LSR_ERR            0x1e    /* OE PE FE BI */
#define UART_LSR_THRE           0x20
#define UART_LSR_TEMT           0x40

/* The minimum 16550 FIFO, written in one go once THRE says it is empty. */
#define UART_TX_BURST           16
#define UARTA_DT_REG            0x7d50c000  /* "reg" in the DT */

#define BCM7271BT_RX_RING       8192    /* see pl011bt_private.h */
#define BCM7271BT_WAIT_LIMIT    1000000

struct BCM7271BTBase
{
    struct Node                 bt_Node;
    struct SignalSemaphore      bt_Sem;
    IPTR                        bt_Base;
    ULONG                       bt_Caps;
    APTR                        bt_Owner;
    ULONG                       bt_Baud;
    ULONG                       bt_TXCredit;        /* FIFO room left */
    ULONG                       bt_RXErrors;
    ULONG                       bt_PowerPin;        /* BT_ON on the GIO */
    BOOL                        bt_PowerLow;
    BOOL                        bt_D0;              /* pinctrl layout */

    /* Ring as in pl011bt: the handler owns the head, the reader the tail. */
    volatile ULONG              bt_RXHead;
    volatile ULONG              bt_RXTail;
    volatile ULONG              bt_RXDropped;
    APTR                        bt_RXIRQ;
    struct Task * volatile      bt_RXTask;
    volatile ULONG              bt_RXSigMask;
    UBYTE                       bt_RXRing[BCM7271BT_RX_RING];
};

#endif /* BCM7271BT_PRIVATE_H_ */
