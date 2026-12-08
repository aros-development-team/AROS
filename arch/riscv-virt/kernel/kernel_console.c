/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Polled 16550 console for the virt-riscv target (QEMU virt's
          ns16550a at 0x10000000, byte-wide registers).

    Every debug path ends here: bug() and KrnPutChar() through krnPutC()
    (kernel_debug.c), exec's RawPutChar() through KrnPutChar(), alerts
    through krnPutC(). Adapted from arch/riscv64-sbi/kernel/
    kernel_console.c (SBI calls replaced by the UART, 32-bit helpers).
*/

#include <inttypes.h>

#include "kernel_intern.h"

#define UART_BASE   0x10000000UL
#define UART_RBR    0       /* receive buffer (read)        */
#define UART_THR    0       /* transmit holding (write)     */
#define UART_LSR    5       /* line status                  */
#define LSR_DR      0x01    /* data ready                   */
#define LSR_THRE    0x20    /* transmit holding empty       */

static inline volatile uint8_t *uart_reg(int r)
{
    return (volatile uint8_t *)(UART_BASE + r);
}

static void uart_tx(char c)
{
    while (!(*uart_reg(UART_LSR) & LSR_THRE))
        ;
    *uart_reg(UART_THR) = (uint8_t)c;
}

void krnUartPutC(char c)
{
    if (c == '\n')
        uart_tx('\r');
    uart_tx(c);
}

/* The next console character, or -1 if none is pending */
int krnUartGetC(void)
{
    if (*uart_reg(UART_LSR) & LSR_DR)
        return *uart_reg(UART_RBR);
    return -1;
}

void krnUartPutStr(const char *s)
{
    while (*s)
        krnUartPutC(*s++);
}

static void put_hex(uint32_t val, int digits)
{
    static const char hexchars[] = "0123456789abcdef";
    int i;

    for (i = digits - 1; i >= 0; i--)
        krnUartPutC(hexchars[(val >> (i * 4)) & 0xF]);
}

void krnUartPutHex(uint32_t val)
{
    krnUartPutStr("0x");
    put_hex(val, 8);
}

void krnUartPutHex64(uint64_t val)
{
    krnUartPutStr("0x");
    put_hex((uint32_t)(val >> 32), 8);
    krnUartPutC('_');
    put_hex((uint32_t)val, 8);
}

void krnUartPutHex8(unsigned char val)
{
    put_hex(val, 2);
}

void krnUartPutDec(uint32_t val)
{
    char buf[11];
    int i = 10;

    buf[i] = '\0';
    do
    {
        buf[--i] = '0' + (val % 10);
        val /= 10;
    } while (val && i > 0);

    krnUartPutStr(&buf[i]);
}
