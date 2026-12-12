/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the stack's timer requests while applications send: a
    request is its owner's, the stack's task, alone. send() asks for an
    earlier retransmission deadline in the application's task, which must
    only signal the owner; it once aborted, collected and sent the request
    itself, and all the stack's timers could stop for good.

    Read from the stack's counters (kern/netdiag.h), in place. Usage:
    cunit-net-timers. A stack without them: the tests are skipped.
*/

#include "socktest.h"

#include <proto/dos.h>
#include "../../../../../workbench/network/stacks/AROSTCP/bsdsocket/kern/netdiag.h"

#define TASKS   4
#define SECONDS 4

struct Library *SocketBase = NULL;

static volatile struct netdiag *nd;
static volatile int running, failed;
static struct Task *parent;

/* Two ends of a connection; 0 if there is none. */
static int pair(struct Library *SocketBase, int *c, int *s)
{
    struct sockaddr_storage ss;
    socklen_t len = st_loopback(AF_INET, &ss, 0);
    int l = socket(AF_INET, SOCK_STREAM, 0), ok;

    *s = -1;
    *c = socket(AF_INET, SOCK_STREAM, 0);
    ok = l >= 0 && *c >= 0 && bind(l, (struct sockaddr *)&ss, len) == 0 && listen(l, 1) == 0 &&
         getsockname(l, (struct sockaddr *)&ss, &len) == 0 &&
         connect(*c, (struct sockaddr *)&ss, len) == 0 && (*s = accept(l, NULL, NULL)) >= 0;
    if (l >= 0) CloseSocket(l);
    if (!ok && *c >= 0) CloseSocket(*c);
    return ok;
}

/* The requests that are out: each sent and neither replied nor collected. All of them,
 * but for the one the stack may be handling just then. */
static int balanced(void)
{
    int i;

    for (i = 0; i < 20; i++) {
        LONG out;

        Forbid();
        out = (LONG)(nd->tm_sent - nd->tm_replied - nd->tm_collected);
        if (out == (LONG)nd->tm_reqs) {
            Permit();
            return 1;
        }
        Permit();
        Delay(1);
    }
    return 0;
}

/* The owner's work, once for each time a deadline earlier than the request's is asked
 * for by somebody else: this task, which sends when nothing else has a deadline. */
static void testOWNER(void)
{
    int c, s, i, told = 0;
    char b = 'x';

    CU_ASSERT_FATAL(pair(SocketBase, &c, &s));
    for (i = 0; i < 8; i++) {
        ULONG sig = nd->dl_signal;

        Delay(40);                      /* the request idles: half a second */
        send(c, &b, 1, 0);
        recv(s, &b, 1, 0);
        told += nd->dl_signal != sig;
    }
    CU_ASSERT(told > 0);
    CU_ASSERT(balanced());
    CloseSocket(c);
    CloseSocket(s);
}

static void sender(void)
{
    struct Library *SocketBase = OpenLibrary("bsdsocket.library", 3);
    int c, s;

    if (SocketBase == NULL || !pair(SocketBase, &c, &s)) {
        failed = 1;
    } else {
        struct DateStamp a, b;
        char buf[64];

        memset(buf, 'x', sizeof(buf));
        DateStamp(&a);
        do {
            if (send(c, buf, sizeof(buf), 0) != sizeof(buf) || recv(s, buf, sizeof(buf), 0) <= 0) {
                failed = 1;
                break;
            }
            DateStamp(&b);
        } while ((b.ds_Minute - a.ds_Minute) * 3000 + b.ds_Tick - a.ds_Tick < SECONDS * 50);
        CloseSocket(c);
        CloseSocket(s);
    }
    if (SocketBase) CloseLibrary(SocketBase);
    Forbid();
    running--;
    Signal(parent, SIGBREAKF_CTRL_F);
}

/* Four tasks that send: the timers run on, during it and after it, none twice. */
static void testLOAD(void)
{
    ULONG fire, replied;
    int i;

    parent = FindTask(NULL);
    failed = 0;
    running = 0;
    for (i = 0; i < TASKS; i++) {
        Forbid();
        running++;
        if (CreateNewProcTags(NP_Entry, (IPTR)sender, NP_Name, (IPTR)"timers test",
                NP_StackSize, 65536, TAG_DONE) == NULL) {
            running--;
            failed = 1;
        }
        Permit();
    }
    while (running > 0)
        Wait(SIGBREAKF_CTRL_F);
    CU_ASSERT(!failed);
    CU_ASSERT(balanced());
    Delay(100);
    fire = nd->dl_fire;
    replied = nd->tm_replied;
    Delay(100);                         /* 2 s: 4 half seconds, 40 of the fast timer, 2 s */
    CU_ASSERT(nd->dl_fire - fire >= 2 && nd->dl_fire - fire <= 12);
    CU_ASSERT(nd->tm_replied - replied >= 30 && nd->tm_replied - replied <= 200);
    for (i = NDT_FAST; i <= NDT_IF; i++)
        CU_ASSERT(nd->ml_iter - nd->tm_last[i] < 1000);
    CU_ASSERT(balanced());
}

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    Forbid();
    nd = (struct netdiag *)FindPort((STRPTR)NETDIAG_PORTNAME);
    Permit();
    if (SocketBase == NULL || nd == NULL || nd->nd_version != NETDIAG_VERSION ||
        nd->nd_size != sizeof(struct netdiag)) {
        printf("bsdsocket.library or the stack's counters not available - skipping TIMERS tests\n");
        if (SocketBase) CloseLibrary(SocketBase);
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("TIMERS_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "another task's deadline is the owner's work", testOWNER, ST_V4) ||
        !st_add_test(p, "the timers run on under load", testLOAD, ST_V4))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-TIMERS");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
