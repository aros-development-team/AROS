/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the stack's variables as its ARexx port gives them
    (QUERY, sent as a RexxMsg: RexxMast is not needed): the items of a table
    are each the one asked for, whatever the size of an item is. On a 64-bit
    machine the tables of u_long were read, and their items set in
    general.config, as if of 32 bits: MBUF_CONF could not be set but for its
    first item, and the stack did not start with any other.

    Usage:  cunit-net-config. Without rexxsyslib.library or the port the
    tests are skipped; without miami.library those of the statistics are.
*/

#include "socktest.h"

#include <proto/dos.h>
#include <proto/miami.h>
#include <proto/rexxsyslib.h>
#include <rexx/storage.h>
#include <stdlib.h>
#include <sys/sysctl.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/tcp_timer.h>
#include <netinet/tcp_var.h>

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;
struct RxsLib *RexxSysBase = NULL;

static struct MsgPort *reply;

/* The number the stack answers "QUERY what" with; -1 if it does not. */
static long query(const char *what)
{
    struct RexxMsg *rm = CreateRexxMsg(reply, NULL, NULL);
    char cmd[64];
    long n = -1;

    if (rm == NULL)
        return -1;
    snprintf(cmd, sizeof(cmd), "QUERY %s", what);
    rm->rm_Args[0] = (IPTR)CreateArgstring(cmd, strnlen(cmd, sizeof(cmd)));
    if (rm->rm_Args[0] != 0) {
        struct MsgPort *port;

        rm->rm_Action = RXCOMM | RXFF_RESULT;
        Forbid();
        port = FindPort((STRPTR)"AROSTCP");
        if (port != NULL)
            PutMsg(port, &rm->rm_Node);
        Permit();
        if (port != NULL) {
            WaitPort(reply);
            GetMsg(reply);
            if (rm->rm_Result1 == 0 && rm->rm_Result2 != 0) {
                n = strtol((const char *)rm->rm_Result2, NULL, 10);
                DeleteArgstring((UBYTE *)rm->rm_Result2);
            }
        }
        DeleteArgstring((UBYTE *)rm->rm_Args[0]);
    }
    DeleteRexxMsg(rm);
    return n;
}

static int stats(int proto, int leaf, void *buf, LONG len)
{
    LONG name[4] = { CTL_NET, PF_INET, 0, 0 };

    name[2] = proto;
    name[3] = leaf;
    return MiamiBase != NULL && MiamiSysCtl(name, 4, buf, &len, NULL, 0, 0) == 0;
}

/* What was configured is never 0, and a cluster is a good part of an Ethernet frame. */
static void testMBUF_CONF(void)
{
    CU_ASSERT(query("MBUF_CONF INITIAL") > 0);
    CU_ASSERT(query("MBUF_CONF CHUNK") >= 32);
    CU_ASSERT(query("MBUF_CONF CLCHUNK") > 0);
    CU_ASSERT(query("MBUF_CONF MAXMEM") > 32);
    CU_ASSERT(query("MBUF_CONF CLUSTERSIZE") >= 200);
}

static void testLOG(void)
{
    CU_ASSERT(query("LOG COUNT") > 0);
    CU_ASSERT(query("LOG LEN") > 0);
}

static void testMBUF_STAT(void)
{
    long mbufs = query("MBUF_STAT MBUFS"), clusters = query("MBUF_STAT CLUSTERS");
    long clfree = query("MBUF_STAT CLFREE"), used = query("MBUF_STAT TOTALMEMORYUSED");

    CU_ASSERT(mbufs > 0);
    CU_ASSERT(clusters > 0);
    CU_ASSERT(clfree >= 0 && clfree <= clusters);
    CU_ASSERT(used >= mbufs * 256);             /* MSIZE */
}

/* Each item the one of its name in the statistics sysctl() gives. Those of the opening of
 * connections are steady while nobody opens any. */
static void testTCP(void)
{
    struct tcpstat st;
    struct sockaddr_storage ss;
    socklen_t len = st_loopback(AF_INET, &ss, 0);
    int l = socket(AF_INET, SOCK_STREAM, 0), c = socket(AF_INET, SOCK_STREAM, 0);

    if (MiamiBase == NULL) {
        CU_PASS("no miami.library - skipping");
    } else if (l >= 0 && c >= 0 && bind(l, (struct sockaddr *)&ss, len) == 0 &&
               listen(l, 1) == 0 && getsockname(l, (struct sockaddr *)&ss, &len) == 0 &&
               connect(c, (struct sockaddr *)&ss, len) == 0 && sock_wait(l, 0, 5) > 0) {
        CU_ASSERT_FATAL(stats(IPPROTO_TCP, TCPCTL_STATS, &st, sizeof(st)));
        CU_ASSERT_EQUAL(query("TCP CATTEM"), (long)st.tcps_connattempt);
        CU_ASSERT_EQUAL(query("TCP ACCEPTS"), (long)st.tcps_accepts);
        CU_ASSERT_EQUAL(query("TCP CONNECT"), (long)st.tcps_connects);
        CU_ASSERT(st.tcps_connects != st.tcps_accepts);
    } else {
        CU_FAIL("no connection");
    }
    if (c >= 0) CloseSocket(c);
    if (l >= 0) CloseSocket(l);
}

int init_suite(void) { return 0; }
int clean_suite(void) { return 0; }

static void cleanup(void)
{
    if (reply) DeleteMsgPort(reply);
    if (RexxSysBase) CloseLibrary((struct Library *)RexxSysBase);
    if (MiamiBase) CloseLibrary(MiamiBase);
    if (SocketBase) CloseLibrary(SocketBase);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    MiamiBase = OpenLibrary("miami.library", 0);
    RexxSysBase = (struct RxsLib *)OpenLibrary("rexxsyslib.library", 0);
    reply = CreateMsgPort();
    if (SocketBase == NULL || RexxSysBase == NULL || reply == NULL || FindPort((STRPTR)"AROSTCP") == NULL) {
        printf("bsdsocket.library, rexxsyslib.library or the AROSTCP port not available - skipping CONFIG tests\n");
        cleanup();
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        cleanup();
        return CU_get_error();
    }
    p = CU_add_suite("CONFIG_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !CU_add_test(p, "MBUF_CONF", testMBUF_CONF) ||
        !CU_add_test(p, "LOG", testLOG) ||
        !CU_add_test(p, "MBUF_STAT", testMBUF_STAT) ||
        !st_add_test(p, "TCP statistics", testTCP, ST_V4))
    {
        CU_cleanup_registry();
        cleanup();
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-CONFIG");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    cleanup();
    return CU_get_error();
}
