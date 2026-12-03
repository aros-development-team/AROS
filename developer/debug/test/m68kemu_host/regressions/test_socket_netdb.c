/*
    Copyright (C) 2026, The AROS Development Team. All rights reserved.
    Author: Michele Dipace (@kaffeine1)

    Host regression for reverse host, service port and protocol lookups.
*/

#define SOCKET_BRIDGE_FOCUSED
#include "test_socket_bridge.c"

static BOOL inside(ULONG addr, ULONG len, ULONG begin, ULONG end)
{
    return begin && addr >= begin && addr <= end && len <= end - addr;
}

static BOOL result_string(ULONG addr, ULONG begin, ULONG end, const char *text)
{
    size_t len = strnlen(text, 256) + 1;   /* fixture literals are short */

    return inside(addr, len, begin, end) && !memcmp(mem + addr, text, len);
}

int main(void)
{
    const ULONG input = 0x5000, proto = 0x5100, tags = 0x5200, herrno_cell = 0x5300;
    ULONG block, host, service, protocol, alias, addrs, end, text_addr, ntoa;
    char long_alias[300];
    int calls;

    start_socket_fixture();

    memcpy(mem + input, he_a1, sizeof(he_a1));
    reverse_guest_addr = mem + input;
    R.a[0] = input;
    R.d[0] = sizeof(he_a1);
    R.d[1] = 2;
    host = call_socket(216);
    block = the_ts.sock_netdb;
    CHECK(block && host == block + TEST_NETDB_HOST && last.d == AF_INET &&
          last.len == (LONG)sizeof(he_a1) && !memcmp(&last.sa.sin_addr, he_a1, sizeof(he_a1)),
          "reverse lookup forwards an IPv4 address in network byte order");
    CHECK(gil_releases == 1 && gil_held && !blocked_with_gil && !reverse_borrowed_guest_addr,
          "reverse lookup uses a local copy with the guest lock released");

    end = block + TEST_NETDB_SERV;
    addrs = r32(host + 16);
    CHECK(inside(host, 20, block, end) && r32(host + 8) == 2 && r32(host + 12) == 4 &&
          result_string(r32(host), block, end, "example.com"), "reverse lookup uses the guest hostent layout");
    CHECK(inside(addrs, 12, block, end) && inside(r32(addrs), 4, block, end) &&
          !memcmp(mem + r32(addrs), he_a1, sizeof(he_a1)) && r32(addrs + 8) == 0,
          "host addresses are bounded guest pointers followed by a terminator");

    calls = native_calls;
    R.a[0] = sizeof(mem) - 3;
    CHECK(call_socket(216) == 0 && native_calls == calls, "short input span is rejected");
    R.a[0] = input;
    R.d[0] = 16;
    CHECK(call_socket(216) == 0 && native_calls == calls, "16-byte addresses are rejected");
    R.d[0] = 4;
    R.d[1] = 10;
    CHECK(call_socket(216) == 0 && native_calls == calls, "non-IPv4 addresses are rejected");

    w32(tags, SBTM_SETVAL(SBTC_HERRNOLONGPTR));
    w32(tags + 4, herrno_cell);
    w32(tags + 8, TAG_DONE);
    CHECK(call_socket_taglist(tags) == 0, "register a guest h_errno cell");
    R.a[0] = input;
    R.d[1] = 2;
    w32(input, 0xC0000201);
    CHECK(call_socket(216) == 0 && r32(herrno_cell) == (ULONG)herr_now,
          "failed reverse lookup returns NULL and stores native h_errno");

    /* Deliberately use a port with both bytes nonzero. */
    memcpy(mem + proto, "tcp", 4);
    memcpy(mem + input, "\x01\xBB", 2);
    {
        UWORD network_port;

        memcpy(&network_port, mem + input, sizeof(network_port));
        se_http.s_port = network_port;
    }
    se_http.s_name = "https";
    se_http.s_aliases = se_alias;
    se_http.s_proto = "tcp";
    R.a[0] = proto;
    R.d[0] = 443;
    service = call_socket(240);
    end = block + TEST_NETDB_NTOA;
    alias = r32(service + 4);
    CHECK(block && service == block + TEST_NETDB_SERV && last.val == se_http.s_port &&
          !strcmp(last_proto, "tcp"), "getservbyport converts D0 to native network order and reads protocol from A0");
    CHECK(inside(service, 16, block + TEST_NETDB_SERV, end) && r32(service + 8) == 443 &&
          result_string(r32(service), service, end, "https") &&
          result_string(r32(service + 12), service, end, "tcp"), "getservbyport returns a guest servent");
    CHECK(inside(alias, 8, service, end) && r32(alias + 4) == 0 &&
          result_string(r32(alias), service, end, "www"), "service aliases stay in the service slot");
    R.a[0] = 0;
    CHECK(service && call_socket(240) == service && !strcmp(last_proto, "(null)"), "service protocol may be NULL");
    R.d[0] = 444;
    CHECK(call_socket(240) == 0, "unknown port returns NULL");
    R.d[0] = 443;
    R.a[0] = sizeof(mem) - 1;
    mem[R.a[0]] = 'a';
    calls = native_calls;
    CHECK(call_socket(240) == 0 && native_calls == calls, "unterminated service protocol is rejected");
    R.a[0] = 0;
    R.d[0] = 0x10000 + 443;
    CHECK(call_socket(240) == 0 && native_calls == calls, "a port wider than 16 bits is rejected");

    w32(tags, SBTM_GETVAL(SBTC_ERRNOSTRPTR));
    w32(tags + 4, 35);
    CHECK(call_socket_taglist(tags) == 0, "prepare an independent error string");
    text_addr = r32(tags + 4);
    R.d[0] = 0xC0000201;
    ntoa = call_socket(174);

    R.a[0] = proto;
    protocol = call_socket(246);
    end = block + TEST_NETDB_SIZE;
    alias = r32(protocol + 4);
    CHECK(block && protocol == block + TEST_NETDB_PROTO && !strcmp(last_name, "tcp"),
          "getprotobyname reaches the protocol database");
    CHECK(inside(protocol, 12, block, end) && r32(protocol + 8) == 6 &&
          result_string(r32(protocol), protocol, end, "tcp"), "the protoent contains the guest name and a big-endian number");
    CHECK(inside(alias, 8, protocol, end) && r32(alias + 4) == 0 &&
          result_string(r32(alias), protocol, end, "TCP"), "the protoent has bounded guest aliases");
    R.d[0] = 6;
    CHECK(protocol && call_socket(252) == protocol && last.p == 6, "getprotobynumber reuses the protocol slot");
    R.d[0] = (ULONG)-1;
    CHECK(call_socket(252) == 0 && last.p == -1, "unknown signed protocol numbers return NULL");
    R.a[0] = sizeof(mem) - 1;
    calls = native_calls;
    CHECK(call_socket(246) == 0 && native_calls == calls, "unterminated protocol name is rejected");

    memset(long_alias, 'Z', sizeof(long_alias) - 1);
    long_alias[sizeof(long_alias) - 1] = 0;
    pe_alias[0] = long_alias;
    R.d[0] = 6;
    if (block)
        mem[end] = 0xBA;
    protocol = call_socket(252);
    alias = r32(protocol + 4);
    CHECK(inside(alias, 4, protocol, end) && r32(alias) == 0 && mem[end] == 0xBA,
          "oversized protocol aliases are omitted and do not overflow the block");

    CHECK(result_string(r32(host), block, block + TEST_NETDB_SERV, "example.com") &&
          result_string(r32(service), service, block + TEST_NETDB_NTOA, "https") &&
          result_string(ntoa, block + TEST_NETDB_NTOA, block + TEST_NETDB_PROTO, "192.0.2.1") &&
          result_string(text_addr, block + TEST_NETDB_NTOA, block + TEST_NETDB_PROTO, native_errno_35),
          "protocol lookups preserve host, service, address text and errno results");
    current_ts = &other_ts;
    heap_full = 1;
    CHECK(call_socket(252) == 0 && !other_ts.sock_netdb, "protocol lookup without a guest block returns NULL");

    printf("m68kemu socket netdb: %u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
