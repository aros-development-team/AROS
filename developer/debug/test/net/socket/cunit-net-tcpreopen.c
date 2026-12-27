/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for a connection opened again from the same port to the same
    port while the server's end of the last one is in TIME_WAIT: taken at once
    (RFC 9293 section 3.10.7.4 and MAY-2, RFC 6191), over loopback. The ISN
    must have moved on since the last one (RFC 9293 section 3.4.1, MUST-8).
*/

#include "socktest.h"

#include <proto/dos.h>

struct Library *SocketBase = NULL;

/* A connection from port cport (0: any; set) to the listener's, which the server's end
 * closes first. What it took to connect in ticks, or -1. With `data', the server sends
 * some: its last sequence number is then well above the one it began with. */
static int once(int family, int l, unsigned short lport, unsigned short *cport, int data)
{
    struct sockaddr_storage ss;
    struct DateStamp t0, t1;
    socklen_t len;
    struct timeval tv = { 5, 0 };
    long one = 1, zero = 0;
    int c, s, ticks = -1;

    c = socket(family, SOCK_STREAM, 0);
    if (c < 0)
        return -1;
    setsockopt(c, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    len = st_loopback(family, &ss, *cport);
    if (bind(c, (struct sockaddr *)&ss, len) != 0) {
        CloseSocket(c);
        return -1;
    }
    len = sizeof(ss);
    getsockname(c, (struct sockaddr *)&ss, &len);
    *cport = ((struct sockaddr_in *)&ss)->sin_port;
    len = st_loopback(family, &ss, lport);
    IoctlSocket(c, FIONBIO, (char *)&one);
    DateStamp(&t0);
    if ((connect(c, (struct sockaddr *)&ss, len) == 0 || Errno() == EINPROGRESS) &&
            sock_wait(l, 0, 4) > 0 && (s = accept(l, NULL, NULL)) >= 0) {
        static char b[1000];
        int n;

        DateStamp(&t1);
        ticks = (t1.ds_Minute - t0.ds_Minute) * 3000 + t1.ds_Tick - t0.ds_Tick;
        IoctlSocket(c, FIONBIO, (char *)&zero);
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
        for (n = 0; n < data && ticks >= 0; n++) {
            int got = 0;

            send(s, b, sizeof(b), 0);
            while (got < (int)sizeof(b)) {
                int r = recv(c, b, sizeof(b) - got, 0);

                if (r <= 0) {
                    ticks = -1;
                    break;
                }
                got += r;
            }
        }
        shutdown(s, 1);                     /* the server's FIN is first */
        while (recv(c, b, sizeof(b), 0) > 0)
            ;
        CloseSocket(s);
    }
    CloseSocket(c);
    return ticks;
}

/* Eight times, at other places in the 500 ms tick of the slow timers. The client tries a
 * SYN again after a second: what takes longer than half of one was not taken at once. */
static void reopen(int family, int data)
{
    struct sockaddr_storage ss;
    socklen_t len;
    unsigned short lport, cport;
    int i, l;

    l = socket(family, SOCK_STREAM, 0);
    len = st_loopback(family, &ss, 0);
    if (l < 0 || bind(l, (struct sockaddr *)&ss, len) != 0 || listen(l, 4) != 0) {
        CU_FAIL("no listener");
        if (l >= 0) CloseSocket(l);
        return;
    }
    len = sizeof(ss);
    getsockname(l, (struct sockaddr *)&ss, &len);
    lport = ((struct sockaddr_in *)&ss)->sin_port;
    for (i = 0; i < 8; i++) {
        int first, again;

        cport = 0;
        first = once(family, l, lport, &cport, data);
        Delay(5);
        again = once(family, l, lport, &cport, data);
        CU_ASSERT(first >= 0);
        CU_ASSERT(again >= 0 && again < 25);
        if (first < 0 || again < 0)
            break;                          /* the listener may have it yet */
        Delay(3 + i);
    }
    CloseSocket(l);
}

static void testREOPEN4(void) { reopen(AF_INET, 0); }
static void testREOPEN6(void) { reopen(AF_INET6, 0); }
static void testDATA4(void) { reopen(AF_INET, 60); }
static void testDATA6(void) { reopen(AF_INET6, 60); }

int init_suite(void) { return (SocketBase != NULL) ? 0 : -1; }
int clean_suite(void) { return 0; }

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping TCPREOPEN tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("TCPREOPEN_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "IPv4: opened again at once", testREOPEN4, ST_V4) ||
        !st_add_test(p, "IPv6: opened again at once", testREOPEN6, ST_V6) ||
        !st_add_test(p, "IPv4: and after the server sent 60 KB", testDATA4, ST_V4) ||
        !st_add_test(p, "IPv6: and after the server sent 60 KB", testDATA6, ST_V6))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-TCPREOPEN");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
