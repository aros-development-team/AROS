/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    Host fixture for locale.library FormatString() called from 68k code. The
    bridge's own functions come verbatim from the source tree, through
    run_locale_formatstring.py; everything here stands in for the native side
    and the context. The native FormatString() below lays its stream out by
    position and reads it as workbench/libs/locale/formatstring.c does, and is
    written apart from the bridge's own reading of the template.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef int16_t WORD; typedef uint32_t ULONG; typedef int32_t LONG;
typedef uintptr_t IPTR; typedef uint64_t UQUAD; typedef int64_t QUAD; typedef void *APTR; typedef int BOOL; typedef const char *CONST_STRPTR; typedef void *RAWARG;
#define TRUE 1
#define FALSE 0
#define MEMF_ANY 0
#define MEMF_CLEAR 0x10000

struct MinNode { struct MinNode *mln_Succ, *mln_Pred; };
typedef IPTR (*HOOKFUNC)();
struct Hook { struct MinNode h_MinNode; HOOKFUNC h_Entry; HOOKFUNC h_SubEntry; APTR h_Data; };   /* the native layout */
struct Locale { int unused; };
struct DateStamp { LONG ds_Days, ds_Minute, ds_Tick; };
#define AROS_UFH3(ret, name, a1, a2, a3) ret name(a1, a2, a3)
#define AROS_UFHA(type, name, reg) type name
#define AROS_USERFUNC_INIT
#define AROS_USERFUNC_EXIT

struct M68KTaskState { ULONG tail_pc, tail_d0, tail_a0, tail_a6; };
struct M68KEmuContext { UBYTE *mem; ULONG mem_size; ULONG pch_stub; ULONG m68k_sysbase; char program_name[32]; };
struct M68KThunkEntry { ULONG lvo; IPTR (*thunk)(struct M68KEmuContext *ctx, void *cpu); };

static UBYTE g_mem[0x40000];
static struct M68KTaskState g_ts;
static struct Locale g_default_locale, g_locale_x;
static APTR g_handles[4];
#define HANDLE_BASE 0x7F000000U

/* the context side */
static struct M68KTaskState *m68k_ts(struct M68KEmuContext *ctx) { (void)ctx; return &g_ts; }
/* as the bridge's own: NULL for 0 and for an address past the program's memory */
static void *m68k_to_host(struct M68KEmuContext *ctx, ULONG addr) { return (!addr || addr >= ctx->mem_size) ? NULL : ctx->mem + addr; }
static void *m68k_to_host_or_shadow(struct M68KEmuContext *ctx, ULONG addr)
{
    if (!addr) return NULL;
    if (addr >= HANDLE_BASE) return g_handles[(addr - HANDLE_BASE) & 3];
    return ctx->mem + addr;
}
static ULONG m68k_native_out(struct M68KEmuContext *ctx, APTR p) { (void)ctx; return p ? HANDLE_BASE + 3 : 0; }
static ULONG m68k_read32(struct M68KEmuContext *ctx, ULONG a) { const UBYTE *p = ctx->mem + a; return ((ULONG)p[0] << 24) | ((ULONG)p[1] << 16) | ((ULONG)p[2] << 8) | p[3]; }
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG a) { const UBYTE *p = ctx->mem + a; return (UWORD)((p[0] << 8) | p[1]); }
static void m68k_write16(struct M68KEmuContext *ctx, ULONG a, UWORD v) { ctx->mem[a] = v >> 8; ctx->mem[a + 1] = (UBYTE)v; }
static void m68k_write32(struct M68KEmuContext *ctx, ULONG a, ULONG v) { m68k_write16(ctx, a, v >> 16); m68k_write16(ctx, a + 2, (UWORD)v); }
static int g_invalidated, g_logs;
static void m68k_log(struct M68KEmuContext *ctx, const char *fmt, ...) { (void)ctx; (void)fmt; g_logs++; }
static BOOL m68k_in_mem(struct M68KEmuContext *ctx, ULONG a, ULONG n) { return a && a < ctx->mem_size && n <= ctx->mem_size - a; }
static void m68k_engine_invalidate(struct M68KEmuContext *ctx) { (void)ctx; g_invalidated++; }
#define HEAP_START 0x10000U
#define HEAP_END   0x20000U
static ULONG g_heap = HEAP_START;
static ULONG M68KEmu_HeapAlloc(struct M68KEmuContext *ctx, ULONG size, ULONG flags)
{
    ULONG a = g_heap;
    size = (size + 3) & ~3U;
    if (a + size > HEAP_END) return 0;
    g_heap += size;
    if (flags & MEMF_CLEAR) memset(ctx->mem + a, 0, size);
    return a;
}
struct FakeCpu { ULONG a[8], d[8]; };
static ULONG M68KEmu_GetA(void *cpu, int n) { return ((struct FakeCpu *)cpu)->a[n]; }
static ULONG M68KEmu_GetD(void *cpu, int n) { return ((struct FakeCpu *)cpu)->d[n]; }
#define THUNK_A(n)   M68KEmu_GetA(cpu, n)
#define THUNK_D(n)   M68KEmu_GetD(cpu, n)
#define THUNK_PTR(n) m68k_to_host_or_shadow(ctx, M68KEmu_GetA(cpu, n))

/* native exec memory, counted */
static long g_alloc_bytes; static int g_free_mismatch;
static APTR AllocMem(ULONG size, ULONG flags)
{
    ULONG *p = (ULONG *)malloc(size + 16);
    if (!p) return NULL;
    p[0] = size; g_alloc_bytes += size;
    if (flags & MEMF_CLEAR) memset(p + 4, 0, size); else memset(p + 4, 0xCC, size);
    return p + 4;
}
static void FreeMem(APTR m, ULONG size)
{
    ULONG *p = (ULONG *)m - 4;
    if (p[0] != size) g_free_mismatch++;
    g_alloc_bytes -= p[0];
    free(p);
}
static void CopyMem(const void *s, void *d, ULONG n) { memcpy(d, s, n); }

/* native locale.library. FormatString() and FormatDate() call the hook's h_Entry for every character, the closing NUL included,
   with the hook, the locale and the character (workbench/libs/locale/formatstring.c). A hook that lies in the program's memory is
   a 68k struct Hook: real native code would read a 64-bit h_Entry out of it and jump there. The stand-in counts that and returns. */
static int g_fs_calls, g_fd_calls, g_guest_hook_seen, g_null_hook_seen, g_locale_opened, g_locale_closed;
static const struct Locale *g_fs_locale;
static int in_guest(const void *p) { return (const UBYTE *)p >= g_mem && (const UBYTE *)p < g_mem + sizeof(g_mem); }
static struct Locale *OpenLocale(CONST_STRPTR name) { (void)name; g_locale_opened++; return &g_default_locale; }
static void CloseLocale(struct Locale *l) { if (l) g_locale_closed++; }
static void put_char(const struct Hook *hook, const struct Locale *loc, UBYTE ch)
{
    ((void (*)(const struct Hook *, APTR, ULONG))hook->h_Entry)(hook, (APTR)loc, ch);
}
static int bad_hook(const struct Hook *hook)
{
    if (!hook) { g_null_hook_seen++; return 1; }
    if (in_guest(hook)) { g_guest_hook_seen++; return 1; }
    return 0;
}
/* One conversion of a template, as locale reads it: its position, its native size, its type, width, fill and side. */
struct nat_spec { int pos, size, width, left, len, limit; char type, fill; };
static const char *nat_parse(const char *f, struct nat_spec *sp, int *counter)
{
    int n = 0;
    const char *d;
    memset(sp, 0, sizeof(*sp));
    sp->fill = ' ';
    sp->limit = -1;
    for (d = f; *d >= '0' && *d <= '9'; d++) n = n * 10 + (*d - '0');
    if (d != f && *d == '$') { sp->pos = n; f = d + 1; } else sp->pos = ++*counter;
    if (*f == '-') { sp->left = 1; f++; }
    if (*f == '0') { sp->fill = '0'; f++; }
    while (*f >= '0' && *f <= '9') sp->width = sp->width * 10 + (*f++ - '0');
    if (*f == '.') for (f++, sp->limit = 0; *f >= '0' && *f <= '9'; f++) sp->limit = sp->limit * 10 + (*f - '0');
    if (*f == 'i') { sp->len = 'i'; f++; }
    else if (*f == 'l') { sp->len = 4; if (*++f == 'l') { sp->len = 8; f++; } }
    sp->type = *f;
    if (sp->type == 's' || sp->type == 'p' || sp->type == 'P') sp->size = sizeof(IPTR);
    else sp->size = sp->len == 'i' ? (int)sizeof(IPTR) : sp->len ? sp->len : 2;
    return f;
}
static APTR FormatString(const struct Locale *loc, CONST_STRPTR tmpl, RAWARG stream, const struct Hook *hook)
{
    int size[40] = { 0 }, off[41] = { 0 }, max = 0, counter = 0, i;
    const char *f;
    struct nat_spec sp;

    g_fs_calls++; g_fs_locale = loc;
    if (bad_hook(hook)) return stream;
    /* the index stream: each position at the sum of the native sizes before it */
    for (f = tmpl; *f; f++)
        if (*f == '%')
        {
            if (f[1] == '%') { f++; continue; }
            f = nat_parse(f + 1, &sp, &counter);
            if (sp.pos > 0 && sp.pos < 40) { size[sp.pos] = sp.size; if (sp.pos > max) max = sp.pos; }
        }
    for (i = 1; i <= max; i++) off[i + 1] = off[i] + size[i];
    counter = 0;
    for (f = tmpl; *f; f++)
    {
        char num[64];
        const char *out = num;
        const UBYTE *arg;
        UQUAD v = 0;
        size_t cap = sizeof(num);         /* how far the text may be read: num, or a string of the program */
        int n;
        if (*f != '%') { put_char(hook, loc, (UBYTE)*f); continue; }
        if (f[1] == '%') { put_char(hook, loc, '%'); f++; continue; }
        f = nat_parse(f + 1, &sp, &counter);
        arg = (const UBYTE *)stream + off[sp.pos];
        if (sp.type == 's') { const char *str; memcpy(&str, arg, sizeof(str)); out = str ? str : ""; cap = sizeof(g_mem); }
        else
        {
            if (sp.size == 2) { UWORD w; memcpy(&w, arg, 2); v = (sp.type == 'd' || sp.type == 'D') ? (UQUAD)(QUAD)(WORD)w : w; }
            else if (sp.size == 4) { ULONG l; memcpy(&l, arg, 4); v = (sp.type == 'd' || sp.type == 'D') ? (UQUAD)(QUAD)(LONG)l : l; }
            else memcpy(&v, arg, 8);
            switch (sp.type)
            {
            case 'd': case 'D': snprintf(num, sizeof(num), "%lld", (long long)(QUAD)v); break;
            case 'u': case 'U': snprintf(num, sizeof(num), "%llu", (unsigned long long)v); break;
            case 'x': case 'p': snprintf(num, sizeof(num), "%llx", (unsigned long long)v); break;
            case 'X': case 'P': snprintf(num, sizeof(num), "%llX", (unsigned long long)v); break;
            case 'c': num[0] = (char)v; num[1] = 0; break;
            default: num[0] = sp.type; num[1] = 0; break;
            }
        }
        n = (int)strnlen(out, cap);
        if (sp.type == 's' && sp.limit >= 0 && n > sp.limit) n = sp.limit;
        if (!sp.left) for (i = n; i < sp.width; i++) put_char(hook, loc, (UBYTE)sp.fill);
        for (i = 0; i < n; i++) put_char(hook, loc, (UBYTE)out[i]);
        if (sp.left) for (i = n; i < sp.width; i++) put_char(hook, loc, (UBYTE)sp.fill);
    }
    put_char(hook, loc, 0);
    return (APTR)((const UBYTE *)stream + (max ? off[max] + size[max] : 0));
}
static void FormatDate(const struct Locale *loc, CONST_STRPTR tmpl, const struct DateStamp *ds, const struct Hook *hook)
{
    const char *s = "DATE";
    (void)tmpl; (void)ds;
    g_fd_calls++;
    if (bad_hook(hook)) return;
    for (; *s; s++) put_char(hook, loc, (UBYTE)*s);
    put_char(hook, loc, 0);
}

#include "locale_formatstring_extracted.inc"

static int g_checks, g_failed;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

/* the call as the bridge dispatches it: the library's manual thunks first, then the generated ones (m68kemu_moira.cpp) */
static IPTR call_lvo(struct M68KEmuContext *ctx, struct FakeCpu *cpu, ULONG lvo)
{
    int i;
    for (i = 0; fixture_manual[i].thunk; i++) if (fixture_manual[i].lvo == lvo) return fixture_manual[i].thunk(ctx, cpu);
    for (i = 0; fixture_gen[i].thunk; i++) if (fixture_gen[i].lvo == lvo) return fixture_gen[i].thunk(ctx, cpu);
    printf("no thunk for -%u\n", (unsigned)lvo); exit(2);
}
static void put32(ULONG a, ULONG v) { g_mem[a] = v >> 24; g_mem[a + 1] = (UBYTE)(v >> 16); g_mem[a + 2] = (UBYTE)(v >> 8); g_mem[a + 3] = (UBYTE)v; }
static void put16(ULONG a, UWORD v) { g_mem[a] = v >> 8; g_mem[a + 1] = (UBYTE)v; }
/* the address of the routine that gives the program's hook its characters, as the last call left it */
static ULONG stub_of(const struct M68KEmuContext *ctx) { return ctx->pch_stub; }
static void reset(struct FakeCpu *cpu) { memset(cpu, 0, sizeof(*cpu)); memset(&g_ts, 0, sizeof(g_ts)); g_fs_locale = (const struct Locale *)-1; }

#define T_ARGS  0x1000   /* "N=%ld S=%s W=%d" */
#define T_LONG  0x1100   /* "%s" */
#define T_PLAIN 0x1200   /* "plain" */
#define T_DATE  0x1300   /* "%d" */
#define T_PCT   0x1400   /* "100%% done" */
#define OUTSIDE 0x50000  /* past the program's memory */
#define T_POS   0x1500   /* "%2$s: %1$s" */
#define T_SIZES 0x1600   /* "%D %lU %s|%ld" */
#define T_IPTR  0x1640   /* "%id %p" */
#define T_POSSZ 0x1680   /* "%2$ld %1$d" */
#define T_WIDTH 0x16C0   /* "[%-4s][%05ld]" */
#define T_BAD   0x1700   /* refused templates, one after the other */
#define T_MORE  0x1740   /* "%lld %c %lc %llc %U %X %P" */
#define T_IU    0x1780   /* "%iu %id" */
#define T_REP   0x17C0   /* "%1$d %1$d %2$.2s" */
#define D_MORE  0x2440   /* QUAD -2, WORD 'A', LONG 'B', QUAD 'C', WORD 65535, WORD 0x1234, LONG 0x00098765 */
#define D_IU    0x2480   /* LONG 0x80000001 twice */
#define D_REP   0x24C0   /* WORD -9, pointer to "abc" */
#define D_POS   0x2300   /* pointers to "one" and "two" */
#define D_SIZES 0x2340   /* WORD -5, LONG 70000, pointer to "x", LONG -1 */
#define D_IPTR  0x2380   /* LONG -3, LONG 0x00012345 */
#define D_POSSZ 0x23C0   /* WORD 7, LONG 9 */
#define D_WIDTH 0x2400   /* pointer to "ab", LONG 42 */
#define S_ONE   0x2840
#define S_TWO   0x2850
#define S_X     0x2860
#define D_ARGS  0x2000   /* LONG 123456, pointer to "abc", WORD 7: 10 bytes of a 68k stream */
#define D_LONG  0x2100   /* pointer to 5000 characters */
#define D_DATE  0x2200   /* a DateStamp */
#define S_ABC   0x2800
#define HOOK    0x3000   /* the program's 68k struct Hook: MinNode (8), h_Entry (4), h_SubEntry (4), h_Data (4) */
#define S_BIG   0x30000

int main(void)
{
    struct M68KEmuContext cx, *ctx = &cx;
    struct FakeCpu cpu;
    ULONG s, ret;
    int calls, i;

    setvbuf(stdout, NULL, _IONBF, 0);       /* a tree whose thunk crashes still shows how far it got */
    memset(&cx, 0, sizeof(cx));
    memset(g_mem, 0, sizeof(g_mem));
    memset(g_mem + HEAP_START, 0xEE, HEAP_END - HEAP_START);       /* the heap is not clean: what is not written stays 0xEE */
    cx.mem = g_mem; cx.mem_size = sizeof(g_mem); cx.m68k_sysbase = 0x00000404;
    strcpy((char *)g_mem + T_ARGS, "N=%ld S=%s W=%d");
    strcpy((char *)g_mem + T_LONG, "%s");
    strcpy((char *)g_mem + T_PLAIN, "plain");
    strcpy((char *)g_mem + T_DATE, "%d");
    strcpy((char *)g_mem + T_PCT, "100%% done");
    strcpy((char *)g_mem + S_ABC, "abc");
    strcpy((char *)g_mem + T_POS, "%2$s: %1$s");
    strcpy((char *)g_mem + T_SIZES, "%D %lU %s|%ld");
    strcpy((char *)g_mem + T_IPTR, "%id %p");
    strcpy((char *)g_mem + T_POSSZ, "%2$ld %1$d");
    strcpy((char *)g_mem + T_WIDTH, "[%-4s][%05ld]");
    strcpy((char *)g_mem + S_ONE, "one"); strcpy((char *)g_mem + S_TWO, "two"); strcpy((char *)g_mem + S_X, "x");
    put32(D_POS, S_ONE); put32(D_POS + 4, S_TWO);
    put16(D_SIZES, (UWORD)-5); put32(D_SIZES + 2, 70000); put32(D_SIZES + 6, S_X); put32(D_SIZES + 10, (ULONG)-1);
    put32(D_IPTR, (ULONG)-3); put32(D_IPTR + 4, 0x00012345);
    put16(D_POSSZ, 7); put32(D_POSSZ + 2, 9);
    put32(D_WIDTH, S_ABC + 1); put32(D_WIDTH + 4, 42);
    strcpy((char *)g_mem + T_MORE, "%lld %c %lc %llc %U %X %P");
    strcpy((char *)g_mem + T_IU, "%iu %id");
    strcpy((char *)g_mem + T_REP, "%1$d %1$d %2$.2s");
    put32(D_MORE, 0xFFFFFFFF); put32(D_MORE + 4, 0xFFFFFFFE); put16(D_MORE + 8, 'A'); put32(D_MORE + 10, 'B');
    put32(D_MORE + 14, 0); put32(D_MORE + 18, 'C'); put16(D_MORE + 22, 65535); put16(D_MORE + 24, 0x1234); put32(D_MORE + 26, 0x00098765);
    put32(D_IU, 0x80000001); put32(D_IU + 4, 0x80000001);
    put16(D_REP, (UWORD)-9); put32(D_REP + 2, S_ABC);
    put32(D_ARGS, 123456); put32(D_ARGS + 4, S_ABC); put16(D_ARGS + 8, 7);
    put32(D_LONG, S_BIG);
    memset(g_mem + S_BIG, 'x', 5000);
    put32(HOOK + 8, 0x00004000);                                    /* its h_Entry, 68k code */
    g_handles[1] = &g_locale_x;

    /* 1: the program's hook never reaches native code; the characters wait for it in the stub, the result is the 68k stream end */
    reset(&cpu); cpu.a[1] = T_ARGS; cpu.a[2] = D_ARGS; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(g_guest_hook_seen == 0);
    CHECK(g_null_hook_seen == 0);
    CHECK(g_fs_calls == 1);
    CHECK(g_fs_locale == NULL);                                     /* a NULL locale stays NULL: the native call opens the default */
    CHECK(ret == D_ARGS + 10);
    CHECK(s != 0);
    CHECK(g_ts.tail_pc == s && s != 0);
    CHECK(g_ts.tail_a0 == HOOK);
    CHECK(g_ts.tail_d0 == D_ARGS + 10);
    CHECK(g_ts.tail_a6 == cx.m68k_sysbase);
    CHECK(m68k_read32(ctx, s + PCH_DATA) == HOOK);
    CHECK(m68k_read32(ctx, s + PCH_DATA + 4) == 0);
    CHECK(m68k_read32(ctx, s + PCH_DATA + 8) == D_ARGS + 10);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "N=123456 S=abc W=7") == 0);
    CHECK(m68k_read16(ctx, s) == 0x48E7);                           /* the 68k routine FormatDate uses, written once */
    CHECK(g_invalidated == 1);

    /* 2: a locale the program got from OpenLocale: native code gets the native one, the hook gets the program's value back */
    reset(&cpu); cpu.a[0] = HANDLE_BASE + 1; cpu.a[1] = T_ARGS; cpu.a[2] = D_ARGS; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_ARGS + 10);
    CHECK(g_fs_locale == &g_locale_x);
    CHECK(m68k_read32(ctx, s + PCH_DATA + 4) == HANDLE_BASE + 1);
    CHECK(g_guest_hook_seen == 0);
    CHECK(g_invalidated == 1);                                      /* the routine is not written again */

    /* 3: no hook: nothing is formatted, nothing runs afterwards, the result is still the stream end */
    reset(&cpu); cpu.a[1] = T_ARGS; cpu.a[2] = D_ARGS; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    CHECK(g_null_hook_seen == 0);
    CHECK(g_fs_calls == calls);
    CHECK(g_ts.tail_pc == 0);
    CHECK(ret == D_ARGS + 10);

    /* 4: no template: as the native call, nothing is taken from the stream */
    reset(&cpu); cpu.a[2] = D_ARGS; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    CHECK(g_fs_calls == calls);
    CHECK(g_ts.tail_pc == 0);
    CHECK(ret == D_ARGS);
    CHECK(g_guest_hook_seen == 0);

    /* 5: a template that takes arguments and no stream: the native call is not made; the result is what locale
       returns, the stream (here 0) plus the end of the highest position */
    reset(&cpu); cpu.a[1] = T_ARGS; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    CHECK(g_fs_calls == calls);
    CHECK(g_ts.tail_pc == 0);
    CHECK(ret == 10);
    CHECK(g_guest_hook_seen == 0);

    /* 6: more text than the stub's buffer: cut at its size, closed by a NUL, nothing written past it */
    reset(&cpu); cpu.a[1] = T_LONG; cpu.a[2] = D_LONG; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_LONG + 4);
    CHECK(g_ts.tail_pc == s && s != 0);
    for (i = 0; i < PCH_BUFLEN - 1 && g_mem[s + PCH_BUF + i] == 'x'; i++) ;
    CHECK(i == PCH_BUFLEN - 1);
    CHECK(g_mem[s + PCH_BUF + PCH_BUFLEN - 1] == 0);
    CHECK(s && g_mem[s + PCH_BUF + PCH_BUFLEN] == 0xEE && g_mem[s + PCH_BUF + PCH_BUFLEN + 3] == 0xEE);
    CHECK(g_guest_hook_seen == 0);

    /* 7: a template without arguments needs no stream */
    reset(&cpu); cpu.a[1] = T_PLAIN; cpu.a[2] = D_ARGS; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(g_fs_calls == calls + 1);
    CHECK(ret == D_ARGS);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "plain") == 0);
    CHECK(g_guest_hook_seen == 0);

    /* 8: control, FormatDate, which has had its manual thunk all along: same mechanism */
    reset(&cpu); cpu.a[1] = T_DATE; cpu.a[2] = D_DATE; cpu.a[3] = HOOK; i = g_guest_hook_seen;
    (void)call_lvo(ctx, &cpu, 60);
    CHECK(cx.pch_stub == s);                                        /* the routine FormatString used */
    CHECK(g_fd_calls == 1);
    CHECK(g_guest_hook_seen == i);
    CHECK(g_ts.tail_pc == s && s != 0);
    CHECK(g_ts.tail_a0 == HOOK);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "DATE") == 0);
    CHECK(g_locale_opened == 1 && g_locale_closed == 1);

    /* 10: a template that does not start inside the program's memory: not read, no native call, the stream as it came */
    reset(&cpu); cpu.a[1] = OUTSIDE; cpu.a[2] = D_ARGS; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    CHECK(g_fs_calls == calls);
    CHECK(ret == D_ARGS);
    CHECK(g_ts.tail_pc == 0);

    /* 11: a literal percent sign takes no argument: with no data stream the text is still formatted */
    reset(&cpu); cpu.a[1] = T_PCT; cpu.a[2] = 0; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(g_fs_calls == calls + 1);
    CHECK(ret == 0);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "100% done") == 0);
    CHECK(g_ts.tail_pc == s && s != 0);

    /* 12: a data stream that does not start inside the program's memory: a template that takes arguments is not formatted */
    reset(&cpu); cpu.a[1] = T_ARGS; cpu.a[2] = OUTSIDE; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    CHECK(g_fs_calls == calls);
    CHECK(ret == OUTSIDE + 10);
    CHECK(g_ts.tail_pc == 0);
    /* and one that takes none is, with no stream */
    reset(&cpu); cpu.a[1] = T_PLAIN; cpu.a[2] = OUTSIDE; cpu.a[3] = HOOK; calls = g_fs_calls;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(g_fs_calls == calls + 1);
    CHECK(ret == OUTSIDE);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "plain") == 0);

    /* 13: positions: a reordered template reads each argument by its position, and the result is behind the highest one */
    reset(&cpu); cpu.a[1] = T_POS; cpu.a[2] = D_POS; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_POS + 8);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "two: one") == 0);

    /* 14: sizes as locale has them: %D is a WORD, %lU a LONG, %s a 68k address, %ld a LONG */
    reset(&cpu); cpu.a[1] = T_SIZES; cpu.a[2] = D_SIZES; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_SIZES + 14);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "-5 70000 x|-1") == 0);

    /* 15: %i takes the program's IPTR, 4 bytes, widened with its sign; %p takes 4 bytes and prints the program's value */
    reset(&cpu); cpu.a[1] = T_IPTR; cpu.a[2] = D_IPTR; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_IPTR + 8);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "-3 12345") == 0);

    /* 16: positions with different sizes: the 68k offsets follow the positions, the result the highest one */
    reset(&cpu); cpu.a[1] = T_POSSZ; cpu.a[2] = D_POSSZ; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_POSSZ + 6);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "9 7") == 0);

    /* 17: width, fill and side do not change what is read */
    reset(&cpu); cpu.a[1] = T_WIDTH; cpu.a[2] = D_WIDTH; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_WIDTH + 8);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "[bc  ][00042]") == 0);

    /* 18: a string that does not lie in the program's memory is passed as NULL, which locale prints as nothing */
    put32(D_LONG + 8, OUTSIDE);
    reset(&cpu); cpu.a[1] = T_LONG; cpu.a[2] = D_LONG + 8; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_LONG + 12);
    CHECK(g_mem[s + PCH_BUF] == 0);

    /* 19: templates the bridge does not convert: not formatted, a line in the log, the stream as it came */
    {
        static const char *const bad[] = { "%b", "%B", "%Ld", "%2$s %s", "%1$s %3$s", "%h", "100%", "%ls", "%1$s %1$ld",
                                           "%0$s", "%00$d", "%0$s %s", "%33$d" };
        for (i = 0; i < (int)(sizeof(bad) / sizeof(bad[0])); i++)
        {
            int logs = g_logs;
            strcpy((char *)g_mem + T_BAD, bad[i]);
            reset(&cpu); cpu.a[1] = T_BAD; cpu.a[2] = D_POS; cpu.a[3] = HOOK; calls = g_fs_calls;
            ret = (ULONG)call_lvo(ctx, &cpu, 66);
            CHECK(g_fs_calls == calls && ret == D_POS && g_ts.tail_pc == 0 && g_logs == logs + 1);
        }
    }

    /* 20: the other lengths and types: %lld 8 bytes, %c in its three sizes, %U and %X as WORDs, %P as 4 bytes */
    reset(&cpu); cpu.a[1] = T_MORE; cpu.a[2] = D_MORE; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_MORE + 30);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "-2 A B C 65535 1234 98765") == 0);

    /* 21: %iu widens without the sign, %id with it */
    reset(&cpu); cpu.a[1] = T_IU; cpu.a[2] = D_IU; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_IU + 8);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "2147483649 -2147483647") == 0);

    /* 22: one position read twice, and a limit on a string */
    reset(&cpu); cpu.a[1] = T_REP; cpu.a[2] = D_REP; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_REP + 6);
    CHECK(strcmp((char *)g_mem + s + PCH_BUF, "-9 -9 ab") == 0);

    /* 23: a string that runs to the end of the program's memory without its NUL is passed as NULL */
    memset(g_mem + sizeof(g_mem) - 8, 'z', 8);
    put32(D_LONG + 16, (ULONG)sizeof(g_mem) - 8);
    reset(&cpu); cpu.a[1] = T_LONG; cpu.a[2] = D_LONG + 16; cpu.a[3] = HOOK;
    ret = (ULONG)call_lvo(ctx, &cpu, 66);
    s = stub_of(ctx);
    CHECK(ret == D_LONG + 20);
    CHECK(g_mem[s + PCH_BUF] == 0);

    /* 9: every native block was given back with its own size */
    CHECK(g_alloc_bytes == 0);
    CHECK(g_free_mismatch == 0);

    printf("m68kemu locale FormatString: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
