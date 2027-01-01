/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for bsdsocket.library UDP over the loopback interface (IPv4,
    or IPv6 where the stack has no IPv4): sendto/recvfrom, connected UDP,
    multiple datagrams and bound names; and, over IPv4,
    a connected socket that keeps sending to a closed port, at a pace well
    under the ICMP error rate limit, keeps getting ECONNREFUSED: the limit
    refills as time passes, also while no TCP connection exists.
*/

#include "socktest.h"
#include <proto/dos.h>

struct Library *SocketBase = NULL;

/* The family of the tests that are about UDP, not about a family. */
#define FAM st_any_family()

int init_suite(void) { return (SocketBase != NULL) ? 0 : -1; }
int clean_suite(void) { return 0; }

void testUDP_SENDTO(void)
{
    unsigned short nport;
    int rfd, cfd, r;
    struct sockaddr_storage dst, src;
    socklen_t len;
    char buf[32];

    rfd = st_bound(FAM, SOCK_DGRAM, &nport);
    CU_ASSERT(rfd >= 0);
    if (rfd < 0)
        return;
    cfd = socket(FAM, SOCK_DGRAM, 0);
    CU_ASSERT(cfd >= 0);
    if (cfd < 0) {
        CloseSocket(rfd);
        return;
    }
    len = st_loopback(FAM, &dst, nport);
    CU_ASSERT_EQUAL(sendto(cfd, "ping", 4, 0, (struct sockaddr *)&dst, len), 4);

    CU_ASSERT(sock_wait(rfd, 0, 3) > 0);
    len = sizeof(src);
    r = recvfrom(rfd, buf, sizeof(buf), 0, (struct sockaddr *)&src, &len);
    CU_ASSERT_EQUAL(r, 4);
    CU_ASSERT(r == 4 && memcmp(buf, "ping", 4) == 0);
    CU_ASSERT_EQUAL(src.ss_family, FAM);
    CloseSocket(cfd);
    CloseSocket(rfd);
}

void testUDP_CONNECTED(void)
{
    unsigned short nport;
    int rfd, cfd, r;
    struct sockaddr_storage dst;
    socklen_t len;
    char buf[32];

    rfd = st_bound(FAM, SOCK_DGRAM, &nport);
    CU_ASSERT(rfd >= 0);
    if (rfd < 0)
        return;
    cfd = socket(FAM, SOCK_DGRAM, 0);
    CU_ASSERT(cfd >= 0);
    if (cfd < 0) {
        CloseSocket(rfd);
        return;
    }
    len = st_loopback(FAM, &dst, nport);
    /* connect() on a datagram socket fixes the default destination. */
    CU_ASSERT_EQUAL(connect(cfd, (struct sockaddr *)&dst, len), 0);
    CU_ASSERT_EQUAL(send(cfd, "data", 4, 0), 4);
    CU_ASSERT(sock_wait(rfd, 0, 3) > 0);
    r = recv(rfd, buf, sizeof(buf), 0);
    CU_ASSERT_EQUAL(r, 4);
    CU_ASSERT(r == 4 && memcmp(buf, "data", 4) == 0);
    CloseSocket(cfd);
    CloseSocket(rfd);
}

void testUDP_MULTI(void)
{
    unsigned short nport;
    int rfd, cfd, i, got = 0;
    struct sockaddr_storage dst;
    socklen_t len;
    char buf[32];

    rfd = st_bound(FAM, SOCK_DGRAM, &nport);
    CU_ASSERT(rfd >= 0);
    if (rfd < 0)
        return;
    cfd = socket(FAM, SOCK_DGRAM, 0);
    CU_ASSERT(cfd >= 0);
    if (cfd < 0) {
        CloseSocket(rfd);
        return;
    }
    len = st_loopback(FAM, &dst, nport);
    for (i = 0; i < 4; i++)
        CU_ASSERT_EQUAL(sendto(cfd, "x", 1, 0,
            (struct sockaddr *)&dst, len), 1);
    for (i = 0; i < 4; i++) {
        if (sock_wait(rfd, 0, 3) <= 0)
            break;
        if (recv(rfd, buf, sizeof(buf), 0) == 1)
            got++;
    }
    CU_ASSERT_EQUAL(got, 4);
    CloseSocket(cfd);
    CloseSocket(rfd);
}

void testUDP_GETSOCKNAME(void)
{
    unsigned short nport = 0;
    int rfd = st_bound(FAM, SOCK_DGRAM, &nport);

    CU_ASSERT(rfd >= 0);
    if (rfd < 0)
        return;
    CU_ASSERT(nport != 0);		/* an ephemeral port was assigned */
    CloseSocket(rfd);
}

/* 30 datagrams to a closed port, about 3 a second: each one's ICMP Port
 * Unreachable must come back as ECONNREFUSED - the rate limit lets 10 a
 * second through (ip_icmp.c). */
void testUDP_REFUSED_PACED(void)
{
    unsigned short nport;
    struct sockaddr_storage ss;
    socklen_t len;
    long on = 1;
    char buf[4];
    int tmp, c, i, refused = 0;

    tmp = st_bound(AF_INET, SOCK_DGRAM, &nport);      /* a port nobody has */
    CU_ASSERT_FATAL(tmp >= 0);
    CloseSocket(tmp);
    c = socket(AF_INET, SOCK_DGRAM, 0);
    CU_ASSERT_FATAL(c >= 0);
    len = st_loopback(AF_INET, &ss, nport);
    CU_ASSERT_EQUAL(connect(c, (struct sockaddr *)&ss, len), 0);
    IoctlSocket(c, FIONBIO, (char *)&on);
    for (i = 0; i < 30; i++) {
        if (send(c, "x", 1, 0) < 0 && Errno() == ECONNREFUSED) {
            refused++;
            continue;
        }
        Delay(15);
        if (recv(c, buf, sizeof(buf), 0) < 0 && Errno() == ECONNREFUSED)
            refused++;
    }
    CloseSocket(c);
    CU_ASSERT(refused >= 25);
}

/*
 * dhclient opens a socket per interface and a fallback on the same
 * port. A unicast reply must reach the interface socket in either
 * creation order. An explicit local address still wins over INADDR_ANY.
 */
static void udp_shared_port(int device_first, int exact)
{
    struct sockaddr_storage addr;
    socklen_t len;
    int fd[2] = { -1, -1 };
    int sender = -1, one = 1, i;
    int device = device_first ? 0 : 1;
    int winner = exact ? 1 - device : device;
    unsigned short port = 0;

    for (i = 0; i < 2; i++) {
        fd[i] = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd[i] < 0 ||
            setsockopt(fd[i], SOL_SOCKET, SO_REUSEPORT, (char *)&one, sizeof(one)) < 0)
            goto failed;
        if (exact && i != device)
            len = st_loopback(AF_INET, &addr, port);
        else
            len = st_wildcard(AF_INET, &addr, port);
        if (bind(fd[i], (struct sockaddr *)&addr, len) < 0)
            goto failed;
        if (i == device &&
            setsockopt(fd[i], SOL_SOCKET, SO_BINDTODEVICE, (char *)"lo0", 3) < 0)
            goto failed;
        len = sizeof(addr);
        if (getsockname(fd[i], (struct sockaddr *)&addr, &len) < 0)
            goto failed;
        port = st_port(&addr);
    }
    sender = socket(AF_INET, SOCK_DGRAM, 0);
    len = st_loopback(AF_INET, &addr, port);
    if (sender < 0 || sendto(sender, "x", 1, 0, (struct sockaddr *)&addr, len) != 1)
        goto failed;
    CU_ASSERT_EQUAL(sock_wait(fd[winner], 0, 2), 1);
    CU_ASSERT_EQUAL(sock_wait(fd[1 - winner], 0, 0), 0);
    goto out;

failed:
    CU_FAIL("could not set up shared UDP port");
out:
    for (i = 0; i < 2; i++) {
        if (fd[i] >= 0)
            CloseSocket(fd[i]);
    }
    if (sender >= 0)
        CloseSocket(sender);
}

void testUDP_SHARED_PORT(void)
{
    udp_shared_port(1, 0);
    udp_shared_port(0, 0);
    udp_shared_port(0, 1);
    udp_shared_port(1, 1);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping UDP tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("UDP_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "sendto/recvfrom", testUDP_SENDTO, ST_ANY) ||
        !st_add_test(p, "shared UDP port", testUDP_SHARED_PORT, ST_V4) ||
        !st_add_test(p, "connected UDP", testUDP_CONNECTED, ST_ANY) ||
        !st_add_test(p, "multiple datagrams", testUDP_MULTI, ST_ANY) ||
        !st_add_test(p, "bind/getsockname", testUDP_GETSOCKNAME, ST_ANY) ||
        !st_add_test(p, "a closed port keeps refusing, paced", testUDP_REFUSED_PACED, ST_V4))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-UDP");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
