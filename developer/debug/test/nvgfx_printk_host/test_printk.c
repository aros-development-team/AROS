/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host test of the kernel format language in nvgfx.hidd's printk. The
    expected results are those of Linux (Documentation/core-api/printk-formats).
    Run with "make check", or "make check-sanitize" for ASan and UBSan.
*/

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef unsigned char u8;
struct va_format { const char *fmt; va_list *va; };
#define IS_ERR(p)  ((unsigned long)(p) >= (unsigned long)-4095)
#define PTR_ERR(p) ((long)(p))

int vsnprintk(char *buf, size_t size, const char *fmt, va_list ap);
#include "printk.inc"

static int failed;

static void check(const char *want, const char *fmt, ...)
{
    char got[512];
    va_list ap;
    int len;

    va_start(ap, fmt);
    len = vsnprintk(got, sizeof(got), fmt, ap);
    va_end(ap);
    if (strcmp(got, want) || len != (int)strlen(want))
    {
        printf("FAILED \"%s\": got \"%s\", want \"%s\"\n", fmt, got, want);
        failed++;
    }
}

int main(void)
{
    u8 b[80];
    char all[3 * 64 + 1];
    int i;

    for (i = 0; i < 80; i++)
        b[i] = 0xa0 + i;
    for (i = 0; i < 64; i++)
        snprintf(all + 3 * i, 4, "%02x ", b[i]);
    all[3 * 64 - 1] = 0;

    /* the number of bytes in the format, as nouveau's DisplayPort code has it */
    check("status a0 a1 a2 a3 a4 a5 pc2 07", "status %6ph pc2 %02x", b, 7);
    check("a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 aa ab ac ad ae af", "%16ph", b);
    check("a0:a1:a2|a0-a1|a0a1a2", "%3phC|%2phD|%3phN", b, b, b);
    check("a0 5", "%ph %d", b, 5);
    check(all, "%64ph", b);
    check(all, "%65ph", b);
    check(all, "%4000000000ph", b);

    /* and as an argument */
    check("a0 a1 a2 5", "%*ph %d", 3, b, 5);
    check("a0:a1 5", "%*phC %d", 2, b, 5);
    check(" 5", "%*ph %d", 0, b, 5);
    check(all, "%*ph", 80, b);

    /* other conversions with a width keep it */
    check("[   5] [005] [  ab] [ab  ]", "[%4d] [%03d] [%4s] [%-4s]", 5, 5, "ab", "ab");
    check("[  7] [00ff]", "[%*d] [%04hx]", 3, 7, 0xff);

    printf(failed ? "%d failed\n" : "all passed\n", failed);
    return failed != 0;
}
