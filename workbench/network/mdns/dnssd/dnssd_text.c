/*
 * SPDX-License-Identifier: BSD-2-Clause
 * Copyright 2026 Jaime Dias
 *
 * dnssd_text.c - dnssd.library's helpers for what its events carry: an
 * address as text and back, and TXT data (RFC 6763 section 6) item by item.
 * They need no session and no mdnsd.
 */
#include <exec/types.h>
#include <string.h>

#include <aros/libcall.h>

#include "dnssd_intern.h"

static LONG
hex_value(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

/* A decimal number from text, up to a non-digit; -1 if there is none or
 * it is too large. */
static LONG
decimal(const char **text, ULONG most)
{
    const char *t = *text;
    ULONG value = 0;

    if (*t < '0' || *t > '9') {
        return -1;
    }
    while (*t >= '0' && *t <= '9') {
        value = value * 10 + (ULONG)(*t++ - '0');
        if (value > most) {
            return -1;
        }
    }
    *text = t;
    return (LONG)value;
}

/*****************************************************************************

    NAME */
        AROS_LH3(LONG, DNSSD_AddressToText,

/*  SYNOPSIS */
        AROS_LHA(const struct DNSSDAddress *, address, A0),
        AROS_LHA(STRPTR, text, A1),
        AROS_LHA(ULONG, max, D0),

/*  LOCATION */
        struct DNSSDIntern *, DNSSDBase, 20, DNSSD)

/*  FUNCTION
        An address of an event as text, terminated, in text (max bytes):
        "192.168.1.2", "2001:db8::1" (RFC 5952: the longest run of zero
        groups as "::", lower case), and a link-local IPv6 address with its
        interface, "fe80::1%2".

    RESULT
        The text's length, or -1 if the address is not one or text is too
        small - text is then empty.

    SEE ALSO
        DNSSD_TextToAddress()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    static const char hex[] = "0123456789abcdef";
    char out[56];
    LONG at = 0, i, best = -1, bestLength = 0;

    if (text == NULL || max == 0) {
        return -1;
    }
    text[0] = '\0';
    if (address == NULL) {
        return -1;
    }
    if (address->da_Family == DNSSD_FAMILY_IPV4) {
        for (i = 0; i < 4; i++) {
            UBYTE b = address->da_Bytes[i];

            if (i != 0) {
                out[at++] = '.';
            }
            if (b >= 100) {
                out[at++] = (char)('0' + b / 100);
            }
            if (b >= 10) {
                out[at++] = (char)('0' + (b / 10) % 10);
            }
            out[at++] = (char)('0' + b % 10);
        }
    } else if (address->da_Family == DNSSD_FAMILY_IPV6) {
        const UBYTE *b = address->da_Bytes;

        /* the longest run of zero groups as "::" (RFC 5952) */
        for (i = 0; i < 8; ) {
            LONG j = i;

            while (j < 8 && b[2 * j] == 0 && b[2 * j + 1] == 0) {
                j++;
            }
            if (j - i > bestLength && j - i > 1) {
                best = i;
                bestLength = j - i;
            }
            i = j == i ? i + 1 : j;
        }
        for (i = 0; i < 8; i++) {
            UWORD g = (UWORD)((b[2 * i] << 8) | b[2 * i + 1]);
            LONG shift;
            BOOL lead = TRUE;

            if (i == best) {
                out[at++] = ':';
                out[at++] = ':';
                i += bestLength - 1;
                continue;
            }
            if (i != 0 && i != best + bestLength) {
                out[at++] = ':';
            }
            for (shift = 12; shift >= 0; shift -= 4) {
                UBYTE d = (UBYTE)((g >> shift) & 15);

                if (d == 0 && lead && shift != 0) {
                    continue;
                }
                lead = FALSE;
                out[at++] = hex[d];
            }
        }
        if (b[0] == 0xfe && (b[1] & 0xc0) == 0x80 && address->da_Interface != 0) {
            char zone[11];
            ULONG z = address->da_Interface;
            LONG n = 0;

            do {
                zone[n++] = (char)('0' + z % 10);
                z /= 10;
            } while (z != 0);
            out[at++] = '%';
            while (n > 0) {
                out[at++] = zone[--n];
            }
        }
    } else {
        return -1;
    }
    if ((ULONG)at + 1 > max) {
        return -1;
    }
    memcpy(text, out, at);
    text[at] = '\0';
    return at;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH2(LONG, DNSSD_TextToAddress,

/*  SYNOPSIS */
        AROS_LHA(CONST_STRPTR, text, A0),
        AROS_LHA(struct DNSSDAddress *, address, A1),

/*  LOCATION */
        struct DNSSDIntern *, DNSSDBase, 21, DNSSD)

/*  FUNCTION
        Text as an address, for DNSSD_HostAddress: four decimal numbers for
        IPv4, groups of hexadecimal digits with at most one "::" for IPv6,
        which may end in "%" and an interface index ("fe80::1%2").

    RESULT
        DNSSD_OK, or DNSSD_ERR_BADPARAM if text is not an address.

    SEE ALSO
        DNSSD_AddressToText()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    const char *s = (const char *)text;
    UWORD groups[8];
    LONG count = 0, gap = -1, i;

    if (s == NULL || address == NULL) {
        return DNSSD_ERR_BADPARAM;
    }
    memset(address, 0, sizeof(*address));
    for (i = 0; s[i] != '\0' && s[i] != ':'; i++) {
    }
    if (s[i] == '\0') {
        LONG part;

        /* IPv4: four numbers */
        for (part = 0; part < 4; part++) {
            LONG value = decimal(&s, 255);

            if (value < 0 || (part < 3 && *s++ != '.')) {
                return DNSSD_ERR_BADPARAM;
            }
            address->da_Bytes[part] = (UBYTE)value;
        }
        if (*s != '\0') {
            return DNSSD_ERR_BADPARAM;
        }
        address->da_Family = DNSSD_FAMILY_IPV4;
        address->da_Length = 4;
        return DNSSD_OK;
    }
    /* IPv6: groups, one "::", and a "%interface" */
    if (s[0] == ':' && s[1] == ':') {
        gap = 0;
        s += 2;
    }
    while (*s != '\0' && *s != '%') {
        LONG digits = 0, value = 0;

        while (hex_value(*s) >= 0 && digits < 4) {
            value = value * 16 + hex_value(*s++);
            digits++;
        }
        if (digits == 0 || count == 8) {
            return DNSSD_ERR_BADPARAM;
        }
        groups[count++] = (UWORD)value;
        if (*s == ':') {
            s++;
            if (*s == ':') {
                if (gap >= 0) {
                    return DNSSD_ERR_BADPARAM;
                }
                gap = count;
                s++;
            } else if (*s == '\0' || *s == '%') {
                return DNSSD_ERR_BADPARAM;
            }
        } else if (*s != '\0' && *s != '%') {
            return DNSSD_ERR_BADPARAM;
        }
    }
    if ((gap < 0 && count != 8) || (gap >= 0 && count > 7)) {
        return DNSSD_ERR_BADPARAM;
    }
    for (i = 0; i < count; i++) {
        LONG at = (gap >= 0 && i >= gap) ? i + (8 - count) : i;

        address->da_Bytes[2 * at] = (UBYTE)(groups[i] >> 8);
        address->da_Bytes[2 * at + 1] = (UBYTE)groups[i];
    }
    if (*s == '%') {
        LONG zone;

        s++;
        zone = decimal(&s, 0x7fffffff);
        if (zone <= 0 || *s != '\0') {
            return DNSSD_ERR_BADPARAM;
        }
        address->da_Interface = (ULONG)zone;
    }
    address->da_Family = DNSSD_FAMILY_IPV6;
    address->da_Length = 16;
    return DNSSD_OK;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH6(LONG, DNSSD_TXTAddItem,

/*  SYNOPSIS */
        AROS_LHA(APTR, txt, A0),
        AROS_LHA(ULONG *, length, A1),
        AROS_LHA(ULONG, max, D0),
        AROS_LHA(CONST_STRPTR, key, A2),
        AROS_LHA(CONST_APTR, value, A3),
        AROS_LHA(ULONG, valueLength, D1),

/*  LOCATION */
        struct DNSSDIntern *, DNSSDBase, 22, DNSSD)

/*  FUNCTION
        Appends an item to TXT data (RFC 6763 section 6), for DNSSD_TXT: a
        string of its own, after its length - "key=value", the value
        valueLength bytes of any value (binary allowed), or the key alone
        when value is NULL (an attribute that is there or not). txt holds
        *length bytes, at most max; *length grows by the item's.

        A key is printable US-ASCII without "=" (0x20 to 0x7E), one to nine
        characters recommended, 255 at most with its value.

    RESULT
        DNSSD_OK, DNSSD_ERR_TOOSMALL (the item does not fit in max bytes,
        or is longer than 255) or DNSSD_ERR_BADPARAM (no key, or not one);
        txt and *length unchanged then.

    SEE ALSO
        DNSSD_TXTValue()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    UBYTE *to = txt;
    ULONG keyLength, item, i;

    if (to == NULL || length == NULL || key == NULL || key[0] == '\0' ||
        (value == NULL && valueLength != 0) || *length > max) {
        return DNSSD_ERR_BADPARAM;
    }
    for (keyLength = 0; key[keyLength] != '\0'; keyLength++) {
        if (key[keyLength] < 0x20 || key[keyLength] > 0x7e ||
            key[keyLength] == '=' || keyLength == 255) {
            return DNSSD_ERR_BADPARAM;
        }
    }
    item = keyLength + (value != NULL ? 1 + valueLength : 0);
    if (item > 255 || *length + 1 + item > max) {
        return DNSSD_ERR_TOOSMALL;
    }
    to += *length;
    *to++ = (UBYTE)item;
    for (i = 0; i < keyLength; i++) {
        *to++ = (UBYTE)key[i];
    }
    if (value != NULL) {
        *to++ = '=';
        memcpy(to, value, valueLength);
    }
    *length += 1 + item;
    return DNSSD_OK;
    AROS_LIBFUNC_EXIT
}

/*****************************************************************************

    NAME */
        AROS_LH5(LONG, DNSSD_TXTValue,

/*  SYNOPSIS */
        AROS_LHA(CONST_APTR, txt, A0),
        AROS_LHA(ULONG, length, D0),
        AROS_LHA(CONST_STRPTR, key, A1),
        AROS_LHA(APTR, value, A2),
        AROS_LHA(ULONG, max, D1),

/*  LOCATION */
        struct DNSSDIntern *, DNSSDBase, 23, DNSSD)

/*  FUNCTION
        The value of key in TXT data (length bytes: an event's de_TXT), the
        first item of that key, keys compared without regard to ASCII case
        (RFC 6763 section 6.4). At most max bytes of it are copied to value;
        the value is not terminated, and may be binary.

    RESULT
        The value's length, which may be more than max (then max bytes were
        copied); DNSSD_ERR_EMPTY when the key is there without a value
        (no "="); DNSSD_ERR_NOTFOUND when it is not there, or the data is
        not TXT data.

    SEE ALSO
        DNSSD_TXTAddItem()

*****************************************************************************/
{
    AROS_LIBFUNC_INIT
    const UBYTE *data = txt;
    ULONG at = 0, keyLength;

    if (data == NULL || key == NULL || (value == NULL && max != 0)) {
        return DNSSD_ERR_NOTFOUND;
    }
    keyLength = strnlen((const char *)key, 256);    /* more is no item's */
    while (at < length) {
        ULONG n = data[at++], i;
        const UBYTE *item = data + at;

        if (n > length - at) {
            return DNSSD_ERR_NOTFOUND;  /* a string longer than the data */
        }
        at += n;
        if (n < keyLength || (n > keyLength && item[keyLength] != '=')) {
            continue;
        }
        for (i = 0; i < keyLength; i++) {
            UBYTE a = item[i], b = (UBYTE)key[i];

            if (a >= 'A' && a <= 'Z') {
                a += 'a' - 'A';
            }
            if (b >= 'A' && b <= 'Z') {
                b += 'a' - 'A';
            }
            if (a != b) {
                break;
            }
        }
        if (i < keyLength) {
            continue;
        }
        if (n == keyLength) {
            return DNSSD_ERR_EMPTY;     /* the key alone */
        }
        n -= keyLength + 1;
        memcpy(value, item + keyLength + 1, n < max ? n : max);
        return (LONG)n;
    }
    return DNSSD_ERR_NOTFOUND;
    AROS_LIBFUNC_EXIT
}
