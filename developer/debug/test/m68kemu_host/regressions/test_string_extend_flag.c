/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for string extension flags in gadget conversion and writeback.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef uint8_t UBYTE;
typedef uint16_t UWORD;
typedef int16_t WORD;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uintptr_t IPTR;
typedef void *APTR;
typedef int BOOL;

#include "gadget_layout.inc"

struct M68KEmuContext
{
    UBYTE *mem;
    ULONG mem_size;
    BOOL low_guard, trace_calls;
    ULONG num_gadmap;
    struct
    {
        ULONG m68k;
        APTR native;
        UWORD gt;
        ULONG msi;
        UWORD msi_maxc;
        void *msi_buffer, *msi_undo;
    } gadmap[M68KEMU_MAX_GADGETS];
};

static void *AllocMem(ULONG size, ULONG flags)
{
    void *p = (flags & MEMF_CLEAR) ? calloc(1, size) : malloc(size);
    if (!p)
        abort();
    return p;
}

static void FreeMem(void *p, ULONG size)
{
    (void)size;
    free(p);
}

static void m68k_low_write_trap(struct M68KEmuContext *ctx, ULONG addr, const char *who)
{
    (void)ctx;
    fprintf(stderr, "Unexpected low memory write at %#lx from %s\n", (unsigned long)addr, who);
    abort();
}

static void bug(const char *format, ...)
{
    (void)format;
    abort();
}

static APTR gadget_render_from_m68k(struct M68KEmuContext *ctx, ULONG render, BOOL image)
{
    (void)ctx;
    (void)image;
    if (render)
        abort();
    return NULL;
}

static void translate_intuitext(struct M68KEmuContext *ctx, ULONG text,
                                struct IntuiText *native, int depth)
{
    (void)ctx;
    (void)text;
    (void)native;
    (void)depth;
    abort();
}

#include "gadget_thunks.inc"

enum GuestAddress
{
    GUEST_GADGET = 0x400,
    STRING_INFO = 0x440,
    STRING_EXTEND = 0x480,
    TEXT_BUFFER = 0x4c0,
    UNDO_BUFFER = 0x4e0,
    WORK_BUFFER = 0x500,
    GUEST_SIZE = 0x600,
    MAX_CHARS = 32
};

static unsigned checks, failures;

static void check(const char *name, const char *what, BOOL ok)
{
    checks++;
    if (!ok)
    {
        fprintf(stderr, "FAIL: %s: %s\n", name, what);
        failures++;
    }
}

static void check_translation(const char *name, UWORD type, UWORD extra_flags,
                              UWORD extra_activation, BOOL invalid_buffer)
{
    const UWORD flags = GFLG_RELWIDTH | GFLG_SELECTED | extra_flags;
    const UWORD activation = GACT_RELVERIFY | extra_activation;
    const BOOL string = type == GTYP_STRGADGET;
    const BOOL native_string = string && !invalid_buffer;
    const ULONG extension = string && (extra_flags || extra_activation) ? STRING_EXTEND : 0;
    UBYTE mem[GUEST_SIZE] = {0};
    struct M68KEmuContext ctx = {.mem = mem, .mem_size = sizeof(mem), .low_guard = 1};

    m68k_write16(&ctx, GUEST_GADGET + M68K_GAD_TYPE, type);
    m68k_write16(&ctx, GUEST_GADGET + M68K_GAD_FLAGS, flags);
    m68k_write16(&ctx, GUEST_GADGET + M68K_GAD_ACTIV, activation);
    if (string)
    {
        m68k_write32(&ctx, GUEST_GADGET + M68K_GAD_SPECIAL, STRING_INFO);
        m68k_write32(&ctx, STRING_INFO + M68K_SI_BUFFER,
                     invalid_buffer ? GUEST_SIZE : TEXT_BUFFER);
        m68k_write32(&ctx, STRING_INFO + M68K_SI_UNDOBUFFER, UNDO_BUFFER);
        m68k_write16(&ctx, STRING_INFO + M68K_SI_MAXCHARS, MAX_CHARS);
        m68k_write32(&ctx, STRING_INFO + GUEST_STRINGINFO_EXTENSION, extension);
        if (extension)
            m68k_write32(&ctx, STRING_EXTEND + GUEST_STRINGEXTEND_WORKBUFFER, WORK_BUFFER);
    }
    struct Gadget *g = gadgets_from_m68k(&ctx, GUEST_GADGET, 1);
    if (!g)
        abort();
    struct StringInfo *si = g->SpecialInfo;
    check(name, "native gadget type",
          g->GadgetType == (native_string ? GTYP_STRGADGET : GTYP_BOOLGADGET));
    check(name, "native flags",
          g->Flags == (string ? (flags & ~GFLG_STRINGEXTEND) : flags));
    check(name, "native activation",
          g->Activation == (string ? (activation & ~GACT_STRINGEXTEND) : activation));
    check(name, "native special info",
          native_string ? (si && si->Buffer == mem + TEXT_BUFFER &&
                           si->UndoBuffer == mem + UNDO_BUFFER && si->Extension == NULL) : !si);
    check(name, "guest flags after conversion",
          m68k_read16(&ctx, GUEST_GADGET + M68K_GAD_FLAGS) == flags);
    check(name, "guest activation after conversion",
          m68k_read16(&ctx, GUEST_GADGET + M68K_GAD_ACTIV) == activation);

    gadgets_sync_back(&ctx);
    check(name, "guest flags after writeback",
          m68k_read16(&ctx, GUEST_GADGET + M68K_GAD_FLAGS) == flags);
    check(name, "guest activation after writeback",
          m68k_read16(&ctx, GUEST_GADGET + M68K_GAD_ACTIV) == activation);

    free(si);
    free(g);
}

int main(void)
{
    check_translation("V37 string", GTYP_STRGADGET, GFLG_STRINGEXTEND, 0, 0);
    check_translation("V36 string", GTYP_STRGADGET, 0, GACT_STRINGEXTEND, 0);
    check_translation("V37 and V36 string", GTYP_STRGADGET,
                      GFLG_STRINGEXTEND, GACT_STRINGEXTEND, 0);
    check_translation("plain string", GTYP_STRGADGET, 0, 0, 0);
    check_translation("boolean", GTYP_BOOLGADGET, GFLG_STRINGEXTEND, GACT_BOOLEXTEND, 0);
    check_translation("string with invalid buffer", GTYP_STRGADGET,
                      GFLG_STRINGEXTEND, GACT_STRINGEXTEND, 1);
    printf("string extend flag: %u checks, %u failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
