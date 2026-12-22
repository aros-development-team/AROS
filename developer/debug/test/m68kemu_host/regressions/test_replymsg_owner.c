/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The production exec ReplyMsg thunk on ordinary messages. A copy m68kemu made to deliver a native IntuiMessage or
    NotifyMessage is replied natively and then destroyed with its own layout; a program's own message with a native twin (an I/O
    request from CreateIORequest, replied to itself) is replied natively and keeps its shadow and memory; a message only in the
    program's memory goes to m68k_reply; a Workbench startup reply stops at its own handler. Exec, the shadow table and the heap
    are doubles; no CPU runs. This is not an AROS image test.
*/
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t UBYTE; typedef uint16_t UWORD; typedef uint32_t ULONG; typedef intptr_t IPTR; typedef int BOOL;
#define TRUE 1
#define FALSE 0
#define IDCMP_MENUVERIFY (1UL << 13)

struct Message { int dummy; };
struct IntuiMessage { struct Message ExecMessage; ULONG Class; UWORD Code; };
struct M68KStructLayout { const char *name; ULONG m68k_size; UWORD shadow_type; };
struct ShadowEntry { ULONG m68k_addr; void *native_ptr; UWORD type; };
struct M68KEmuContext { struct ShadowEntry shadow_map[8]; UWORD num_shadows; BOOL trace_calls, trace_end; };

static ULONG regs_a1;
#define THUNK_A(n) ((n) == 1 ? regs_a1 : 0)

static const struct M68KStructLayout L_IMSG = {"IntuiMessage", 52, 7}, L_NMSG = {"NotifyMessage", 40, 9}, L_IOREQ = {"IORequest", 32, 11};
static const struct M68KStructLayout *shadow_find_layout(const char *n)
{
    return !strcmp(n, "IntuiMessage") ? &L_IMSG : !strcmp(n, "NotifyMessage") ? &L_NMSG : !strcmp(n, "IORequest") ? &L_IOREQ : NULL;
}
static void *shadow_lookup(struct M68KEmuContext *ctx, ULONG a)
{
    for (UWORD i = 0; i < ctx->num_shadows; i++) if (ctx->shadow_map[i].m68k_addr == a) return ctx->shadow_map[i].native_ptr;
    return NULL;
}
static int replied, destroyed, m68k_replied, wb_replied, freed_size;
static const struct M68KStructLayout *destroyed_with;
static void ReplyMsg(struct Message *m) { (void)m; replied++; }
static void shadow_destroy(struct M68KEmuContext *ctx, const struct M68KStructLayout *l, ULONG a)
{
    destroyed++; destroyed_with = l; freed_size = (int)l->m68k_size;
    for (UWORD i = 0; i < ctx->num_shadows; i++) if (ctx->shadow_map[i].m68k_addr == a) ctx->shadow_map[i] = ctx->shadow_map[--ctx->num_shadows];
}
static void m68k_reply(struct M68KEmuContext *ctx, ULONG m) { (void)ctx; (void)m; m68k_replied++; }
static ULONG wb_msg;
static BOOL m68k_wbstartup_reply(struct M68KEmuContext *ctx, ULONG m) { (void)ctx; if (m && m == wb_msg) { wb_replied++; return TRUE; } return FALSE; }
static void bug(const char *f, ...) { (void)f; }
static UWORD m68k_read16(struct M68KEmuContext *ctx, ULONG addr)
{
    (void)ctx;
    (void)addr;
    abort(); /* This fixture only delivers an IntuiMessage of another class. */
}

static BOOL idcmp_linked(struct M68KEmuContext *ctx, UWORD slot, BOOL take)
{ (void)ctx; (void)slot; (void)take; return FALSE; }
static void idcmp_collected(struct M68KEmuContext *ctx, ULONG mi) { (void)ctx; (void)mi; }

#include "replymsg.inc"

static unsigned checks, failed;
#define CHECK(c, l) do { checks++; if (!(c)) { failed++; printf("FAIL %s\n", l); } } while (0)

static struct M68KEmuContext ctx;
static struct Message native_a, native_b;
static struct IntuiMessage native_imsg;
static void reset(void) { memset(&ctx, 0, sizeof ctx); replied = destroyed = m68k_replied = wb_replied = freed_size = 0; destroyed_with = NULL; wb_msg = 0; }
static void add(ULONG a, void *n, UWORD t) { ctx.shadow_map[ctx.num_shadows].m68k_addr = a; ctx.shadow_map[ctx.num_shadows].native_ptr = n; ctx.shadow_map[ctx.num_shadows++].type = t; }

int main(void)
{
    reset(); add(0x00a01b00, &native_a, L_IOREQ.shadow_type); regs_a1 = 0x00a01b00;
    thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == 1 && destroyed == 0 && m68k_replied == 0, "a program's own I/O request is replied natively and not destroyed");
    CHECK(shadow_lookup(&ctx, 0x00a01b00) == &native_a, "its shadow stays");
    thunk_exec_ReplyMsg(&ctx, NULL); thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == 3 && destroyed == 0 && shadow_lookup(&ctx, 0x00a01b00) == &native_a, "replied to itself again and again, it stays the same object");

    reset(); add(0x00a02000, &native_imsg.ExecMessage, L_IMSG.shadow_type); regs_a1 = 0x00a02000;
    thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == 1 && destroyed == 1 && destroyed_with == &L_IMSG && freed_size == 52, "a delivered IntuiMessage copy is replied and destroyed with its layout");
    CHECK(shadow_lookup(&ctx, 0x00a02000) == NULL, "its shadow is gone");

    reset(); add(0x00a03000, &native_b, L_NMSG.shadow_type); regs_a1 = 0x00a03000;
    thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == 1 && destroyed == 1 && destroyed_with == &L_NMSG && freed_size == 40, "a delivered NotifyMessage copy is replied and destroyed with its layout");

    reset(); add(0x00a01b00, &native_a, L_IOREQ.shadow_type); regs_a1 = 0x00a04000;
    thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(replied == 0 && destroyed == 0 && m68k_replied == 1, "a message only in the program's memory goes to m68k_reply");
    CHECK(shadow_lookup(&ctx, 0x00a01b00) == &native_a, "other shadows are untouched");

    reset(); wb_msg = 0x00a05000; add(0x00a05000, &native_a, L_IMSG.shadow_type); regs_a1 = 0x00a05000;
    thunk_exec_ReplyMsg(&ctx, NULL);
    CHECK(wb_replied == 1 && replied == 0 && destroyed == 0, "a Workbench startup reply stops at its own handler");

    printf("m68kemu ReplyMsg ownership: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
