/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for what the resolver takes for an answer (RFC 5452 section
    9.1): a datagram with the ID, the name, the type and the class of the
    query, that is an answer. Anything else is not one, and the right answer,
    which comes after it, is the one found; a name in other letters' case is
    the same name.

    This program is the name server, at 127.0.0.1 (AddDomainNameServer()),
    for a look-up that a task of its own makes.
    A server the resolver already has and asks first: the tests are skipped.
    Usage:  cunit-net-dnsanswer
*/

#define __CONFIG_ROADSHOW__     /* AddDomainNameServer() */
#include "socktest.h"
#include "dnstest.h"

#include <defines/miami.h>

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

enum { W_NONE, W_ID, W_NAME, W_LONGER, W_TYPE, W_CLASS, W_QUERY, W_NOQUESTION, W_SHORT, W_OPCODE, W_CASE };

static const char *asked;
static volatile int found, done;
static struct Task *parent;

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

/* A look-up, in a task of its own: the last octet of the address, 0 for none. */
static void lookup(void)
{
    struct Library *SocketBase = OpenLibrary("bsdsocket.library", 4);

    if (SocketBase != NULL) {
        const struct hostent *h = gethostbyname((char *)asked);

        if (h != NULL && h->h_addrtype == AF_INET && h->h_addr_list[0] != NULL)
            found = (unsigned char)h->h_addr_list[0][3];
        CloseLibrary(SocketBase);
    }
    Forbid();
    done = 1;
    Signal(parent, SIGBREAKF_CTRL_F);
}

/* q, a query of n octets whose question ends at end, as an answer of 192.0.2.last;
 * wrong says in what it is not one. Its length. */
static int answer(const unsigned char *q, int n, int end, unsigned char *a, int last, int wrong)
{
    static const unsigned char rr[] = { 0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 0, 0, 4, 192, 0, 2 };
    int i, len = end + 4;

    memcpy(a, q, n);
    a[2] = 0x84 | (q[2] & 0x01);
    a[3] = 0x80;
    a[7] = 1;
    switch (wrong) {
    case W_ID:
        a[1] ^= 1;
        break;
    case W_NAME:
        a[13] ^= 2;
        break;
    case W_TYPE:
        a[end + 1] ^= 4;
        break;
    case W_CLASS:
        a[end + 3] ^= 2;
        break;
    case W_QUERY:
        a[2] &= 0x7f;
        break;
    case W_OPCODE:
        a[2] |= 2 << 3;
        break;
    case W_SHORT:
        return 8;
    case W_NOQUESTION:
        a[5] = 0;
        len = 12;
        break;
    case W_LONGER:                      /* one label more in front */
        a[12] = 1;
        a[13] = 'x';
        memcpy(a + 14, q + 12, end + 4 - 12);
        len += 2;
        break;
    case W_CASE:
        for (i = 13; i < end - 1; i++)
            if (a[i] >= 'a' && a[i] <= 'z' && (i & 1))
                a[i] ^= 0x20;
        break;
    }
    memcpy(a + len, rr, sizeof(rr));
    a[len + sizeof(rr)] = last;
    return len + sizeof(rr) + 1;
}

/* Look a name up; the query gets an answer wrong in that way, to .66, and then the
 * right one, to .77. What the look-up found. */
static int resolve(const char *name, int wrong)
{
    int s = dns_socket(AF_INET), first = 1;

    if (s < 0)
        return -1;
    asked = name;
    found = done = 0;
    parent = FindTask(NULL);
    if (CreateNewProcTags(NP_Entry, (IPTR)lookup, NP_Name, (IPTR)"dns answer test",
            NP_StackSize, 65536, TAG_DONE) == NULL) {
        CloseSocket(s);
        return -1;
    }
    while (!done) {
        struct sockaddr_in from;
        socklen_t fl = sizeof(from);
        unsigned char q[512];
        char n[256];
        int len, end;

        if (sock_wait(s, 0, 1) <= 0)
            continue;
        len = recvfrom(s, (char *)q, sizeof(q), 0, (struct sockaddr *)&from, &fl);
        if (len < 12 || (end = dns_qname(q, len, n, sizeof(n))) == 0 || end + 4 > len)
            continue;
        if (strncasecmp(name, n, strnlen(n, sizeof(n))) == 0 && end > 13) {
            unsigned char a[600];

            if (first && wrong != W_NONE) {
                int l = answer(q, len, end, a, 66, wrong);

                sendto(s, (char *)a, l, 0, (struct sockaddr *)&from, fl);
                if (wrong == W_CASE)
                    continue;
            }
            first = 0;
            len = answer(q, len, end, a, 77, W_NONE);
            sendto(s, (char *)a, len, 0, (struct sockaddr *)&from, fl);
        }
    }
    Wait(SIGBREAKF_CTRL_F);
    CloseSocket(s);
    return found;
}

static void testRIGHT(void)  { CU_ASSERT_EQUAL(resolve("right.answer.test.", W_NONE), 77); }
static void testID(void)     { CU_ASSERT_EQUAL(resolve("id.answer.test.", W_ID), 77); }
static void testNAME(void)
{
    CU_ASSERT_EQUAL(resolve("name.answer.test.", W_NAME), 77);
    CU_ASSERT_EQUAL(resolve("longer.answer.test.", W_LONGER), 77);
}
static void testTYPE(void)
{
    CU_ASSERT_EQUAL(resolve("type.answer.test.", W_TYPE), 77);
    CU_ASSERT_EQUAL(resolve("class.answer.test.", W_CLASS), 77);
}
static void testNOANSWER(void)
{
    CU_ASSERT_EQUAL(resolve("query.answer.test.", W_QUERY), 77);
    CU_ASSERT_EQUAL(resolve("opcode.answer.test.", W_OPCODE), 77);
    CU_ASSERT_EQUAL(resolve("noquestion.answer.test.", W_NOQUESTION), 77);
    CU_ASSERT_EQUAL(resolve("short.answer.test.", W_SHORT), 77);
}
static void testCASE(void)   { CU_ASSERT_EQUAL(resolve("case.answer.test.", W_CASE), 66); }

int main(int argc, char **argv)
{
    CU_pSuite p;
    LONG added = -1;
    int skip = 1;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library 4 not available - skipping DNSANSWER tests\n");
        return 0;
    }
    MiamiBase = OpenLibrary("miami.library", 0);
    if (MiamiBase == NULL || !st_have_family(AF_INET))
        printf("miami.library or IPv4 not available - skipping DNSANSWER tests\n");
    else if (dns_other_server())
        printf("another DNS server answers first - skipping DNSANSWER tests\n");
    else
        skip = 0;
    if (skip || CU_initialize_registry() != CUE_SUCCESS)
        goto out;
    added = AddDomainNameServer((STRPTR)"127.0.0.1");
    p = CU_add_suite("DNSANSWER_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "the right answer is taken", testRIGHT, ST_V4) ||
        !st_add_test(p, "one with another ID is not", testID, ST_V4) ||
        !st_add_test(p, "nor one to another name", testNAME, ST_V4) ||
        !st_add_test(p, "nor of another type or class", testTYPE, ST_V4) ||
        !st_add_test(p, "nor what is no answer to the question", testNOANSWER, ST_V4) ||
        !st_add_test(p, "the name's case does not matter", testCASE, ST_V4))
    {
        CU_cleanup_registry();
        goto out;
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-DNSANSWER");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
out:
    if (added == 0)
        RemoveDomainNameServer((STRPTR)"127.0.0.1");
    if (MiamiBase)
        CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return 0;
}
