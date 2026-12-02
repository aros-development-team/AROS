/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.

    CUnit tests for the options of a segment that is not the peer's, on a
    connection that has its handshake behind it. Options are agreed on by
    the handshake's SYNs (RFC 9293 section 3.7.1, RFC 7323); a later SYN is
    answered with a challenge ACK (RFC 5961 section 4) and changes nothing,
    whatever its sequence number, and a segment outside the window does not
    change TS.Recent. The segments are made with a raw socket, over
    loopback.
*/

#include "socktest.h"

#include <proto/dos.h>
#include <proto/miami.h>
#include <sys/sysctl.h>
#include <netinet/in_systm.h>
#include <netinet/ip.h>
#include <netinet/tcp_timer.h>
#include <netinet/tcp_var.h>

struct Library *SocketBase = NULL;
struct Library *MiamiBase = NULL;

struct conn
{
    int family, l, c, s;                /* listener, client's end, server's */
    unsigned short cport, sport;        /* network order */
};

static int conn_open(struct conn *k, int family)
{
    struct sockaddr_storage ss;
    socklen_t len;
    long one = 1;

    k->family = family;
    k->c = k->s = -1;
    k->l = socket(family, SOCK_STREAM, 0);
    len = st_loopback(family, &ss, 0);
    if (k->l < 0 || bind(k->l, (struct sockaddr *)&ss, len) != 0 || listen(k->l, 1) != 0)
        return 0;
    len = sizeof(ss);
    getsockname(k->l, (struct sockaddr *)&ss, &len);
    k->sport = ((struct sockaddr_in *)&ss)->sin_port;
    k->c = socket(family, SOCK_STREAM, 0);
    len = st_loopback(family, &ss, k->sport);
    if (k->c < 0 || connect(k->c, (struct sockaddr *)&ss, len) != 0)
        return 0;
    len = sizeof(ss);
    getsockname(k->c, (struct sockaddr *)&ss, &len);
    k->cport = ((struct sockaddr_in *)&ss)->sin_port;
    if (sock_wait(k->l, 0, 5) <= 0 || (k->s = accept(k->l, NULL, NULL)) < 0)
        return 0;
    IoctlSocket(k->s, FIONBIO, (char *)&one);
    return 1;
}

static void conn_close(struct conn *k)
{
    if (k->s >= 0) CloseSocket(k->s);
    if (k->c >= 0) CloseSocket(k->c);
    if (k->l >= 0) CloseSocket(k->l);
}

/* Whether what the client sends still comes in at the server's end. */
static int passes(struct conn *k)
{
    char b[100];
    int got = 0, n;

    memset(b, 'x', sizeof(b));
    if (send(k->c, b, sizeof(b), 0) != sizeof(b))
        return 0;
    while (got < (int)sizeof(b) && sock_wait(k->s, 0, 3) > 0 &&
            (n = recv(k->s, b, sizeof(b), 0)) > 0)
        got += n;
    return got == sizeof(b);
}

static unsigned long sum16(const unsigned char *p, int n)
{
    unsigned long t = 0;

    for (; n > 1; p += 2, n -= 2)
        t += (unsigned long)p[0] << 8 | p[1];
    return t;
}

/* A segment from the client's address and port to the server's end, of a sequence
 * number (its first byte high) that has nothing to do with the connection's. 0 if it
 * cannot be sent. */
static int segment(struct conn *k, int flags, int high, const unsigned char *opt, int optlen)
{
    unsigned char seg[60], *th = seg;
    struct sockaddr_storage to;
    socklen_t tolen = st_loopback(k->family, &to, 0);
    int len = 20 + optlen, fd, ok, on = 1;

    memset(seg, 0, sizeof(seg));
    memcpy(th, &k->cport, 2);
    memcpy(th + 2, &k->sport, 2);
    th[4] = high; th[5] = 0x34; th[6] = 0x56; th[7] = 0x78;
    th[12] = (len / 4) << 4;
    th[13] = flags;
    th[14] = 0x20;
    memcpy(th + 20, opt, optlen);
    fd = socket(k->family, SOCK_RAW, IPPROTO_TCP);
    if (fd < 0)
        return 0;
    if (k->family == AF_INET) {
        struct { struct ip ip; unsigned char tcp[60]; } pkt;
        unsigned long t = 0x7f00 + 1 + 0x7f00 + 1 + IPPROTO_TCP + len + sum16(seg, len);

        while (t >> 16)
            t = (t & 0xffff) + (t >> 16);
        t = ~t & 0xffff;
        th[16] = t >> 8;
        th[17] = t & 0xff;
        memset(&pkt, 0, sizeof(pkt));
        pkt.ip.ip_v = IPVERSION;
        pkt.ip.ip_hl = sizeof(struct ip) >> 2;
        pkt.ip.ip_len = sizeof(struct ip) + len;        /* host order, as BSD has it */
        pkt.ip.ip_ttl = 64;
        pkt.ip.ip_p = IPPROTO_TCP;
        pkt.ip.ip_src.s_addr = htonl(INADDR_LOOPBACK);
        pkt.ip.ip_dst.s_addr = htonl(INADDR_LOOPBACK);
        memcpy(pkt.tcp, seg, len);
        ok = setsockopt(fd, IPPROTO_IP, IP_HDRINCL, &on, sizeof(on)) == 0 &&
             sendto(fd, (char *)&pkt, sizeof(struct ip) + len, 0,
                 (struct sockaddr *)&to, tolen) == (int)sizeof(struct ip) + len;
    } else {
        unsigned long t = 1 + 1 + IPPROTO_TCP + len + sum16(seg, len);  /* ::1 and ::1 */

        while (t >> 16)
            t = (t & 0xffff) + (t >> 16);
        t = ~t & 0xffff;
        th[16] = t >> 8;
        th[17] = t & 0xff;
        ok = sendto(fd, (char *)seg, len, 0, (struct sockaddr *)&to, tolen) == len;
    }
    CloseSocket(fd);
    Delay(5);
    return ok;
}

#define SYN     0x02
#define ACK     0x10

#define NEED(x) do { if (!(x)) { CU_FAIL(#x); conn_close(&k); return; } } while (0)

int init_suite(void) { return (SocketBase != NULL) ? 0 : -1; }
int clean_suite(void) { return 0; }

/*
 * Timestamps half the number space apart, and sequence numbers too: whatever the
 * connection's own are, one of the two timestamps is newer, and one of the two
 * segments before the window and one beyond it. Taken over, PAWS would drop what
 * comes next. Only a segment that is acceptable may change TS.Recent (RFC 7323
 * section 5.3, R2 before R3).
 */
static void timestamps(int family, int flags)
{
    static const unsigned char high[2] = { 0x10, 0x90 };
    struct conn k;
    int i;

    NEED(conn_open(&k, family));
    NEED(passes(&k));
    for (i = 0; i < 4; i++) {           /* all on one connection: its numbers are its own */
        unsigned char opt[12] = { 1, 1, 8, 10, 0, 0, 0, 1, 0, 0, 0, 0 };

        opt[4] = high[i & 1];
        NEED(segment(&k, flags, high[i >> 1], opt, sizeof(opt)));
        CU_ASSERT(passes(&k));
    }
    conn_close(&k);
}

/* An MSS of 536: the connection's stays what it was. */
static void mss(int family)
{
    static const unsigned char opt[4] = { 2, 4, 2, 24 };
    struct conn k;
    int before = 0, after = 0;
    socklen_t len = sizeof(before);

    NEED(conn_open(&k, family));
    NEED(passes(&k));
    NEED(getsockopt(k.s, IPPROTO_TCP, TCP_MAXSEG, &before, &len) == 0 && before > 536);
    NEED(segment(&k, SYN, 0x12, opt, sizeof(opt)));
    len = sizeof(after);
    CU_ASSERT(getsockopt(k.s, IPPROTO_TCP, TCP_MAXSEG, &after, &len) == 0);
    CU_ASSERT_EQUAL(after, before);
    CU_ASSERT(passes(&k));
    conn_close(&k);
}

/* The ACKs without data that went out, of the whole stack. 0 if that is not known. */
static int acks(u_long *n)
{
    LONG name[4] = { CTL_NET, PF_INET, IPPROTO_TCP, TCPCTL_STATS };
    struct tcpstat st;
    LONG len = sizeof(st);

    if (MiamiBase == NULL || MiamiSysCtl(name, 4, &st, &len, NULL, 0, 0) != 0)
        return 0;
    *n = st.tcps_sndacks;
    return 1;
}

/* A SYN before the window and one beyond it: a challenge ACK for each (RFC 5961
 * section 4.2, "irrespective of the sequence number"), in every synchronized state
 * the server's end can be put in. And for a SYN with an ACK, as a peer repeats it
 * whose handshake's last ACK was lost. */
static void challenge(int family, int flags, int closing)
{
    static const unsigned char high[2] = { 0x10, 0x90 };
    struct conn k;
    u_long before, after;
    int i;

    NEED(conn_open(&k, family));
    NEED(passes(&k));
    if (closing) {
        shutdown(closing == 1 ? k.c : k.s, 1);      /* CLOSE_WAIT, FIN_WAIT_2 */
        Delay(25);
    }
    for (i = 0; i < 2; i++) {
        Delay(25);                                  /* the delayed ACKs are out */
        NEED(acks(&before));
        NEED(segment(&k, flags, high[i], (const unsigned char *)"", 0));
        NEED(acks(&after));
        CU_ASSERT_EQUAL(after - before, 1);
    }
    if (closing != 1)
        CU_ASSERT(passes(&k));
    conn_close(&k);
}

/* No options at all: nothing changes either (and checks the bench). */
static void bare(int family)
{
    struct conn k;

    NEED(conn_open(&k, family));
    NEED(segment(&k, SYN, 0x12, (const unsigned char *)"", 0));
    CU_ASSERT(passes(&k));
    conn_close(&k);
}

static void testBARE4(void) { bare(AF_INET); }
static void testBARE6(void) { bare(AF_INET6); }
static void testCH4(void) { challenge(AF_INET, SYN, 0); }
static void testCH6(void) { challenge(AF_INET6, SYN, 0); }
static void testCHA4(void) { challenge(AF_INET, SYN | ACK, 0); }
static void testCHA6(void) { challenge(AF_INET6, SYN | ACK, 0); }
static void testCHC4(void) { challenge(AF_INET, SYN, 1); challenge(AF_INET, SYN, 2); }
static void testCHC6(void) { challenge(AF_INET6, SYN, 1); challenge(AF_INET6, SYN, 2); }
static void testTS4(void) { timestamps(AF_INET, SYN); }
static void testTS6(void) { timestamps(AF_INET6, SYN); }
static void testACKTS4(void) { timestamps(AF_INET, ACK); }
static void testACKTS6(void) { timestamps(AF_INET6, ACK); }
static void testMSS4(void) { mss(AF_INET); }
static void testMSS6(void) { mss(AF_INET6); }

int main(void)
{
    CU_pSuite p;

    SocketBase = OpenLibrary("bsdsocket.library", 3);
    if (SocketBase == NULL) {
        printf("bsdsocket.library not available - skipping TCPSYNOPT tests\n");
        return 0;
    }
    MiamiBase = OpenLibrary("miami.library", 0);
    if (CU_initialize_registry() != CUE_SUCCESS) {
        if (MiamiBase) CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    p = CU_add_suite("TCPSYNOPT_Suite", init_suite, clean_suite);
    if (p == NULL ||
        !st_add_test(p, "IPv4: a SYN without options", testBARE4, ST_V4) ||
        !st_add_test(p, "IPv6: a SYN without options", testBARE6, ST_V6) ||
        !st_add_test(p, "IPv4: a SYN gets a challenge ACK, before the window and beyond it", testCH4, ST_V4) ||
        !st_add_test(p, "IPv6: a SYN gets a challenge ACK, before the window and beyond it", testCH6, ST_V6) ||
        !st_add_test(p, "IPv4: one with an ACK too", testCHA4, ST_V4) ||
        !st_add_test(p, "IPv6: one with an ACK too", testCHA6, ST_V6) ||
        !st_add_test(p, "IPv4: in CLOSE_WAIT and FIN_WAIT_2 too", testCHC4, ST_V4) ||
        !st_add_test(p, "IPv6: in CLOSE_WAIT and FIN_WAIT_2 too", testCHC6, ST_V6) ||
        !st_add_test(p, "IPv4: a SYN's timestamps are not taken over", testTS4, ST_V4) ||
        !st_add_test(p, "IPv6: a SYN's timestamps are not taken over", testTS6, ST_V6) ||
        !st_add_test(p, "IPv4: nor those of a segment outside the window", testACKTS4, ST_V4) ||
        !st_add_test(p, "IPv6: nor those of a segment outside the window", testACKTS6, ST_V6) ||
        !st_add_test(p, "IPv4: a SYN's MSS is not taken over", testMSS4, ST_V4) ||
        !st_add_test(p, "IPv6: a SYN's MSS is not taken over", testMSS6, ST_V6))
    {
        CU_cleanup_registry();
        if (MiamiBase) CloseLibrary(MiamiBase);
        CloseLibrary(SocketBase);
        return CU_get_error();
    }
    CU_basic_set_mode(CU_BRM_VERBOSE);
    CU_basic_run_tests();
    CU_basic_set_mode(CU_BRM_SILENT);
    CU_automated_package_name_set("NetUnitTests");
    CU_set_output_filename("Net-TCPSYNOPT");
    CU_automated_enable_junit_xml(CU_TRUE);
    CU_automated_run_tests();
    CU_cleanup_registry();
    if (MiamiBase) CloseLibrary(MiamiBase);
    CloseLibrary(SocketBase);
    return CU_get_error();
}
