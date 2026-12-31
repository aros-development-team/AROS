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

/* want is an array, so its length is known without looking for the end */
#define CHECK(want, ...) check(want, sizeof(want) - 1, __VA_ARGS__)

static void check(const char *want, size_t want_len, const char *fmt, ...)
{
    char got[512];
    va_list ap;
    int len;

    /* no zero but the one the formatter writes */
    memset(got, '#', sizeof(got));
    va_start(ap, fmt);
    len = vsnprintk(got, sizeof(got), fmt, ap);
    va_end(ap);
    if (len != (int)want_len || memcmp(got, want, want_len + 1) != 0)
    {
        printf("FAILED \"%s\": got %d \"%.*s\", want %d \"%s\"\n", fmt,
               len, (int)sizeof(got), got, (int)want_len, want);
        failed++;
    }
}

int main(void)
{
    u8 b[80];
    char all[3 * 64];
    int i;

    for (i = 0; i < 80; i++)
        b[i] = 0xa0 + i;
    for (i = 0; i < 64; i++)
        snprintf(all + 3 * i, 4, "%02x%s", b[i], i < 63 ? " " : "");

    /* the number of bytes in the format, as nouveau's DisplayPort code has it */
    CHECK("status a0 a1 a2 a3 a4 a5 pc2 07", "status %6ph pc2 %02x", b, 7);
    CHECK("a0 a1 a2 a3 a4 a5 a6 a7 a8 a9 aa ab ac ad ae af", "%16ph", b);
    CHECK("a0:a1:a2|a0-a1|a0a1a2", "%3phC|%2phD|%3phN", b, b, b);
    CHECK("a0 5", "%ph %d", b, 5);
    CHECK(all, "%64ph", b);
    CHECK(all, "%65ph", b);
    CHECK(all, "%4000000000ph", b);

    /* and as an argument */
    CHECK("a0 a1 a2 5", "%*ph %d", 3, b, 5);
    CHECK("a0:a1 5", "%*phC %d", 2, b, 5);
    CHECK(" 5", "%*ph %d", 0, b, 5);
    CHECK(all, "%*ph", 80, b);

    /* other conversions with a width keep it */
    CHECK("[   5] [005] [  ab] [ab  ]", "[%4d] [%03d] [%4s] [%-4s]", 5, 5, "ab", "ab");
    CHECK("[  7] [00ff]", "[%*d] [%04hx]", 3, 7, 0xff);

    printf("%d failed\n", failed);
    return failed != 0;
}
