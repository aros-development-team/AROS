/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit test for a TCP connection whose segments get nowhere for half a
    minute. The retransmission timeout doubles from its minimum on (RFC 6298
    section 5.5). At the default 200 ms minimum, the connection allows the
    100 seconds recommended by RFC 1122 section 4.2.3.5: when the way is
    open again, its data arrives.

    Over the loopback, whose host route is made one that rejects
    (RTF_REJECT) meanwhile, and put back. About 45 seconds.
    Usage:  cunit-net-rtobackoff
*/

#include "socktest.h"

#include <net/route.h>
#include <proto/dos.h>

struct Library *SocketBase = NULL;

#define EARLY   5               /* seconds after which nothing may have come through */
#define SILENCE 32              /* seconds without a way through */

int init_suite(void)
{
    return SocketBase == NULL ? -1 : 0;
}

int clean_suite(void)
{
    return 0;
}

/* RTM_ADD or RTM_DELETE of the host route to 127.0.0.1. 0 or the errno. */
static int route(int type, int flags)
{
    struct { struct rt_msghdr h; struct sockaddr_in dst, gate; } m;
    int s = socket(PF_ROUTE, SOCK_RAW, 0), r = 0;

    if (s < 0)
        return Errno();
    memset(&m, 0, sizeof(m));
    m.h.rtm_msglen = sizeof(m);
    m.h.rtm_version = RTM_VERSION;
    m.h.rtm_type = type;
    m.h.rtm_flags = RTF_UP | RTF_HOST | flags;
    m.h.rtm_addrs = RTA_DST | RTA_GATEWAY;
    m.h.rtm_seq = 1;
    m.dst.sin_len = m.gate.sin_len = sizeof(m.dst);
    m.dst.sin_family = m.gate.sin_family = AF_INET;
    m.dst.sin_addr.s_addr = m.gate.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (send(s, (char *)&m, sizeof(m), 0) < 0)
        r = Errno();
    CloseSocket(s);
    return r;
}

/* The connection's retransmission timeout, ms; 0 once it is gone. */
static unsigned long rto(int fd)
{
    struct tcp_info ti;
    socklen_t len = sizeof(ti);

    memset(&ti, 0, sizeof(ti));
    if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &ti, &len) != 0 || ti.tcpi_state == 0)
        return 0;
    return ti.tcpi_rto / 1000;
}

void testRTOBACKOFF(void)
{
    unsigned long before, early, late;
    int c, s, i, err = -1, moved = 0, shut, reopened, got;
    socklen_t len = sizeof(err);
    char byte = 'x';

    CU_ASSERT_EQUAL_FATAL(st_tcp_pair(AF_INET, &c, &s), 0);
    for (i = 0; i < 10; i++)            /* round trips to measure */
        moved += send(c, &byte, 1, 0) == 1 && recv(s, &byte, 1, 0) == 1 &&
                 send(s, &byte, 1, 0) == 1 && recv(c, &byte, 1, 0) == 1;
    CU_ASSERT_EQUAL(moved, 10);
    before = rto(c);

    shut = route(RTM_DELETE, 0);
    if (shut == 0 && (shut = route(RTM_ADD, RTF_REJECT)) != 0)
        route(RTM_ADD, 0);
    CU_ASSERT_EQUAL(shut, 0);
    if (shut != 0) {
        CloseSocket(c);
        CloseSocket(s);
        return;
    }
    CU_ASSERT_EQUAL(send(c, &byte, 1, 0), 1);
    Delay(EARLY * 50);
    early = rto(c);
    got = sock_wait(s, 0, 0);           /* nothing came through: the bench */
    Delay((SILENCE - EARLY) * 50);
    late = rto(c);
    reopened = route(RTM_DELETE, RTF_REJECT);
    if (reopened == 0)
        reopened = route(RTM_ADD, 0);
    CU_ASSERT_EQUAL(reopened, 0);
    CU_ASSERT_EQUAL(got, 0);

    printf("\n    timeout %lu ms; %lu ms after %d s of silence, %lu ms after %d s", before, early, EARLY, late, SILENCE);
    /* the connection is there, and what it had to send arrives */
    CU_ASSERT(late != 0);
    got = sock_wait(s, 0, 30) > 0 && recv(s, &byte, 1, 0) == 1;
    getsockopt(c, SOL_SOCKET, SO_ERROR, &err, &len);
    printf("\n    the way open again: %s, error %d\n", got ? "the data arrives" : "nothing arrives", err);
    CU_ASSERT(got);
    CU_ASSERT_EQUAL(err, 0);
    CloseSocket(c);
    CloseSocket(s);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 4);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping RTOBACKOFF tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("RTOBACKOFF_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "a connection outlasts half a minute of silence", testRTOBACKOFF, ST_V4))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-RTOBACKOFF");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
