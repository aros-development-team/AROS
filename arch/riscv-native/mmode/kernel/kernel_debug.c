/*
    Copyright (c) 2026, The AROS Development Team. All rights reserved.

    Desc: Kernel debug output for the machine-mode RISC-V platforms,
          on the platform's polled UART (krnUartPutC), and the
          string and number output the boot code prints with.
*/

#include <aros/kernel.h>
#include <inttypes.h>

#include <kernel_base.h>
#include <kernel_debug.h>

#include "kernel_intern.h"

int krnPutC(int chr, struct KernelBase *KernelBase)
{
    /* 0x03 is the "disable debug output" marker used by other ports */
    if (chr != 0x03)
        krnUartPutC(chr);

    return 1;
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
