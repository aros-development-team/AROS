/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the vectors of sendmsg() and recvmsg(): the data goes
    out of and into them in order, and the array itself, the caller's, is
    left as it was - whole and partial transfers, empty vectors, errors.
    The stack used to advance iov_base and iov_len as it copied, so an array
    used again described nothing. What recvmsg() has to change in the
    msghdr (the name, the flags) it still does.

    Usage:  cunit-net-iovec
*/

#include "socktest.h"

struct Library *SocketBase = NULL;

#define BIG 400000

int init_suite(void) { return SocketBase == NULL ? -1 : 0; }
int clean_suite(void) { return 0; }

static void message(struct msghdr *mh, struct iovec *iov, int n)
{
    bzero(mh, sizeof(*mh));
    mh->msg_iov = iov;
    mh->msg_iovlen = n;
}

static void vector(struct iovec *iov, void *base, long len)
{
    iov->iov_base = base;
    iov->iov_len = len;
}

/* "abcdefghij" from four vectors, two of them empty, into three; twice
 * with the same arrays. */
static void exchange(int c, int s, struct sockaddr *to, socklen_t tolen, int stream)
{
    char a[] = "abc", b[] = "defghij", x[4], y[1], z[32];
    struct iovec o[4], osave[4], i[4], isave[4];
    struct sockaddr_storage from;
    struct msghdr mo, mi;
    int n;

    vector(&o[0], a, 0);
    vector(&o[1], a, 3);
    vector(&o[2], b, 0);
    vector(&o[3], b, 7);
    vector(&i[0], x, 4);
    vector(&i[1], y, 0);
    vector(&i[2], y, 1);
    vector(&i[3], z, sizeof(z));
    memcpy(osave, o, sizeof(o));
    memcpy(isave, i, sizeof(i));
    for (n = 0; n < 2; n++) {
        message(&mo, o, 4);
        mo.msg_name = (void *)to;
        mo.msg_namelen = tolen;
        CU_ASSERT_EQUAL(sendmsg(c, &mo, 0), 10);
        CU_ASSERT(memcmp(o, osave, sizeof(o)) == 0);
        CU_ASSERT(mo.msg_iov == o && mo.msg_iovlen == 4);

        memset(x, 0, sizeof(x));
        memset(z, 0, sizeof(z));
        y[0] = 0;
        message(&mi, i, 4);
        if (!stream) {
            mi.msg_name = (void *)&from;
            mi.msg_namelen = sizeof(from);
        }
        CU_ASSERT(sock_wait(s, 0, 3) > 0);
        CU_ASSERT_EQUAL(recvmsg(s, &mi, MSG_PEEK | MSG_DONTWAIT), 10);
        CU_ASSERT(memcmp(i, isave, sizeof(i)) == 0);
        if (!stream)
            mi.msg_namelen = sizeof(from);
        CU_ASSERT_EQUAL(recvmsg(s, &mi, MSG_DONTWAIT), 10);
        CU_ASSERT(memcmp(i, isave, sizeof(i)) == 0);
        CU_ASSERT(mi.msg_iov == i && mi.msg_iovlen == 4);
        CU_ASSERT(memcmp(x, "abcd", 4) == 0 && memcmp(y, "e", 1) == 0 && memcmp(z, "fghij", 6) == 0);
        if (!stream) {
            CU_ASSERT(mi.msg_namelen == tolen && from.ss_family == to->sa_family);
        }
    }
}

static void udp(int family)
{
    struct sockaddr_storage dst;
    unsigned short port;
    socklen_t len;
    int r = st_bound(family, SOCK_DGRAM, &port), s = socket(family, SOCK_DGRAM, 0);
    char big[64], small[8];
    struct iovec iov, save;
    struct msghdr mh;

    CU_ASSERT_FATAL(r >= 0 && s >= 0);
    len = st_loopback(family, &dst, port);
    exchange(s, r, (struct sockaddr *)&dst, len, 0);

    /* a datagram cut off: the rest is lost and the flags say so */
    memset(big, 'q', sizeof(big));
    CU_ASSERT_EQUAL(sendto(s, big, sizeof(big), 0, (struct sockaddr *)&dst, len), sizeof(big));
    vector(&iov, small, sizeof(small));
    save = iov;
    message(&mh, &iov, 1);
    CU_ASSERT(sock_wait(r, 0, 3) > 0);
    CU_ASSERT_EQUAL(recvmsg(r, &mh, MSG_DONTWAIT), sizeof(small));
    CU_ASSERT(mh.msg_flags & MSG_TRUNC);
    CU_ASSERT(memcmp(&iov, &save, sizeof(iov)) == 0);
    CloseSocket(s);
    CloseSocket(r);
}

static void tcp(int family)
{
    int c = -1, s = -1;

    CU_ASSERT_FATAL(st_tcp_pair(family, &c, &s) == 0);
    exchange(c, s, NULL, 0, 1);
    CloseSocket(c);
    CloseSocket(s);
}

void testIOVEC_UDP4(void) { udp(AF_INET); }
void testIOVEC_UDP6(void) { udp(AF_INET6); }
void testIOVEC_TCP4(void) { tcp(AF_INET); }
void testIOVEC_TCP6(void) { tcp(AF_INET6); }

/* More than the buffers hold, on a nonblocking socket: a part is taken, in
 * the middle of a vector; then nothing (EWOULDBLOCK). The caller goes on
 * from the count alone. */
void testIOVEC_PARTIAL(void)
{
    static const long cut[4] = { 1, 70000, 0, 129999 };
    static unsigned char data[BIG], back[BIG];
    struct iovec o[5], osave[5], i[3], isave[3];
    struct msghdr mh;
    long n, sent = 0, rcvd = 0, partial = 0, wouldblock = 0, changed = 0;
    int c = -1, s = -1, on = 1, k, idle = 0;

    CU_ASSERT_FATAL(st_tcp_pair(st_any_family(), &c, &s) == 0);
    IoctlSocket(c, FIONBIO, (char *)&on);
    IoctlSocket(s, FIONBIO, (char *)&on);
    for (n = 0; n < BIG; n++)
        data[n] = (unsigned char)(n * 7 + (n >> 8) * 13 + (n >> 16));

    while (rcvd < BIG && idle < 300) {
        /* what is left, in five vectors, until the peer is full */
        while (sent < BIG) {
            long off = sent;

            for (k = 0; k < 4; k++) {
                n = cut[k] < BIG - off ? cut[k] : BIG - off;
                vector(&o[k], data + off, n);
                off += n;
            }
            vector(&o[4], data + off, BIG - off);
            memcpy(osave, o, sizeof(o));
            message(&mh, o, 5);
            n = sendmsg(c, &mh, 0);
            changed += memcmp(o, osave, sizeof(o)) != 0;
            if (n < 0) {
                CU_ASSERT_EQUAL(Errno(), EWOULDBLOCK);
                wouldblock++;
                break;
            }
            partial += n < BIG - sent;
            sent += n;
        }
        vector(&i[0], back + rcvd, BIG - rcvd > 777 ? 777 : BIG - rcvd);
        vector(&i[1], back, 0);
        vector(&i[2], back + rcvd + i[0].iov_len, BIG - rcvd - i[0].iov_len);
        memcpy(isave, i, sizeof(i));
        message(&mh, i, 3);
        n = recvmsg(s, &mh, 0);
        changed += memcmp(i, isave, sizeof(i)) != 0;
        if (n > 0) {
            rcvd += n;
            idle = 0;
        } else {
            sock_wait(s, 0, 1);
            idle++;
        }
    }
    CU_ASSERT(partial > 0);
    CU_ASSERT(wouldblock > 0);
    CU_ASSERT_EQUAL(changed, 0);
    CU_ASSERT_EQUAL(rcvd, BIG);
    CU_ASSERT(memcmp(data, back, BIG) == 0);
    CloseSocket(c);
    CloseSocket(s);
}

/* Nothing sent or received: an error, and the array as it was. */
void testIOVEC_ERRORS(void)
{
    char buf[16];
    struct iovec iov[2], save[2];
    struct msghdr mh;
    int c = -1, s = -1;

    CU_ASSERT_FATAL(st_tcp_pair(st_any_family(), &c, &s) == 0);
    vector(&iov[0], buf, 5);
    vector(&iov[1], buf + 5, 11);
    memcpy(save, iov, sizeof(iov));
    message(&mh, iov, 2);
    CU_ASSERT_EQUAL(recvmsg(s, &mh, MSG_DONTWAIT), -1);
    CU_ASSERT_EQUAL(Errno(), EWOULDBLOCK);
    CU_ASSERT(memcmp(iov, save, sizeof(iov)) == 0);
    shutdown(c, 1);
    CU_ASSERT_EQUAL(sendmsg(c, &mh, 0), -1);
    CU_ASSERT_EQUAL(Errno(), EPIPE);
    CU_ASSERT(memcmp(iov, save, sizeof(iov)) == 0);
    /* no data at all to take: 0 bytes */
    vector(&iov[0], buf, 0);
    message(&mh, iov, 1);
    CU_ASSERT_EQUAL(sendmsg(s, &mh, 0), 0);
    CloseSocket(c);
    CloseSocket(s);
}

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping IOVEC tests\n");
        return 0;
    }
    if (CU_initialize_registry() != CUE_SUCCESS) {
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("IOVEC_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "UDP over IPv4", testIOVEC_UDP4, ST_V4) ||
        !st_add_test(p, "UDP over IPv6", testIOVEC_UDP6, ST_V6) ||
        !st_add_test(p, "TCP over IPv4", testIOVEC_TCP4, ST_V4) ||
        !st_add_test(p, "TCP over IPv6", testIOVEC_TCP6, ST_V6) ||
        !st_add_test(p, "partial transfers", testIOVEC_PARTIAL, ST_ANY) ||
        !st_add_test(p, "errors", testIOVEC_ERRORS, ST_ANY))
    {
        CU_cleanup_registry();
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-IOVEC");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    CloseLibrary(SocketBase);
    return CU_get_error();
}
