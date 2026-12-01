/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for what a DNS query has that an answer must match: its ID, of
    the whole 16 bits, and its source port. RFC 5452 section 9.2 wants both
    unpredictable. No test of the output shows that, but these find a
    generator that gives itself away.

    This program is the name server, at 127.0.0.1 (AddDomainNameServer()),
    and runs itself again with --ask, which looks names up; it reads the IDs
    and ports of the queries. That they come from no short linear recurrence
    is the linear complexity test (NIST SP 800-22, 2.10) of a bit of each: a
    xorshift generator of 32 bits has 32 at most, however long the sequence.
    To pass is no guarantee: where the machine has no entropy, a generator that
    can be guessed passes as well.

    A server the resolver already has and asks first: the tests are skipped.
    Usage:  cunit-net-dnsid
*/

#define __CONFIG_ROADSHOW__     /* AddDomainNameServer() */
#include "socktest.h"
#include "dnstest.h"

#include <defines/miami.h>

#define QUERIES 256

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

static UWORD ids[QUERIES], ports[QUERIES];
static int got;

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

/* --ask: look names up, none of them twice. */
static int ask(void)
{
    char name[40];
    int i;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL)
        return 20;
    for (i = 0; i < QUERIES; i++) {
        snprintf(name, sizeof(name), "n%d.dnsid.test.", i);
        gethostbyname(name);
    }
    CloseLibrary(SocketBase);
    return 0;
}

/* Answer "no such name" to the queries, and keep what they came with. */
static void serve(const char *argv0)
{
    char cmd[300], name[256];
    int s = dns_socket(AF_INET);

    if (s < 0)
        return;
    cmd[0] = '"';
    if (NameFromLock(GetProgramDir(), cmd + 1, sizeof(cmd) - 20) &&
            AddPart(cmd + 1, FilePart((STRPTR)argv0), sizeof(cmd) - 20)) {
        size_t end = strnlen(cmd, sizeof(cmd));
        BPTR in = Open("NIL:", MODE_OLDFILE), out = Open("NIL:", MODE_NEWFILE);

        snprintf(cmd + end, sizeof(cmd) - end, "\" --ask");
        if (SystemTags(cmd, SYS_Input, in, SYS_Output, out, SYS_Asynch, TRUE, TAG_DONE) != 0) {
            Close(in);
            Close(out);
            CloseSocket(s);
            return;
        }
        while (got < QUERIES && sock_wait(s, 0, 10) > 0) {
            struct sockaddr_in from;
            socklen_t fl = sizeof(from);
            unsigned char q[512];
            int n = recvfrom(s, (char *)q, sizeof(q), 0, (struct sockaddr *)&from, &fl);

            if (n < 12 || dns_qname(q, n, name, sizeof(name)) == 0)
                continue;
            if (strstr(name, "dnsid.test") != NULL) {
                ids[got] = q[0] << 8 | q[1];
                ports[got++] = ntohs(from.sin_port);
            }
            q[2] = 0x84 | (q[2] & 0x01);
            q[3] = 0x83;                        /* RA, "no such name" */
            sendto(s, (char *)q, n, 0, (struct sockaddr *)&from, fl);
        }
    }
    CloseSocket(s);
}

/* The linear complexity of a bit of each value (Berlekamp and Massey). */
static int complexity(const UWORD *v, int bit)
{
    static UBYTE c[QUERIES + 1], b[QUERIES + 1], t[QUERIES + 1];
    int n, l = 0, m = -1, i;

    memset(c, 0, sizeof(c));
    memset(b, 0, sizeof(b));
    c[0] = b[0] = 1;
    for (n = 0; n < QUERIES; n++) {
        int d = v[n] >> bit & 1;

        for (i = 1; i <= l; i++)
            d ^= c[i] & (v[n - i] >> bit);
        if ((d & 1) == 0)
            continue;
        memcpy(t, c, sizeof(t));
        for (i = 0; i + n - m <= QUERIES; i++)
            c[i + n - m] ^= b[i];
        if (2 * l <= n) {
            l = n + 1 - l;
            m = n;
            memcpy(b, t, sizeof(b));
        }
    }
    return l;
}

static int distinct(const UWORD *v)
{
    int i, j, n = 0;

    for (i = 0; i < QUERIES; i++) {
        for (j = 0; j < i && v[j] != v[i]; j++)
            ;
        n += j == i;
    }
    return n;
}

/* 128 is what a random sequence has, give or take a few. */
static int norecurrence(const UWORD *v, int bits)
{
    int bit, ok = 1;

    for (bit = 0; bit < bits; bit++) {
        int l = complexity(v, bit);

        if (l < 100 || l > 156) {
            printf("  bit %d: linear complexity %d of %d\n", bit, l, QUERIES);
            ok = 0;
        }
    }
    return ok;
}

static void testID(void)
{
    UWORD all = 0, every = 0xffff;
    int i;

    CU_ASSERT_EQUAL_FATAL(got, QUERIES);
    for (i = 0; i < QUERIES; i++) {
        all |= ids[i];
        every &= ids[i];
    }
    CU_ASSERT(all == 0xffff && every == 0);     /* the whole 16 bits */
    CU_ASSERT(distinct(ids) > QUERIES - 16);
    CU_ASSERT(norecurrence(ids, 16));
}

static void testPORT(void)
{
    int i;

    CU_ASSERT_EQUAL_FATAL(got, QUERIES);
    for (i = 0; i < QUERIES; i++)
        CU_ASSERT(ports[i] >= 1024);
    CU_ASSERT(distinct(ports) > QUERIES - 16);
    CU_ASSERT(norecurrence(ports, 14));        /* 49152 to 65535 */
}

static void testBOTH(void)
{
    static UWORD x[QUERIES];
    int i;

    CU_ASSERT_EQUAL_FATAL(got, QUERIES);
    for (i = 0; i < QUERIES; i++)
        x[i] = ids[i] ^ ports[i];
    CU_ASSERT(distinct(x) > QUERIES - 16);
    CU_ASSERT(norecurrence(x, 14));
}

int main(int argc, char **argv)
{
    CU_pSuite p;
    LONG added = -1;
    int skip = 1;

    if (argc > 1 && strcmp(argv[1], "--ask") == 0)
        return ask();
    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library 4 not available - skipping DNSID tests\n");
        return 0;
    }
    MiamiBase = OpenLibrary("miami.library", 0);
    if (MiamiBase == NULL || !st_have_family(AF_INET))
        printf("miami.library or IPv4 not available - skipping DNSID tests\n");
    else if (dns_other_server())
        printf("another DNS server answers first - skipping DNSID tests\n");
    else
        skip = 0;
    if (!skip) {
        added = AddDomainNameServer((STRPTR)"127.0.0.1");
        serve(argv[0]);
        if (added == 0)
            RemoveDomainNameServer((STRPTR)"127.0.0.1");
    }
    if (MiamiBase)
        CloseLibrary(MiamiBase);
    if (skip || CU_initialize_registry() != CUE_SUCCESS)
        goto out;
    p = CU_add_suite("DNSID_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "a query's ID follows no short recurrence", testID, ST_V4) ||
        !st_add_test(p, "nor does its source port", testPORT, ST_V4) ||
        !st_add_test(p, "nor the two together", testBOTH, ST_V4))
    {
        CU_cleanup_registry();
        goto out;
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-DNSID");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
out:
    CloseLibrary(SocketBase);
    return 0;
}
