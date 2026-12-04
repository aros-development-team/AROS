/*
 * Copyright (C) 2026, The AROS Development Team. All rights reserved.
 * Author: Michele Dipace (@kaffeine1)
 */

#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint16_t UWORD;
typedef uint32_t ULONG;
typedef uintptr_t IPTR;
typedef uintptr_t BPTR;
typedef const char *CONST_STRPTR;

struct Window
{
    char opaque;
};

struct M68KEmuContext
{
    char *mem;
    ULONG mem_size;
    BPTR *handles;
    ULONG num_handles;
    UWORD num_shadows;
    struct
    {
        ULONG m68k_addr;
        void *native_ptr;
    } shadow_map[1];
};

static ULONG M68KEmu_GetA(void *cpu, unsigned reg)
{
    return ((const ULONG *)cpu)[reg];
}

static struct
{
    unsigned calls;
    struct Window *window;
    CONST_STRPTR title;
    CONST_STRPTR screen_title;
} received;

static void SetWindowTitles(struct Window *window, CONST_STRPTR title, CONST_STRPTR screen_title)
{
    ++received.calls;
    received.window = window;
    received.title = title;
    received.screen_title = screen_title;
}

#include "setwindowtitles.inc"

static unsigned checks, failures;

static void check(int ok, const char *scenario, const char *arg)
{
    ++checks;
    if (!ok)
    {
        ++failures;
        fprintf(stderr, "%s: unexpected %s\n", scenario, arg);
    }
}

int main(void)
{
    enum { WINDOW = 8, TITLE = 16, SCREEN_TITLE = 32 };
    const ULONG guest_unchanged = UINT32_MAX;
    CONST_STRPTR unchanged = (CONST_STRPTR)UINTPTR_MAX;
    char mem[64] = {0};
    struct Window window = {0};
    static const char native_title[] = "native window";
    static const char native_screen_title[] = "native screen";
    BPTR handles[] = { (BPTR)native_title, (BPTR)native_screen_title };
    struct M68KEmuContext ctx = {
        .mem = mem,
        .mem_size = sizeof(mem),
        .handles = handles,
        .num_handles = sizeof(handles) / sizeof(handles[0]),
        .num_shadows = 1,
        .shadow_map = {{ WINDOW, &window }},
    };
    const struct
    {
        const char *name;
        ULONG a0, a1, a2;
        struct Window *window;
        CONST_STRPTR title, screen_title;
    } cases[] = {
        { "two strings", WINDOW, TITLE, SCREEN_TITLE, &window, mem + TITLE, mem + SCREEN_TITLE },
        { "keep window", WINDOW, guest_unchanged, SCREEN_TITLE, &window, unchanged, mem + SCREEN_TITLE },
        { "keep screen", WINDOW, TITLE, guest_unchanged, &window, mem + TITLE, unchanged },
        { "keep both", WINDOW, guest_unchanged, guest_unchanged, &window, unchanged, unchanged },
        { "clear window", WINDOW, 0, SCREEN_TITLE, &window, NULL, mem + SCREEN_TITLE },
        { "clear screen", WINDOW, TITLE, 0, &window, mem + TITLE, NULL },
        { "null window", 0, TITLE, SCREEN_TITLE, NULL, mem + TITLE, mem + SCREEN_TITLE },
        { "native strings", WINDOW, M68KEMU_HANDLE_BASE, M68KEMU_HANDLE_BASE + 4,
          &window, native_title, native_screen_title },
        { "unmapped strings", WINDOW, sizeof(mem), M68KEMU_HANDLE_BASE + 8, &window, NULL, NULL },
    };

    memcpy(mem + TITLE, "window", sizeof("window"));
    memcpy(mem + SCREEN_TITLE, "screen", sizeof("screen"));
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i)
    {
        ULONG a[] = { cases[i].a0, cases[i].a1, cases[i].a2 };
        received.calls = 0;
        received.window = NULL;
        received.title = received.screen_title = NULL;
        CALL_SET_WINDOW_TITLES(&ctx, a);
        check(received.calls == 1, cases[i].name, "call count");
        check(received.window == cases[i].window, cases[i].name, "window pointer");
        check(received.title == cases[i].title, cases[i].name, "window title pointer");
        check(received.screen_title == cases[i].screen_title, cases[i].name, "screen title pointer");
    }

    printf("SetWindowTitles: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
