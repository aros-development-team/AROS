/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    The __sync functions of GCC for 8, 16 and 32 bits: what they return, what
    they store, that the bytes beside the value stay, and that nothing is lost
    when several processes and an interrupt change the same value.

    On m68k most programs are compiled for the 68000, where these are calls
    into libgcc. An exchange that succeeded was once repeated there without
    end, so this program may also fail by not coming back.
*/

#include <aros/asmcall.h>
#include <dos/dostags.h>
#include <exec/interrupts.h>
#include <exec/tasks.h>
#include <hardware/intbits.h>
#include <proto/dos.h>
#include <proto/exec.h>

#include <stdio.h>

static int checks, failures;

static void check(const char *what, int bits, unsigned long actual, unsigned long expected)
{
    checks++;
    if (actual != expected)
    {
        failures++;
        printf("FAIL: %s, %d bits: %lx, expected %lx\n", what, bits, actual, expected);
    }
}

/* One operation in both forms, on the middle one of three values */
#define OPERATION(type, name, start, operand, result) do { \
    volatile type v[3] = { (type)GUARD, (type)(start), (type)GUARD }; \
    const int bits = sizeof(type) * 8; \
    check("__sync_fetch_and_" #name " returned", bits, (type)__sync_fetch_and_##name(&v[1], (type)(operand)), (type)(start)); \
    check("__sync_fetch_and_" #name " stored", bits, v[1], (type)(result)); \
    v[1] = (type)(start); \
    check("__sync_" #name "_and_fetch returned", bits, (type)__sync_##name##_and_fetch(&v[1], (type)(operand)), (type)(result)); \
    check("__sync_" #name "_and_fetch stored", bits, v[1], (type)(result)); \
    check("value before, " #name, bits, v[0], (type)GUARD); \
    check("value after, " #name, bits, v[2], (type)GUARD); \
} while (0)

#define GUARD 0xA5C3961EUL
#define START 0xF0E1D2C3UL
#define OTHER 0x3C5AA596UL

static volatile ULONG other = OTHER; /* not known to the compiler */

#define TEST(type) static void test_##type(void) \
{ \
    const int bits = sizeof(type) * 8; \
    volatile type v[3] = { (type)GUARD, (type)START, (type)GUARD }; \
    \
    OPERATION(type, add, START, OTHER, START + OTHER); \
    OPERATION(type, add, ~0UL, 1, 0); \
    OPERATION(type, add, START, 0, START); \
    OPERATION(type, sub, START, OTHER, START - OTHER); \
    OPERATION(type, sub, 0, 1, ~0UL); \
    OPERATION(type, or, START, OTHER, START | OTHER); \
    OPERATION(type, and, START, OTHER, START & OTHER); \
    OPERATION(type, xor, START, OTHER, START ^ OTHER); \
    OPERATION(type, nand, START, OTHER, ~(START & OTHER)); \
    \
    check("val_compare_and_swap, equal, returned", bits, \
        (type)__sync_val_compare_and_swap(&v[1], (type)START, (type)OTHER), (type)START); \
    check("val_compare_and_swap, equal, stored", bits, v[1], (type)OTHER); \
    check("val_compare_and_swap, different, returned", bits, \
        (type)__sync_val_compare_and_swap(&v[1], (type)START, (type)GUARD), (type)OTHER); \
    check("val_compare_and_swap, different, stored", bits, v[1], (type)OTHER); \
    check("bool_compare_and_swap, equal, returned", bits, \
        __sync_bool_compare_and_swap(&v[1], (type)OTHER, (type)START), 1); \
    check("bool_compare_and_swap, equal, stored", bits, v[1], (type)START); \
    check("bool_compare_and_swap, different, returned", bits, \
        __sync_bool_compare_and_swap(&v[1], (type)OTHER, (type)GUARD), 0); \
    check("bool_compare_and_swap, different, stored", bits, v[1], (type)START); \
    check("bool_compare_and_swap, same value, returned", bits, \
        __sync_bool_compare_and_swap(&v[1], (type)START, (type)START), 1); \
    check("lock_test_and_set, exchange, returned", bits, \
        (type)__sync_lock_test_and_set(&v[1], (type)other), (type)START); \
    check("lock_test_and_set, exchange, stored", bits, v[1], (type)OTHER); \
    /* As a lock only zero or not is promised: a 68000 has TAS for it */ \
    __sync_lock_release(&v[1]); \
    check("lock_release stored", bits, v[1], 0); \
    check("lock_test_and_set, free", bits, __sync_lock_test_and_set(&v[1], 1) != 0, 0); \
    check("lock_test_and_set, held", bits, __sync_lock_test_and_set(&v[1], 1) != 0, 1); \
    __sync_lock_release(&v[1]); \
    check("lock_test_and_set, free again", bits, __sync_lock_test_and_set(&v[1], 1) != 0, 0); \
    check("value before", bits, v[0], (type)GUARD); \
    check("value after", bits, v[2], (type)GUARD); \
}

TEST(UBYTE)
TEST(UWORD)
TEST(ULONG)

/* Several processes at the same priority, and an interrupt; both halves of one
   longword, too */
#define WORKERS 3
#define ROUNDS  20000

static volatile ULONG total;
static volatile UWORD half[2];
static volatile ULONG finished;

static void work(void)
{
    int i;

    for (i = 0; i < ROUNDS; i++)
    {
        __sync_fetch_and_add(&total, 1);
        __sync_add_and_fetch(&half[0], 1);
        __sync_fetch_and_sub(&half[1], 1);
    }
    /* The seglist must stay until this process has ended */
    Forbid();
    __sync_fetch_and_add(&finished, 1);
}

/* Only this server changes its own count */
static volatile ULONG blanks;

static AROS_INTH1(blank, APTR, data)
{
    AROS_INTFUNC_INIT

    (void)data;
    blanks++;
    __sync_fetch_and_add(&total, 1);
    __sync_add_and_fetch(&half[0], 1);
    __sync_fetch_and_sub(&half[1], 1);

    return FALSE;

    AROS_INTFUNC_EXIT
}

static struct Interrupt server;

int main(void)
{
    ULONG started = 0;
    int   i;

    test_UBYTE();
    test_UWORD();
    test_ULONG();

    server.is_Node.ln_Type = NT_INTERRUPT;
    server.is_Node.ln_Name = "syncatomics";
    server.is_Code = (APTR)AROS_ASMSYMNAME(blank);
    AddIntServer(INTB_VERTB, &server);

    for (i = 0; i < WORKERS; i++)
        if (CreateNewProcTags(NP_Entry, (IPTR)work, NP_Name, (IPTR)"syncatomics worker", TAG_DONE))
            started++;
    check("processes started", 32, started, WORKERS);
    while (finished < started)
        Delay(5);
    RemIntServer(INTB_VERTB, &server);
    check("interrupts seen", 32, blanks != 0, 1);
    check("sum of all", 32, total, started * ROUNDS + blanks);
    check("sum in one half", 16, half[0], (UWORD)(started * ROUNDS + blanks));
    check("sum in the other half", 16, half[1], (UWORD)-(started * ROUNDS + blanks));

    printf("%d of %d checks passed\n", checks - failures, checks);

    return failures ? RETURN_FAIL : RETURN_OK;
}
