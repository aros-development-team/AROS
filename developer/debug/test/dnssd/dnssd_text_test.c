/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * dnssd_text_test - dnssd.library's helpers for what its events carry: an
 * address as text and back (RFC 5952), TXT data made and read item by item
 * (RFC 6763 section 6). They need no session, nor mdnsd.
 */

#include <exec/types.h>
#include <proto/exec.h>
#include <proto/dnssd.h>

#include <stdio.h>
#include <string.h>

struct Library *DNSSDBase;

static int failures;

#define CHECK(condition, text) do { \
    if (!(condition)) { \
        ++failures; \
        fprintf(stderr, "FAIL %s\n", text); \
    } \
} while (0)

static struct DNSSDAddress
v6(const char *bytes16, ULONG link)
{
    struct DNSSDAddress a;

    memset(&a, 0, sizeof(a));
    a.da_Family = DNSSD_FAMILY_IPV6;
    a.da_Length = 16;
    a.da_Interface = link;
    memcpy(a.da_Bytes, bytes16, 16);
    return a;
}

/* text as an address and back is text again */
static void
round_trip(const char *text)
{
    struct DNSSDAddress a;
    char back[64];
    char what[128];

    snprintf(what, sizeof(what), "\"%s\" read and written back", text);
    CHECK(DNSSD_TextToAddress((CONST_STRPTR)text, &a) == DNSSD_OK &&
          DNSSD_AddressToText(&a, (STRPTR)back, sizeof(back)) == (LONG)strnlen(text, sizeof(back)) &&
          strcmp(back, text) == 0, what);
}

static void
refused(const char *text)
{
    struct DNSSDAddress a;
    char what[128];

    snprintf(what, sizeof(what), "\"%s\" is not an address", text);
    CHECK(DNSSD_TextToAddress((CONST_STRPTR)text, &a) == DNSSD_ERR_BADPARAM, what);
}

static void
addresses(void)
{
    struct DNSSDAddress a;
    char text[64];

    memset(&a, 0, sizeof(a));
    a.da_Family = DNSSD_FAMILY_IPV4;
    a.da_Length = 4;
    a.da_Bytes[0] = 192; a.da_Bytes[1] = 168; a.da_Bytes[2] = 1; a.da_Bytes[3] = 2;
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) == 11 &&
          strcmp(text, "192.168.1.2") == 0, "IPv4");
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, 11) == -1 && text[0] == '\0',
          "IPv4 one byte too small: -1, empty");
    a = v6("\x20\x01\x0d\xb8\0\0\0\0\0\0\0\0\0\0\0\x01", 0);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) >= 0 &&
          strcmp(text, "2001:db8::1") == 0, "IPv6, the zeros as ::");
    a = v6("\x20\x01\x0d\xb8\0\0\0\0\0\x01\0\0\0\0\0\x01", 0);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) >= 0 &&
          strcmp(text, "2001:db8::1:0:0:1") == 0, "the first of two equal runs as ::");
    a = v6("\x20\x01\x0d\xb8\0\0\0\x01\0\x01\0\x01\0\x01\0\x01", 0);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) >= 0 &&
          strcmp(text, "2001:db8:0:1:1:1:1:1") == 0, "one zero group is not ::");
    a = v6("\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0", 0);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) == 2 &&
          strcmp(text, "::") == 0, "all zeros");
    a = v6("\xfe\x80\0\0\0\0\0\0\0\0\0\0\0\0\0\x01", 2);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) >= 0 &&
          strcmp(text, "fe80::1%2") == 0, "link-local with its interface");
    a = v6("\x20\x01\x0d\xb8\0\0\0\0\0\0\0\0\0\0\0\x01", 2);
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) >= 0 &&
          strcmp(text, "2001:db8::1") == 0, "global: no interface");
    a.da_Family = 5;
    CHECK(DNSSD_AddressToText(&a, (STRPTR)text, sizeof(text)) == -1 && text[0] == '\0',
          "no family: -1, empty");

    round_trip("10.0.0.1");
    round_trip("255.255.255.255");
    round_trip("2001:db8::1");
    round_trip("::1");
    round_trip("fe80::1%2");
    round_trip("2001:db8:0:1:1:1:1:1");
    CHECK(DNSSD_TextToAddress((CONST_STRPTR)"FE80::A%3", &a) == DNSSD_OK &&
          a.da_Interface == 3 && a.da_Bytes[15] == 0x0a, "upper case hex");
    refused("1.2.3");
    refused("256.1.1.1");
    refused("1.2.3.4.5");
    refused("1:2:3");
    refused("1::2::3");
    refused("fe80::1%");
    refused("fe80::1%x");
    refused("12345::1");
    refused("");
}

static void
txt(void)
{
    UBYTE data[64], value[16];
    ULONG length = 0;

    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"path",
              "/x", 2) == DNSSD_OK && length == 8 &&
          memcmp(data, "\x07path=/x", 8) == 0, "key=value");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"ro",
              NULL, 0) == DNSSD_OK && length == 11 &&
          memcmp(data + 8, "\x02ro", 3) == 0, "a key alone");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"e",
              "", 0) == DNSSD_OK && length == 14 &&
          memcmp(data + 11, "\x02" "e=", 3) == 0, "an empty value");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"bin",
              "\0\xff", 2) == DNSSD_OK && length == 21 &&
          memcmp(data + 14, "\x06" "bin=\0\xff", 7) == 0, "a binary value");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"a=b",
              "c", 1) == DNSSD_ERR_BADPARAM && length == 21, "a key with =");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"a\tb",
              "c", 1) == DNSSD_ERR_BADPARAM && length == 21, "a key not printable");
    CHECK(DNSSD_TXTAddItem(data, &length, sizeof(data), (CONST_STRPTR)"",
              "c", 1) == DNSSD_ERR_BADPARAM && length == 21, "no key");
    CHECK(DNSSD_TXTAddItem(data, &length, 30, (CONST_STRPTR)"long",
              "0123456789", 10) == DNSSD_ERR_TOOSMALL && length == 21,
          "no room: unchanged");
    {
        ULONG n = 0;
        static UBYTE many[300];
        UBYTE big[300];

        memset(many, 'v', sizeof(many));
        CHECK(DNSSD_TXTAddItem(big, &n, sizeof(big), (CONST_STRPTR)"k",
                  many, 253) == DNSSD_OK && n == 256 && big[0] == 255,
              "an item of 255 bytes");
        n = 0;
        CHECK(DNSSD_TXTAddItem(big, &n, sizeof(big), (CONST_STRPTR)"k",
                  many, 254) == DNSSD_ERR_TOOSMALL && n == 0,
              "an item of 256 bytes");
    }

    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"PATH", value,
              sizeof(value)) == 2 && memcmp(value, "/x", 2) == 0,
          "a value, the key in another case");
    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"ro", value,
              sizeof(value)) == DNSSD_ERR_EMPTY, "a key alone: EMPTY");
    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"e", value,
              sizeof(value)) == 0, "an empty value: 0");
    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"bin", value,
              sizeof(value)) == 2 && value[0] == 0 && value[1] == 0xff,
          "a binary value");
    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"pat", value,
              sizeof(value)) == DNSSD_ERR_NOTFOUND, "a key that is only the start of one");
    CHECK(DNSSD_TXTValue(data, length, (CONST_STRPTR)"path", value, 1) == 2 &&
          value[0] == '/', "cut to max, its whole length said");
    CHECK(DNSSD_TXTValue((const UBYTE *)"\x09k=1", 5, (CONST_STRPTR)"k", value,
              sizeof(value)) == DNSSD_ERR_NOTFOUND, "a string longer than the data");
    CHECK(DNSSD_TXTValue((const UBYTE *)"\x03k=1\x03k=2", 8, (CONST_STRPTR)"k",
              value, sizeof(value)) == 1 && value[0] == '1', "the first of a key");
}

int
main(void)
{
    DNSSDBase = OpenLibrary((CONST_STRPTR)DNSSDNAME, 2);
    if (DNSSDBase == NULL) {
        fprintf(stderr, "FAIL cannot open %s 2\n", DNSSDNAME);
        return 20;
    }
    addresses();
    txt();
    CloseLibrary(DNSSDBase);
    printf("dnssd_text_test: %d failed\n", failures);
    return failures ? 20 : 0;
}
