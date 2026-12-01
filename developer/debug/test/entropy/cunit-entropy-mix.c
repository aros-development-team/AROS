/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for entropy.resource's mixing, crediting and delivering: its own
    source, built into the test and run on a state and with back-ends of the
    test's own.
*/

#include "../../../../rom/entropy/entropy_chacha.c"
#include "../../../../rom/entropy/entropy_deliver.c"

#include <string.h>

#include <CUnit/Basic.h>
#include <CUnit/Automated.h>

static struct EntropyBase a, b;

static void fresh(struct EntropyBase *e)
{
    ULONG i;

    memset(e, 0, sizeof(*e));
    for (i = 0; i < ENTROPY_KEYSZ; i++)
        e->eb_Key[i] = e->eb_Pool[i] = (UBYTE)i;
}

/* RFC 8439 2.3.2: the block function's test vector. */
static void testVECTOR(void)
{
    static const UBYTE nonce[ENTROPY_NONCESZ] =
        { 0, 0, 0, 9, 0, 0, 0, 0x4a, 0, 0, 0, 0 };
    static const UBYTE want[64] = {
        0x10, 0xf1, 0xe7, 0xe4, 0xd1, 0x3b, 0x59, 0x15, 0x50, 0x0f, 0xdd, 0x1f, 0xa3, 0x20, 0x71, 0xc4,
        0xc7, 0xd1, 0xf4, 0xc7, 0x33, 0xc0, 0x68, 0x03, 0x04, 0x22, 0xaa, 0x9a, 0xc3, 0xd4, 0x6c, 0x4e,
        0xd2, 0x82, 0x64, 0x46, 0x07, 0x9f, 0xaa, 0x09, 0x14, 0xc2, 0xd7, 0x05, 0xd9, 0x8b, 0x02, 0xa2,
        0xb5, 0x12, 0x9c, 0xd1, 0xde, 0x16, 0x4e, 0xb9, 0xcb, 0xd0, 0x83, 0xe8, 0xa2, 0x50, 0x3c, 0x4e };
    UBYTE out[64];

    fresh(&a);
    chacha20_block(a.eb_Key, 1, nonce, out);
    CU_ASSERT(memcmp(out, want, sizeof(want)) == 0);
}

/* A sample that repeats a state's size further on must not undo itself. */
static void testCANCEL(void)
{
    UBYTE x[2 * ENTROPY_KEYSZ], y[2 * ENTROPY_KEYSZ];

    memset(x, 0x5a, sizeof(x));
    memset(y, 0xc3, sizeof(y));
    fresh(&a);
    fresh(&b);
    Entropy_CRNG_Reseed(&a, x, sizeof(x));
    Entropy_CRNG_Reseed(&b, y, sizeof(y));
    CU_ASSERT(memcmp(a.eb_Key, b.eb_Key, ENTROPY_KEYSZ) != 0);
}

/* The order of what is mixed in counts. */
static void testORDER(void)
{
    UBYTE x[2 * ENTROPY_KEYSZ], y[2 * ENTROPY_KEYSZ];

    memset(x, 0x5a, ENTROPY_KEYSZ);
    memset(x + ENTROPY_KEYSZ, 0xc3, ENTROPY_KEYSZ);
    memcpy(y, x + ENTROPY_KEYSZ, ENTROPY_KEYSZ);
    memcpy(y + ENTROPY_KEYSZ, x, ENTROPY_KEYSZ);
    fresh(&a);
    fresh(&b);
    Entropy_CRNG_Reseed(&a, x, sizeof(x));
    Entropy_CRNG_Reseed(&b, y, sizeof(y));
    CU_ASSERT(memcmp(a.eb_Key, b.eb_Key, ENTROPY_KEYSZ) != 0);
}

/* Nothing of the pool reaches the key before there is a seed's worth; then all. */
static void testBATCH(void)
{
    UBYTE key[ENTROPY_KEYSZ], x[16];

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    memcpy(key, a.eb_Key, sizeof(key));
    Entropy_Credit(&a, x, sizeof(x), ENTROPY_SEED_BITS - 1);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) == 0);
    CU_ASSERT(!a.eb_Seeded);
    Entropy_Credit(&a, x, sizeof(x), 0);
    CU_ASSERT(!a.eb_Seeded);
    Entropy_Credit(&a, x, sizeof(x), 1);
    CU_ASSERT(a.eb_Seeded);
    CU_ASSERT(a.eb_Bits == 0);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) != 0);

    /* Seeded it stays, and the next seed is gathered from the beginning. */
    memcpy(key, a.eb_Key, sizeof(key));
    Entropy_Credit(&a, x, sizeof(x), 8);
    CU_ASSERT(a.eb_Seeded && a.eb_Bits == 8);
    CU_ASSERT(memcmp(key, a.eb_Key, sizeof(key)) == 0);
}

/* An estimate beyond a seed does not wrap. */
static void testLIMIT(void)
{
    UBYTE x[16];

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    Entropy_Credit(&a, x, sizeof(x), 100);
    Entropy_Credit(&a, x, sizeof(x), ~(ULONG)0);
    CU_ASSERT(a.eb_Seeded && a.eb_Bits == 0);
}

/* What earns no credit does not seed. */
static void testNOCREDIT(void)
{
    UBYTE x[128];
    int i;

    memset(x, 0x11, sizeof(x));
    fresh(&a);
    for (i = 0; i < 100; i++)
        Entropy_CRNG_Reseed(&a, x, sizeof(x));
    CU_ASSERT(!a.eb_Seeded && a.eb_Bits == 0);
}

/* --- delivering --------------------------------------------------------- */

#define CANARY 0xA5

static int have, asked;         /* bytes the back-end still has, times it was asked */

static ULONG gather(struct EntropyBase *e, UBYTE *buffer, ULONG length)
{
    ULONG n = (ULONG)have < length ? (ULONG)have : length;

    asked++;
    memset(buffer, 0x3c + asked, n);
    have -= n;
    return n;
}

ULONG Entropy_GatherSoftware(struct EntropyBase *e, UBYTE *buffer, ULONG length)
{
    memset(buffer, ++e->eb_Sequence, 16);
    return 16;
}

static UBYTE reply[96];

/* GetSeededEntropy() of 32 bytes in the midst of canaries; whether all, or none, was written. */
static LONG ask(int *all, int *none)
{
    LONG r;
    ULONG i, n = 0, edge = 0;

    memset(reply, CANARY, sizeof(reply));
    r = Entropy_DeliverSeeded(&a, reply + 32, 32);
    for (i = 0; i < 32; i++) {
        n += reply[32 + i] != CANARY;
        edge += (reply[i] != CANARY) + (reply[64 + i] != CANARY);
    }
    *all = n > 16 && edge == 0;
    *none = n == 0 && edge == 0;
    return r;
}

static void backend(int bytes, int bits)
{
    fresh(&a);
    a.eb_HWGather = gather;
    a.eb_HWBits = bits;
    have = bytes;
    asked = 0;
}

/* No back-end: there is no source, and it stays so; best effort goes on. */
static void testNOSOURCE(void)
{
    int all, none, i;

    fresh(&a);
    for (i = 0; i < 3; i++) {
        CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOSOURCE && none);
        CU_ASSERT(!a.eb_Seeded);
    }
    memset(reply, CANARY, sizeof(reply));
    Entropy_Deliver(&a, reply, 32);
    CU_ASSERT(memcmp(reply, reply + 32, 32) != 0);
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOSOURCE && none);
}

/* A source that has nothing (yet) is one: never "no source". */
static void testLATE(void)
{
    int all, none, i;

    backend(0, 1);
    for (i = 0; i < 3; i++)
        CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOTSEEDED && none && !a.eb_Seeded);
    have = 100;                                 /* 100 bits: not enough, but kept */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOTSEEDED && none);
    CU_ASSERT(a.eb_Bits == 100);
    have = 156;                                 /* the rest */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_OK && all && a.eb_Seeded);
}

/* One call asks as often as a seed needs of a source that brings it, and no more than so often. */
static void testONECALL(void)
{
    int all, none;

    backend(1000000, 1);                        /* 64 bits each time */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_OK && all);
    CU_ASSERT(asked >= 4 && asked <= 6);
    backend(1000000, 0);                        /* brings bytes, answers for none */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOTSEEDED && none);
    CU_ASSERT(asked == ENTROPY_CALL_TRIES);
    backend(1000000, 0);
    a.eb_Bits = 200;                            /* what is there is kept */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_NOTSEEDED && none && a.eb_Bits == 200);
}

/* Seeded it stays, also if the source is gone, and other bytes each time. */
static void testGONE(void)
{
    UBYTE first[32];
    int all, none, i;

    backend(256, 1);
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_OK && all);
    CU_ASSERT(have == 0);
    memcpy(first, reply + 32, 32);
    for (i = 0; i < 3; i++) {
        CU_ASSERT(ask(&all, &none) == ENTROPYERR_OK && all && a.eb_Seeded);
        CU_ASSERT(memcmp(first, reply + 32, 32) != 0);
    }
    a.eb_HWGather = NULL;                       /* not even installed any more */
    CU_ASSERT(ask(&all, &none) == ENTROPYERR_OK && all && a.eb_Seeded);
}

/* No buffer, no bytes: nothing is written, whatever the state. */
static void testPARAM(void)
{
    int i;

    for (i = 0; i < 3; i++) {
        if (i == 0) fresh(&a); else backend(i == 1 ? 0 : 1000, 1);
        memset(reply, CANARY, sizeof(reply));
        CU_ASSERT(Entropy_DeliverSeeded(&a, NULL, 32) == ENTROPYERR_PARAM);
        CU_ASSERT(Entropy_DeliverSeeded(&a, reply, 0) ==
            (i == 0 ? ENTROPYERR_NOSOURCE : i == 1 ? ENTROPYERR_NOTSEEDED : ENTROPYERR_OK));
        CU_ASSERT(reply[0] == CANARY && memcmp(reply, reply + 1, sizeof(reply) - 1) == 0);
    }
}

int main(void)
{
    CU_pSuite p;

    if (CU_initialize_registry() != CUE_SUCCESS)
        return CU_get_error();
    p = CU_add_suite("EntropyMix_Suite", NULL, NULL);
    if (p == NULL ||
        !CU_add_test(p, "the block function's vector", testVECTOR) ||
        !CU_add_test(p, "a repeated sample does not cancel", testCANCEL) ||
        !CU_add_test(p, "order counts", testORDER) ||
        !CU_add_test(p, "a seed goes in at once", testBATCH) ||
        !CU_add_test(p, "credit does not wrap", testLIMIT) ||
        !CU_add_test(p, "no credit, no seed", testNOCREDIT) ||
        !CU_add_test(p, "no source: none, for good", testNOSOURCE) ||
        !CU_add_test(p, "a late source is a source", testLATE) ||
        !CU_add_test(p, "one call takes all a seed needs", testONECALL) ||
        !CU_add_test(p, "seeded without its source", testGONE) ||
        !CU_add_test(p, "no buffer, no bytes", testPARAM))
    {
        CU_cleanup_registry();
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("EntropyUnitTests");
    CU_set_output_filename("EntropyMix");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    return CU_get_error();
}
